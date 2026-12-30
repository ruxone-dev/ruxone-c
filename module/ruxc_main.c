// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Xbox Wireless adapters (045e:02fe, 02e6, 02f9, 091e): USB transport,
 * start, status and retries.
 *
 * Probe only binds; a work item starts the receiver and, when that fails,
 * tries again later while the driver stays bound (ruxc_status.c). The state
 * is shown below /sys/class/ruxone_c (ruxc_receiver.c).
 *
 * A start keeps four bulk IN URBs on each of 0x84 (WLAN) and 0x85 (command
 * and events) from the start, because an unread WLAN queue stops the MCU
 * from taking commands. It then uploads Microsoft's firmware (after a warm
 * reset to ROM unless the MCU is cold), starts it, sets up the radio and
 * beacon (ruxc_radio.c) and starts the client session (ruxc_client.c).
 * Every MCU command is numbered and its answer awaited. A failed start is
 * reset to ROM.
 *
 * Register access, the firmware loader and the MCU envelope follow xone's
 * transport/mt76.c; the warm reset follows the xonedo fork of xone, which
 * mirrors mainline mt76x2u. See NOTICE.md.
 */
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/idr.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/suspend.h>

#include <crypto/sha2.h>

#include "ruxc.h"
#include "ruxc_address.h"

#define RUXC_VID			0x045e

/* Each receiver model runs its own firmware. */
#define RUXC_FW_02FE		"xone_dongle_02fe.bin"
#define RUXC_FW_02E6		"xone_dongle_02e6.bin"
#define RUXC_FW_02F9		"xone_dongle_02f9.bin"
#define RUXC_FW_091E		"xone_dongle_091e.bin"

#define RESET_AGAIN		(600 * HZ)	/* between two resets of a port */

/* Shown to the user. */
#define RUXC_NO_CRYPTO "the kernel's cryptography failed its test, so no controller can be used"
#define RUXC_NO_BEACONS "the radio seems to send no beacons; if no controller connects, unplug the receiver and plug it in again"

#define RUXC_EP_IN_WLAN		0x84
#define RUXC_EP_IN_CMD		0x85
#define RUXC_LEN_WLAN		0x8400
#define RUXC_LEN_CMD		0x0654

#define RUXC_TIMEOUT_MS		1000
#define RUXC_MCU_TIMEOUT_MS	1000
#define RUXC_MCU_TRIES		3
/* Tries in a row without an answer before the receiver is reset. */
#define RUXC_MCU_SILENT		(2 * RUXC_MCU_TRIES)
#define RUXC_RECOVER_MS		20
#define RUXC_IN_SLOW_STREAK	50	/* errors in a row before slow retries */
#define RUXC_RECOVER_SLOW_MS	1000
#define RUXC_ROM_POLLS		50	/* 10 ms each, for ROM after DEV_MODE 1 */

/* Vendor requests (mainline mt76x02u names). */
#define RUXC_VEND_DEV_MODE	0x01
#define RUXC_VEND_WRITE		0x06
#define RUXC_VEND_READ		0x07
#define RUXC_VEND_WRITE_CFG	0x46
#define RUXC_VEND_READ_CFG	0x47
#define RUXC_DEV_MODE_ROM	0x01
#define RUXC_DEV_MODE_START	0x12

/* Bit 30 selects the CFG space (requests 0x46/0x47). */
#define RUXC_CFG			BIT(30)
#define RUXC_FCE_DMA_ADDR	(RUXC_CFG | 0x0230)
#define RUXC_FCE_DMA_LEN		(RUXC_CFG | 0x0234)
#define RUXC_RF_CTRL		(RUXC_CFG | 0x0130)
#define RUXC_MTC_CTRL		(RUXC_CFG | 0x0148)
#define RUXC_U3DMA_CFG		(RUXC_CFG | 0x9018)
#define RUXC_WLAN_FUN_CTRL	0x0080
#define RUXC_MAC_CSR0		0x1000
#define RUXC_MAC_SYS_CTRL	0x1004

#define RUXC_DMA_RUNNING		BIT(0)
#define RUXC_DMA_LATCHED	BIT(31)	/* set by a firmware run, kept in ROM */
#define RUXC_WLAN_EN		BIT(0)
#define RUXC_WLAN_CLK_EN		BIT(1)
#define RUXC_WLAN_RESET_RF	BIT(2)
#define RUXC_FRC_WL_ANT_SEL	BIT(5)
#define RUXC_MTC_PWR_UP		BIT(0)
#define RUXC_MTC_ACK		(BIT(28) | BIT(12) | BIT(13))
#define RUXC_RF_PATCH_BIT	BIT(19)

#define RUXC_MCU_FUN_SET_OP	0x01
#define RUXC_FUNC_Q_SELECT	0x01

static int channel;
module_param(channel, int, 0444);
MODULE_PARM_DESC(channel,
		 "Operating channel: 0 = survey the candidates and prefer 165 (default), or one of 1, 6, 11, 36, 40, 44, 48, 149, 153, 157, 161, 165");

static char *radio_address = "";
module_param(radio_address, charp, 0400);
MODULE_PARM_DESC(radio_address,
		 "Radio address per receiver, USB port=address, separated by commas, such as 3-1.2=62:45:bd:xx:xx:xx: for counterfeit receivers that share one. Controllers must be paired again after a change (default: each receiver's own)");

/* Below, where the receivers are known that must hear of a change. */
static int ruxc_set_idle_timeout(const char *val,
				 const struct kernel_param *kp);

static const struct kernel_param_ops ruxc_idle_timeout_ops = {
	.set = ruxc_set_idle_timeout,
	.get = param_get_uint,
};

static unsigned int idle_timeout = RUXC_IDLE_MINUTES;
module_param_cb(idle_timeout, &ruxc_idle_timeout_ops, &idle_timeout, 0644);
__MODULE_PARM_TYPE(idle_timeout, "uint");
MODULE_PARM_DESC(idle_timeout,
		 "Switch a controller off that nobody used for this many minutes (default 15); 0: never, at most 1440. Can be changed while the module is loaded");

static int test_events;
module_param(test_events, int, 0444);
MODULE_PARM_DESC(test_events,
		 "Testing only: once ready, feed synthetic pair button, association, removal and pair request messages through the receive path (1) (default 0)");

static int test_gip;
module_param(test_gip, int, 0444);
MODULE_PARM_DESC(test_gip,
		 "Testing only: once ready (after the test_events script if both are set), associate this many simulated controllers (1 to 8) through the receive path and run announce, identify, power, LED, authentication and key install with them (frames to the first two also go on air). One leaves at the rumble stop after its input script; of more, pad A leaves with its motors running and joins again, and the others stay (default 0)");

static char *test_pads;
module_param(test_pads, charp, 0444);
MODULE_PARM_DESC(test_pads,
		 "Testing only: which controllers test_gip simulates, separated by commas: series-s, one, elite, elite2-fw4, elite2-fw5.7, elite2, adaptive, headset (one that is paired itself), stick, wheel, stratocaster, jaguar, drums; with +headset or +chatpad after it, that is plugged in; +chatpad types only once 1 was written to the controller's chatpad file (default: all series-s)");

static uint test_busy;
module_param(test_busy, uint, 0444);
MODULE_PARM_DESC(test_busy,
		 "Testing only: take the operating channel as this busy (percent, 1 to 100) instead of measuring it, so that the receiver moves to another channel (only with channel=0 and a controller, or test_gip) (default 0)");

static int test_in_error;
module_param(test_in_error, int, 0444);
MODULE_PARM_DESC(test_in_error,
		 "Testing only: once ready, end every IN URB as if with -EPROTO (1) or a stall (2) to exercise recovery (default 0)");

static uint test_start_errors;
module_param(test_start_errors, uint, 0444);
MODULE_PARM_DESC(test_start_errors,
		 "Testing only: let this many starts of each receiver fail once its radio is up (default 0)");

static bool test_auth_fail;
module_param(test_auth_fail, bool, 0444);
MODULE_PARM_DESC(test_auth_fail,
		 "Testing only: let the authentication of every controller fail (default off)");

static bool test_wake;
module_param(test_wake, bool, 0444);
MODULE_PARM_DESC(test_wake,
		 "Testing only: before suspend, arm the receiver for waking the system even if its USB wakeup is off or missing (default off)");

/* ruxc_in_ep.flags */
#define RUXC_EP_HALTED		0	/* a URB ended with a stall */
#define RUXC_EP_RESETTING	1	/* recovery kills the queue to clear it */

static bool ruxc_stopping(struct ruxc_dev *xd)
{
	return test_bit(0, &xd->stopping);
}

/* True once the device is unplugged: skip further I/O. */
bool ruxc_gone(struct ruxc_dev *xd)
{
	return xd->udev->state == USB_STATE_NOTATTACHED;
}

/*
 * The receiver is being unbound (or the system goes down) while it starts:
 * the start work gets no further and ends soon.
 */
static bool ruxc_given_up(struct ruxc_dev *xd)
{
	return READ_ONCE(xd->starting) && READ_ONCE(xd->ending);
}

/* Register access: value = address high half, index = low half. */
int ruxc_rr(struct ruxc_dev *xd, u32 addr, u32 *val)
{
	u8 req = addr & RUXC_CFG ? RUXC_VEND_READ_CFG : RUXC_VEND_READ;
	__le32 raw;
	int err;

	if (ruxc_given_up(xd))
		return -ESHUTDOWN;
	addr &= ~RUXC_CFG;
	err = usb_control_msg_recv(xd->udev, 0, req,
				   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   addr >> 16, addr & 0xffff, &raw, sizeof(raw),
				   RUXC_TIMEOUT_MS, GFP_KERNEL);
	if (err) {
		dev_err(&xd->intf->dev, "read %#x failed: %d\n", addr, err);
		return err;
	}

	*val = le32_to_cpu(raw);
	return 0;
}

int ruxc_wr(struct ruxc_dev *xd, u32 addr, u32 val)
{
	u8 req = addr & RUXC_CFG ? RUXC_VEND_WRITE_CFG : RUXC_VEND_WRITE;
	__le32 raw = cpu_to_le32(val);
	int err;

	if (ruxc_given_up(xd))
		return -ESHUTDOWN;
	addr &= ~RUXC_CFG;
	err = usb_control_msg_send(xd->udev, 0, req,
				   USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   addr >> 16, addr & 0xffff, &raw, sizeof(raw),
				   RUXC_TIMEOUT_MS, GFP_KERNEL);
	if (err)
		dev_err(&xd->intf->dev, "write %#x failed: %d\n", addr, err);
	return err;
}

int ruxc_rmw(struct ruxc_dev *xd, u32 addr, u32 clear, u32 set)
{
	u32 val;
	int err;

	err = ruxc_rr(xd, addr, &val);
	if (err)
		return err;
	return ruxc_wr(xd, addr, (val & ~clear) | set);
}

static int ruxc_dev_mode(struct ruxc_dev *xd, u16 mode)
{
	return usb_control_msg_send(xd->udev, 0, RUXC_VEND_DEV_MODE,
				    USB_DIR_OUT | USB_TYPE_VENDOR |
				    USB_RECIP_DEVICE, mode, 0, NULL, 0,
				    RUXC_TIMEOUT_MS, GFP_KERNEL);
}

/* ---- bulk IN ---- */

static struct ruxc_in_ep *ruxc_in_ep_of(struct ruxc_dev *xd, struct urb *urb)
{
	if (usb_pipeendpoint(urb->pipe) ==
	    (RUXC_EP_IN_CMD & USB_ENDPOINT_NUMBER_MASK))
		return &xd->in[RUXC_IN_CMD];
	return &xd->in[RUXC_IN_WLAN];
}

/* Anchor and submit; the anchor holds a reference while submitted. */
static int ruxc_in_submit(struct ruxc_dev *xd, struct ruxc_in_ep *ep,
			  struct urb *urb, gfp_t gfp)
{
	int err;

	usb_anchor_urb(urb, &ep->anchor);
	atomic_inc(&ep->in_flight);
	err = usb_submit_urb(urb, gfp);
	if (err) {
		atomic_dec(&ep->in_flight);
		usb_unanchor_urb(urb);
	}
	return err;
}

/* Submit errors after which the URB cannot be used again. */
static bool ruxc_submit_final(int err)
{
	return err == -EPERM || err == -ENODEV || err == -ENOENT ||
	       err == -ESHUTDOWN;
}

/* Retry quickly, but only once a second after many errors in a row. */
static unsigned long ruxc_recover_delay(struct ruxc_in_ep *ep)
{
	if (atomic_read(&ep->streak) > RUXC_IN_SLOW_STREAK)
		return msecs_to_jiffies(RUXC_RECOVER_SLOW_MS);
	return msecs_to_jiffies(RUXC_RECOVER_MS);
}

/*
 * Hand an URB that ended with an error to the recovery work. Called in
 * completion context; the parked anchor keeps the URB alive.
 */
static void ruxc_in_park(struct ruxc_dev *xd, struct ruxc_in_ep *ep,
			 struct urb *urb)
{
	if (ruxc_stopping(xd)) {
		atomic_inc(&ep->released);
		return;
	}

	usb_anchor_urb(urb, &ep->parked);
	atomic_inc(&ep->n_parked);
	queue_delayed_work(system_long_wq, &ep->recover,
			   ruxc_recover_delay(ep));
}

/* Match an answer to the awaited command; true if @msg is an answer. */
static bool ruxc_mcu_rx(struct ruxc_dev *xd, const u8 *msg, size_t len)
{
	enum ruxc_mcu_answer answer;
	unsigned long flags;
	u8 seq;

	if (!ruxc_mcu_classify(msg, len, &seq, &answer))
		return false;

	spin_lock_irqsave(&xd->answer_lock, flags);
	if (xd->answer_seq && seq == xd->answer_seq) {
		xd->answer = answer;
		xd->answer_seq = 0;
		complete(&xd->answer_done);
	}
	spin_unlock_irqrestore(&xd->answer_lock, flags);
	return true;
}

static void ruxc_in_complete(struct urb *urb)
{
	struct ruxc_dev *xd = urb->context;
	struct ruxc_in_ep *ep = ruxc_in_ep_of(xd, urb);
	int status = urb->status;
	int err;

	atomic_dec(&ep->in_flight);

	/* test_in_error: a kill of ours stands for a transfer error. */
	if (status == -ENOENT && atomic_dec_if_positive(&xd->inject_left) >= 0)
		status = xd->inject_status;

	switch (status) {
	case 0:
		atomic_inc(&ep->done);
		atomic64_add(urb->actual_length, &ep->bytes);
		atomic_set(&ep->streak, 0);
		/* Command answers come on 0x85; events and frames on both. */
		if (ep != &xd->in[RUXC_IN_CMD] ||
		    !ruxc_mcu_rx(xd, urb->transfer_buffer, urb->actual_length))
			ruxc_rx_message(xd, urb->transfer_buffer,
					urb->actual_length);
		break;
	case -ENOENT:
		/* Killed by the recovery to clear a stall: keep it. */
		if (test_bit(RUXC_EP_RESETTING, &ep->flags)) {
			ruxc_in_park(xd, ep, urb);
			return;
		}
		fallthrough;
	case -ECONNRESET:
	case -ESHUTDOWN:
	case -ENODEV:
		/* Killed, unlinked, or the endpoint or device went away. */
		atomic_inc(&ep->released);
		return;
	default:
		/* -EPIPE (stall) or a link error: recover from task context. */
		atomic_inc(&ep->errors);
		atomic_inc(&ep->streak);
		if (status == -EPIPE)
			set_bit(RUXC_EP_HALTED, &ep->flags);
		ruxc_in_park(xd, ep, urb);
		return;
	}

	err = ruxc_in_submit(xd, ep, urb, GFP_ATOMIC);
	if (!err)
		return;
	/* Recovery may have started a kill after this callback began. */
	if (err == -EPERM && test_bit(RUXC_EP_RESETTING, &ep->flags)) {
		ruxc_in_park(xd, ep, urb);
		return;
	}
	if (ruxc_submit_final(err) || ruxc_stopping(xd)) {
		atomic_inc(&ep->released);
		return;
	}
	atomic_inc(&ep->streak);
	ruxc_in_park(xd, ep, urb);
}

/*
 * Clear a stall: the host controller stops the endpoint's queue, so park
 * every URB still queued there first, then clear the halt on the device.
 */
static void ruxc_in_clear_halt(struct ruxc_dev *xd, struct ruxc_in_ep *ep)
{
	int err;

	set_bit(RUXC_EP_RESETTING, &ep->flags);
	usb_kill_anchored_urbs(&ep->anchor);
	clear_bit(RUXC_EP_RESETTING, &ep->flags);

	err = usb_clear_halt(xd->udev, usb_rcvbulkpipe(xd->udev, ep->addr));
	dev_info(&xd->intf->dev, "IN %#04x clear halt: %d\n", ep->addr, err);
}

/*
 * Resubmit one endpoint's parked URBs: clear a stall first, retry later on
 * a transient failure. After RUXC_IN_SLOW_STREAK errors in a row, retry
 * once a second; the endpoint is never given up while the device is bound.
 * Each endpoint has its own work, so one endpoint's backoff never delays
 * the other.
 */
static void ruxc_in_recover(struct work_struct *work)
{
	struct ruxc_in_ep *ep = container_of(to_delayed_work(work),
					    struct ruxc_in_ep, recover);
	struct ruxc_dev *xd = ep->xd;
	bool again = false;
	int i, err, resubmitted = 0;
	struct urb *urb;

	if (!ruxc_stopping(xd) && test_and_clear_bit(RUXC_EP_HALTED, &ep->flags))
		ruxc_in_clear_halt(xd, ep);

	if (atomic_read(&ep->streak) <= RUXC_IN_SLOW_STREAK) {
		ep->slow = false;
	} else if (!ep->slow) {
		ep->slow = true;
		dev_err(&xd->intf->dev,
			"IN %#04x: %d errors in a row; retrying once a second\n",
			ep->addr, atomic_read(&ep->streak));
	}

	for (i = 0; i < RUXC_URBS_PER_EP; i++) {
		urb = usb_get_from_anchor(&ep->parked);
		if (!urb)
			break;
		atomic_dec(&ep->n_parked);

		if (ruxc_stopping(xd))
			goto release;

		err = ruxc_in_submit(xd, ep, urb, GFP_KERNEL);
		if (!err) {
			atomic_inc(&ep->recovered);
			resubmitted++;
			usb_free_urb(urb);
			continue;
		}
		if (ruxc_submit_final(err))
			goto release;

		atomic_inc(&ep->streak);
		usb_anchor_urb(urb, &ep->parked);
		atomic_inc(&ep->n_parked);
		usb_free_urb(urb);
		again = true;
		continue;
release:
		atomic_inc(&ep->released);
		usb_free_urb(urb);
	}

	if (resubmitted)
		dev_info_ratelimited(&xd->intf->dev,
				     "IN %#04x recovery: %d URBs resubmitted\n",
				     ep->addr, resubmitted);
	if (again && !ruxc_stopping(xd))
		queue_delayed_work(system_long_wq, &ep->recover,
				   ruxc_recover_delay(ep));
}

static int ruxc_in_start(struct ruxc_dev *xd, struct ruxc_in_ep *ep)
{
	struct urb *urb;
	void *buf;
	int i, err;

	for (i = 0; i < RUXC_URBS_PER_EP; i++) {
		urb = usb_alloc_urb(0, GFP_KERNEL);
		if (!urb)
			return -ENOMEM;

		/*
		 * Those for WLAN frames need 64 KiB in one piece. Without the
		 * flag the kernel gives up on that quickly when memory is
		 * fragmented.
		 */
		buf = kmalloc(ep->len, GFP_KERNEL | __GFP_RETRY_MAYFAIL);
		if (!buf) {
			usb_free_urb(urb);
			return -ENOMEM;
		}

		usb_fill_bulk_urb(urb, xd->udev,
				  usb_rcvbulkpipe(xd->udev, ep->addr),
				  buf, ep->len, ruxc_in_complete, xd);
		urb->transfer_flags |= URB_FREE_BUFFER;
		atomic_inc(&ep->allocated);

		err = ruxc_in_submit(xd, ep, urb, GFP_KERNEL);
		if (err)
			atomic_inc(&ep->released);
		/* The anchor holds the URB while it is submitted. */
		usb_free_urb(urb);
		if (err)
			return err;
	}

	return 0;
}

/* Read both endpoints, at first or again after ruxc_in_stop(). */
static int ruxc_in_start_all(struct ruxc_dev *xd)
{
	int i, err;

	clear_bit(0, &xd->stopping);
	for (i = 0; i < RUXC_IN_COUNT; i++) {
		struct ruxc_in_ep *ep = &xd->in[i];

		usb_unpoison_anchored_urbs(&ep->anchor);
		ep->flags = 0;
		ep->slow = false;
		atomic_set(&ep->streak, 0);
		err = ruxc_in_start(xd, ep);
		if (err) {
			dev_err(&xd->intf->dev, "IN start: %d\n", err);
			return err;
		}
	}
	return 0;
}

/*
 * Stop all IN traffic. After this no completion runs, the recovery work is
 * idle, and every URB has been freed.
 */
static void ruxc_in_stop(struct ruxc_dev *xd)
{
	int i, parked;

	set_bit(0, &xd->stopping);
	for (i = 0; i < RUXC_IN_COUNT; i++)
		usb_poison_anchored_urbs(&xd->in[i].anchor);

	for (i = 0; i < RUXC_IN_COUNT; i++) {
		struct ruxc_in_ep *ep = &xd->in[i];

		cancel_delayed_work_sync(&ep->recover);
		parked = atomic_xchg(&ep->n_parked, 0);
		atomic_add(parked, &ep->released);
		usb_scuttle_anchored_urbs(&ep->parked);
	}
}

/* ---- MCU ---- */

/* Send one MCU message on bulk OUT 0x04. Caller holds mcu_lock. */
static int ruxc_mcu_send(struct ruxc_dev *xd, u8 cmd, u8 seq,
			 const void *payload, size_t len)
{
	int msg_len, actual, err;

	lockdep_assert_held(&xd->mcu_lock);

	msg_len = ruxc_mcu_encode(xd->out_buf,
				  ruxc_mcu_msg_len(RUXC_MCU_MAX_PAYLOAD),
				 cmd, seq, payload, len);
	if (msg_len < 0)
		return msg_len;

	err = usb_bulk_msg(xd->udev, usb_sndbulkpipe(xd->udev, RUXC_EP_OUT),
			   xd->out_buf, msg_len, &actual, RUXC_TIMEOUT_MS);
	if (!err && actual != msg_len)
		err = -EIO;
	if (err)
		dev_err(&xd->intf->dev, "MCU %#x send failed: %d\n", cmd, err);
	return err;
}

/* Send a numbered command and wait for the firmware's answer on 0x85. */
static int ruxc_mcu_cmd(struct ruxc_dev *xd, u8 cmd, const void *payload,
			size_t len, u8 *seq_out, enum ruxc_mcu_answer *answer)
{
	unsigned long timeout = msecs_to_jiffies(RUXC_MCU_TIMEOUT_MS);
	unsigned long left;
	u8 seq;
	int err;

	mutex_lock(&xd->mcu_lock);
	xd->mcu_seq = ruxc_mcu_next_seq(xd->mcu_seq);
	seq = xd->mcu_seq;

	spin_lock_irq(&xd->answer_lock);
	reinit_completion(&xd->answer_done);
	xd->answer_seq = seq;
	spin_unlock_irq(&xd->answer_lock);

	err = ruxc_mcu_send(xd, cmd, seq, payload, len);
	if (!err) {
		left = wait_for_completion_timeout(&xd->answer_done, timeout);
		if (!left)
			err = -ETIMEDOUT;
	}

	/*
	 * An answer that came between the timeout and here still counts;
	 * after this a late answer to this sequence matches nothing.
	 */
	spin_lock_irq(&xd->answer_lock);
	if (err == -ETIMEDOUT && !xd->answer_seq)
		err = 0;
	xd->answer_seq = 0;
	*answer = err ? RUXC_MCU_ERROR : xd->answer;
	spin_unlock_irq(&xd->answer_lock);
	mutex_unlock(&xd->mcu_lock);

	*seq_out = seq;
	return err;
}

static const char *ruxc_answer_name(enum ruxc_mcu_answer answer)
{
	return answer == RUXC_MCU_DONE ? "done" :
	       answer == RUXC_MCU_ERROR ? "error" : "retry";
}

/*
 * The MCU of a receiver in use answered nothing for two commands: nothing but
 * a reset brings it back. The USB core unbinds the driver for that and probes
 * it again. It may also drop the reset without a word, so ask again later.
 */
static void ruxc_mcu_silent(struct ruxc_dev *xd)
{
	if (!READ_ONCE(xd->ready) || READ_ONCE(xd->ending))
		return;
	dev_warn(&xd->intf->dev, "the receiver stopped answering, resetting it\n");
	usb_queue_reset_device(xd->intf);
}

static int ruxc_mcu_try(struct ruxc_dev *xd, u8 cmd, const void *payload,
			size_t len, int tries)
{
	enum ruxc_mcu_answer answer = RUXC_MCU_RETRY;
	unsigned int ms;
	unsigned long t0;
	bool silent;
	int try, err = -EIO;
	u8 seq = 0;

	for (try = 0; try < tries; try++) {
		if (ruxc_gone(xd))
			return -ENODEV;
		if (ruxc_given_up(xd))
			return -ESHUTDOWN;
		t0 = jiffies;
		err = ruxc_mcu_cmd(xd, cmd, payload, len, &seq, &answer);
		ms = jiffies_to_msecs(jiffies - t0);

		mutex_lock(&xd->mcu_lock);
		xd->mcu_cmds++;
		if (try)
			xd->mcu_retries++;
		if (!err && ms > xd->mcu_slowest_ms)
			xd->mcu_slowest_ms = ms;
		if (!err)
			xd->mcu_unanswered = 0;
		else if (err == -ETIMEDOUT)
			xd->mcu_unanswered++;
		silent = xd->mcu_unanswered >= RUXC_MCU_SILENT;
		if (silent)
			xd->mcu_unanswered = 0;
		mutex_unlock(&xd->mcu_lock);
		if (silent)
			ruxc_mcu_silent(xd);

		if (!err && answer == RUXC_MCU_DONE)
			return 0;
		if (!err && answer == RUXC_MCU_ERROR)
			break;
		if (err && err != -ETIMEDOUT)
			break;
	}

	dev_err(&xd->intf->dev, "MCU %#x seq %u: %s after %d tries (%d)\n",
		cmd, seq, !err ? ruxc_answer_name(answer) :
		err == -ETIMEDOUT ? "no answer" : "not sent",
		try < tries ? try + 1 : try, err ? err : -EIO);
	return err ? err : -EIO;
}

/**
 * ruxc_mcu() - send a numbered MCU command and wait until it is done
 * @xd: device
 * @cmd: command id
 * @payload: payload
 * @len: its length
 *
 * Tries up to RUXC_MCU_TRIES times while the answer times out or is
 * "retry"; counts commands, retries and the slowest answer.
 *
 * Return: 0 when the firmware answered "done", else a negative errno.
 */
int ruxc_mcu(struct ruxc_dev *xd, u8 cmd, const void *payload, size_t len)
{
	return ruxc_mcu_try(xd, cmd, payload, len, RUXC_MCU_TRIES);
}

/* ruxc_mcu() without a repetition, for what must not happen twice. */
int ruxc_mcu_once(struct ruxc_dev *xd, u8 cmd, const void *payload,
		  size_t len)
{
	return ruxc_mcu_try(xd, cmd, payload, len, 1);
}

/* Send an 802.11 frame (TXWI and frame) on the WLAN queue; not answered. */
int ruxc_send_wlan(struct ruxc_dev *xd, const void *payload, size_t len)
{
	int msg_len, actual, err;

	if (ruxc_gone(xd))
		return -ENODEV;

	mutex_lock(&xd->mcu_lock);
	msg_len = ruxc_msg_encode(xd->out_buf,
				  ruxc_mcu_msg_len(RUXC_MCU_MAX_PAYLOAD),
				  RUXC_TXD_WLAN, payload, len);
	err = msg_len;
	if (msg_len > 0)
		err = usb_bulk_msg(xd->udev,
				   usb_sndbulkpipe(xd->udev, RUXC_EP_OUT),
				   xd->out_buf, msg_len, &actual,
				   RUXC_TIMEOUT_MS);
	if (!err && actual != msg_len)
		err = -EIO;
	mutex_unlock(&xd->mcu_lock);

	if (err)
		dev_err(&xd->intf->dev, "WLAN send failed: %d\n", err);
	return err;
}

/*
 * Send an MCU command 0 payload without a sequence (not answered): GIP
 * frames and client commands, as xone sends them.
 */
int ruxc_send_cmd0(struct ruxc_dev *xd, const void *payload, size_t len)
{
	int err;

	if (ruxc_gone(xd))
		return -ENODEV;
	mutex_lock(&xd->mcu_lock);
	err = ruxc_mcu_send(xd, 0, 0, payload, len);
	mutex_unlock(&xd->mcu_lock);
	return err;
}

/* Wipe the bulk OUT buffer (after key material went through it). */
void ruxc_out_wipe(struct ruxc_dev *xd)
{
	mutex_lock(&xd->mcu_lock);
	memzero_explicit(xd->out_buf, ruxc_mcu_msg_len(RUXC_MCU_MAX_PAYLOAD));
	mutex_unlock(&xd->mcu_lock);
}

/* ---- warm reset to ROM (mainline mt76x2u names) ---- */

/* mt76x2_reset_wlan(dev, true) */
static int ruxc_reset_wlan(struct ruxc_dev *xd)
{
	u32 val;
	int err;

	err = ruxc_rr(xd, RUXC_WLAN_FUN_CTRL, &val);
	if (err)
		return err;

	val &= ~RUXC_FRC_WL_ANT_SEL;
	if (val & RUXC_WLAN_EN) {
		err = ruxc_wr(xd, RUXC_WLAN_FUN_CTRL, val | RUXC_WLAN_RESET_RF);
		if (err)
			return err;
		fsleep(20);
	}

	err = ruxc_wr(xd, RUXC_WLAN_FUN_CTRL, val);
	if (err)
		return err;
	fsleep(20);

	err = ruxc_wr(xd, RUXC_WLAN_FUN_CTRL,
		      val | RUXC_WLAN_EN | RUXC_WLAN_CLK_EN);
	fsleep(20);
	return err;
}

/* mt76x2u_power_on_rf() and its patch, for RF unit 0 or 1 */
static int ruxc_power_on_rf(struct ruxc_dev *xd, int unit)
{
	int shift = unit ? 8 : 0;
	int err;

	err = ruxc_rmw(xd, RUXC_RF_CTRL, 0, BIT(shift));
	if (err)
		return err;
	fsleep(20);

	err = ruxc_rmw(xd, RUXC_RF_CTRL, 0,
		       (BIT(1) | BIT(3) | BIT(4) | BIT(5)) << shift);
	if (err)
		return err;
	fsleep(20);

	err = ruxc_rmw(xd, RUXC_RF_CTRL, BIT(2 + shift), 0);
	if (err)
		return err;
	fsleep(20);

	err = ruxc_rmw(xd, RUXC_RF_CTRL, 0, BIT(0) | BIT(16));
	if (err)
		return err;
	fsleep(1);

	err = ruxc_rmw(xd, RUXC_CFG | 0x001c, 0xff, 0);
	if (!err)
		err = ruxc_rmw(xd, RUXC_CFG | 0x001c, 0, 0x30);
	if (!err)
		err = ruxc_wr(xd, RUXC_CFG | 0x0014, 0x484f);
	if (err)
		return err;
	fsleep(1);

	err = ruxc_rmw(xd, RUXC_RF_CTRL, 0, BIT(17));
	if (err)
		return err;
	fsleep(200);

	err = ruxc_rmw(xd, RUXC_RF_CTRL, BIT(16), 0);
	if (err)
		return err;
	fsleep(100);

	err = ruxc_rmw(xd, RUXC_CFG | 0x014c, 0, BIT(19) | BIT(20));
	if (err)
		return err;
	return ruxc_rmw(xd, 0x0530, 0, 0x0f);
}

/* mt76x2u_power_on(); the MTCMOS ack is advisory, as in mainline. */
static int ruxc_power_on(struct ruxc_dev *xd, bool *ack)
{
	u32 val;
	int i, err;

	err = ruxc_rmw(xd, RUXC_MTC_CTRL, 0, RUXC_MTC_PWR_UP);
	if (err)
		return err;

	*ack = false;
	for (i = 0; i < 50; i++) {
		err = ruxc_rr(xd, RUXC_MTC_CTRL, &val);
		if (err)
			return err;
		if ((val & RUXC_MTC_ACK) == RUXC_MTC_ACK) {
			*ack = true;
			break;
		}
		fsleep(10 * USEC_PER_MSEC);
	}

	err = ruxc_rmw(xd, RUXC_MTC_CTRL, 0x7f << 16, 0);
	if (err)
		return err;
	fsleep(20);
	err = ruxc_rmw(xd, RUXC_MTC_CTRL, 0xf << 24, 0);
	if (err)
		return err;
	fsleep(20);
	err = ruxc_rmw(xd, RUXC_MTC_CTRL, 0, 0xf << 24);
	if (!err)
		err = ruxc_rmw(xd, RUXC_MTC_CTRL, 0xfff, 0);
	if (!err)
		err = ruxc_rmw(xd, RUXC_CFG | 0x1204, BIT(3), 0);
	if (!err)
		err = ruxc_rmw(xd, RUXC_CFG | 0x0080, 0, BIT(0));
	if (!err)
		err = ruxc_rmw(xd, RUXC_CFG | 0x0064, BIT(18), 0);
	if (!err)
		err = ruxc_power_on_rf(xd, 0);
	if (!err)
		err = ruxc_power_on_rf(xd, 1);
	return err;
}

/* mt76x02_wait_for_mac() */
static int ruxc_wait_for_mac(struct ruxc_dev *xd, u32 *mac)
{
	int i, err;

	for (i = 0; i < 100; i++) {
		err = ruxc_rr(xd, RUXC_MAC_CSR0, mac);
		if (err)
			return err;
		if (*mac && *mac != U32_MAX)
			return 0;
		fsleep(5 * USEC_PER_MSEC);
	}
	return -ETIMEDOUT;
}

/*
 * Reset the MCU to ROM (mt76x02u_mcu_fw_reset) and wait until FCE_DMA_ADDR
 * bit 0 (running) clears. Bit 31 is no ROM marker on this receiver: an
 * earlier firmware run latches it and it survives the reset (0x80000000
 * after a warm reset, 0x80000001 at a bind).
 */
static int ruxc_mcu_to_rom(struct ruxc_dev *xd, u32 *dma)
{
	int i, err;

	err = ruxc_dev_mode(xd, RUXC_DEV_MODE_ROM);
	if (err)
		return err;

	for (i = 0; i < RUXC_ROM_POLLS; i++) {
		fsleep(10 * USEC_PER_MSEC);
		err = ruxc_rr(xd, RUXC_FCE_DMA_ADDR, dma);
		if (err)
			return err;
		if (!(*dma & RUXC_DMA_RUNNING))
			return 0;
	}

	dev_err(&xd->intf->dev, "MCU reset: firmware still running, FCE_DMA_ADDR %#010x\n",
		*dma);
	return -ETIMEDOUT;
}

/*
 * Stop RX/TX, reset and power up the WLAN block, wait for the MAC, then
 * reset the MCU to ROM. Both IN endpoints keep being read throughout,
 * which also drains them.
 */
static int ruxc_warm_reset(struct ruxc_dev *xd, u32 *dma)
{
	bool ack;
	u32 mac;
	int err;

	err = ruxc_wr(xd, RUXC_MAC_SYS_CTRL, 0);
	if (err)
		return err;
	fsleep(20 * USEC_PER_MSEC);

	err = ruxc_reset_wlan(xd);
	if (!err)
		err = ruxc_power_on(xd, &ack);
	if (!err)
		err = ruxc_wait_for_mac(xd, &mac);
	if (err)
		return err;

	err = ruxc_mcu_to_rom(xd, dma);
	if (err)
		return err;

	dev_info(&xd->intf->dev, "warm reset: MTCMOS ack %s, MAC_CSR0 %#010x, MCU in ROM (FCE_DMA_ADDR %#010x)\n",
		 ack ? "yes" : "no", mac, *dma);
	return 0;
}

/* ---- firmware ---- */

static int ruxc_fw_stage(struct ruxc_dev *xd, const struct ruxc_fw_image *img,
			 int *chunks)
{
	static const struct { u32 addr, val; } setup[] = {
		{ RUXC_U3DMA_CFG, BIT(23) | BIT(22) },	/* bulk RX and TX */
		{ 0x0800, 1 },
		{ 0x09a0, 0x00400230 },
		{ 0x09a4, 1 },
		{ 0x09a8, 1 },
		{ 0x09c4, 0x44 },
		{ 0x0a6c, 3 },
	};
	struct ruxc_fw_chunk chunk;
	struct ruxc_fw_iter it;
	u32 expected, val = 0;
	int i, poll, err;

	for (i = 0; i < ARRAY_SIZE(setup); i++) {
		err = ruxc_wr(xd, setup[i].addr, setup[i].val);
		if (err)
			return err;
	}

	*chunks = 0;
	ruxc_fw_iter_init(&it, img);
	while (ruxc_fw_iter_next(&it, &chunk)) {
		err = ruxc_wr(xd, RUXC_FCE_DMA_ADDR, chunk.addr);
		if (!err)
			err = ruxc_wr(xd, RUXC_FCE_DMA_LEN, chunk.padded_len << 16);
		if (err)
			return err;

		/* The envelope zero-pads the block to padded_len. */
		mutex_lock(&xd->mcu_lock);
		err = ruxc_mcu_send(xd, 0, 0, chunk.data, chunk.len);
		mutex_unlock(&xd->mcu_lock);
		if (err)
			return err;

		expected = 0xc0000000 | chunk.padded_len << 16;
		for (poll = 0; poll < 50; poll++) {
			err = ruxc_rr(xd, RUXC_FCE_DMA_LEN, &val);
			if (err)
				return err;
			if (val == expected)
				break;
			fsleep(10 * USEC_PER_MSEC);
		}
		if (val != expected) {
			dev_err(&xd->intf->dev,
				"block %#x: DMA length %#010x, expected %#010x\n",
				chunk.addr, val, expected);
			return -ETIMEDOUT;
		}
		(*chunks)++;
	}

	return 0;
}

/*
 * RF patch, then DEV_MODE 0x12; poll FCE_DMA_ADDR, cleared just before,
 * until bit 0 (running) is set. The receiver stays on the bus through the
 * start (seen on hardware, cold and warm).
 */
static int ruxc_fw_start(struct ruxc_dev *xd, u32 *dma)
{
	int i, err;

	err = ruxc_wr(xd, RUXC_FCE_DMA_ADDR, 0);
	if (!err)
		err = ruxc_rmw(xd, RUXC_RF_CTRL, RUXC_RF_PATCH_BIT, 0);
	if (!err)
		err = ruxc_dev_mode(xd, RUXC_DEV_MODE_START);
	if (err)
		return err;

	for (i = 0; i < 300; i++) {
		err = ruxc_rr(xd, RUXC_FCE_DMA_ADDR, dma);
		if (err)
			return err;
		if (*dma & RUXC_DMA_RUNNING)
			return 0;
		fsleep(10 * USEC_PER_MSEC);
	}
	return -ETIMEDOUT;
}

static const char *ruxc_mcu_state(u32 dma)
{
	if (!dma)
		return "cold";
	if (dma & RUXC_DMA_RUNNING)
		return "firmware running";
	if (dma & RUXC_DMA_LATCHED)
		return "stopped";
	return "mid-upload";
}

/* The receiver's firmware file; on failure @why says what is wrong with it. */
static int ruxc_fw_get(struct ruxc_dev *xd, const struct firmware **fw,
		       struct ruxc_fw_image *img, struct ruxc_failure *why)
{
	int err;

	why->state = RUXC_RECEIVER_NO_FIRMWARE;
	/* Quiet: a missing file is looked for again and again. */
	err = firmware_request_nowarn(fw, xd->fw_name, &xd->intf->dev);
	if (err) {
		why->detail = err == -ENOENT ? "firmware file not found" :
			      "firmware file not readable";
		return err;
	}

	err = ruxc_fw_parse((*fw)->data, (*fw)->size, img);
	if (err) {
		why->detail = "firmware file damaged";
		release_firmware(*fw);
	}
	return err;
}

/* Upload and start the firmware, with a reset to ROM first unless cold. */
static int ruxc_fw_load(struct ruxc_dev *xd, const struct ruxc_fw_image *img,
			u32 dma)
{
	struct device *dev = &xd->intf->dev;
	/*
	 * The register reads 0 also after a start that did not come up, but
	 * the MCU may have left its ROM then.
	 */
	bool reset = dma != 0 || xd->uploaded;
	int chunks, err;

	if (reset) {
		err = ruxc_warm_reset(xd, &dma);
		if (err)
			return err;
	}

	err = ruxc_fw_stage(xd, img, &chunks);
	if (err)
		return err;

	xd->uploaded = true;
	err = ruxc_fw_start(xd, &dma);
	if (err) {
		dev_err(dev, "firmware start: %d\n", err);
		return err;
	}
	dev_info(dev, "firmware running: FCE_DMA_ADDR %#010x (%s path, %d blocks, ILM %zu + DLM %zu bytes)\n",
		 dma, reset ? "reset" : "cold", chunks, img->ilm_len,
		 img->dlm_len);
	return 0;
}

/*
 * Any nonzero FCE_DMA_ADDR (running, stopped after a reset, or a block
 * address left by an interrupted upload) takes the reset path. The first
 * MCU command follows the start at once: it was answered in 0-3 ms on
 * hardware, and the radio commands after it are retried.
 */
static int ruxc_bring_up(struct ruxc_dev *xd,
			 const struct ruxc_fw_image *img,
			 struct ruxc_failure *why)
{
	struct device *dev = &xd->intf->dev;
	static const __le32 q_select[] = {
		cpu_to_le32(RUXC_FUNC_Q_SELECT), cpu_to_le32(1),
	};
	enum ruxc_mcu_answer answer;
	u32 dma, mac;
	unsigned long t0;
	int err;
	u8 seq;

	why->detail = "the receiver does not answer";
	err = ruxc_rr(xd, RUXC_FCE_DMA_ADDR, &dma);
	if (!err)
		err = ruxc_rr(xd, RUXC_MAC_CSR0, &mac);
	if (err)
		return err;

	dev_info(dev, "start: FCE_DMA_ADDR %#010x (%s), MAC_CSR0 %#010x\n",
		 dma, ruxc_mcu_state(dma), mac);

	why->detail = "the firmware did not start";
	err = ruxc_fw_load(xd, img, dma);
	if (err)
		return err;

	t0 = jiffies;
	err = ruxc_mcu_cmd(xd, RUXC_MCU_FUN_SET_OP, q_select, sizeof(q_select),
			   &seq, &answer);
	if (err) {
		dev_err(dev, "MCU FUN_SET_OP Q_SELECT seq %u: %d\n", seq, err);
		return err;
	}
	dev_info(dev, "MCU FUN_SET_OP Q_SELECT seq %u: %s in %u ms\n", seq,
		 ruxc_answer_name(answer), jiffies_to_msecs(jiffies - t0));
	return answer == RUXC_MCU_DONE ? 0 : -EIO;
}

static void ruxc_log_in(struct ruxc_dev *xd, const char *when)
{
	int i;

	for (i = 0; i < RUXC_IN_COUNT; i++) {
		struct ruxc_in_ep *ep = &xd->in[i];

		dev_info(&xd->intf->dev,
			 "%s: IN %#04x %d in flight, %d parked, %d done (%lld B), %d errors, %d recovered, %d/%d released%s\n",
			 when, ep->addr, atomic_read(&ep->in_flight),
			 atomic_read(&ep->n_parked), atomic_read(&ep->done),
			 (long long)atomic64_read(&ep->bytes),
			 atomic_read(&ep->errors), atomic_read(&ep->recovered),
			 atomic_read(&ep->released),
			 atomic_read(&ep->allocated),
			 ep->slow ? ", slow retries" : "");
	}
}

/* Receiver numbers, for the names of what a receiver's clients get. */
static DEFINE_IDA(ruxc_receivers);

/* The bound receivers, for what they must know of each other. */
static LIST_HEAD(ruxc_bound);
/* Protects the list, and its entries' channels and addr_known. */
static DEFINE_MUTEX(ruxc_bound_lock);

static u16 ruxc_elsewhere_locked(struct ruxc_dev *xd)
{
	struct ruxc_dev *other;
	u16 channels = 0;

	lockdep_assert_held(&ruxc_bound_lock);
	list_for_each_entry(other, &ruxc_bound, bound)
		if (other != xd)
			channels |= other->channels;
	return channels;
}

/*
 * @xd uses other channels now: the others look at what they advertise. The
 * kick does nothing to a receiver that is not up yet or going away.
 */
static void ruxc_tell_others(struct ruxc_dev *xd)
{
	struct ruxc_dev *other;

	lockdep_assert_held(&ruxc_bound_lock);
	list_for_each_entry(other, &ruxc_bound, bound)
		if (other != xd)
			ruxc_channel_kick(other);
}

/* idle_timeout was given or written: every receiver looks at its controllers. */
static int ruxc_set_idle_timeout(const char *val,
				 const struct kernel_param *kp)
{
	struct ruxc_dev *xd;
	int err;

	err = param_set_uint_minmax(val, kp, 0, RUXC_IDLE_MINUTES_MAX);
	/* A typo in /etc/modprobe.d must not leave every controller dead. */
	if (err && THIS_MODULE->state != MODULE_STATE_LIVE) {
		pr_warn("ruxone_c: idle_timeout must be 0 to %u minutes; it stays at %u\n",
			RUXC_IDLE_MINUTES_MAX, *(unsigned int *)kp->arg);
		return 0;
	}
	if (err)
		return err;
	guard(mutex)(&ruxc_bound_lock);
	list_for_each_entry(xd, &ruxc_bound, bound)
		ruxc_idle_kick(xd);
	return 0;
}

bool ruxc_test_auth_fail(void)
{
	return test_auth_fail;
}

/* Minutes without use after which a controller is switched off; 0: never. */
unsigned int ruxc_idle_minutes(void)
{
	return READ_ONCE(idle_timeout);
}

/* The channels that the other receivers use or are moving to. */
u16 ruxc_channels_elsewhere(struct ruxc_dev *xd)
{
	guard(mutex)(&ruxc_bound_lock);
	return ruxc_elsewhere_locked(xd);
}

/**
 * ruxc_take_channels() - say which channels this receiver uses from now on
 * @xd: device
 * @channels: as BIT(channel table index)
 * @seen: what ruxc_channels_elsewhere() returned when they were chosen, or
 *	U16_MAX to take them in any case
 *
 * Return: false, with nothing changed, if another receiver uses any of
 * @channels that is not in @seen.
 */
bool ruxc_take_channels(struct ruxc_dev *xd, u16 channels, u16 seen)
{
	guard(mutex)(&ruxc_bound_lock);
	if (ruxc_elsewhere_locked(xd) & ~seen & channels)
		return false;
	if (xd->channels != channels) {
		xd->channels = channels;
		ruxc_tell_others(xd);
	}
	return true;
}

/* Another bound receiver with the radio address of @xd, or -1. */
static int ruxc_same_address(struct ruxc_dev *xd)
{
	struct ruxc_dev *other;

	guard(mutex)(&ruxc_bound_lock);
	xd->addr_known = true;
	list_for_each_entry(other, &ruxc_bound, bound)
		if (other != xd && other->addr_known &&
		    !memcmp(other->radio.addr, xd->radio.addr, RUXC_ADDR_LEN))
			return other->index;
	return -1;
}

/*
 * Say if the radio's address was set by the user or is shared with another
 * receiver; never the address itself.
 */
static void ruxc_check_address(struct ruxc_dev *xd, bool given)
{
	struct device *dev = &xd->intf->dev;
	int other;

	if (given)
		dev_info(dev, "radio address set by radio_address; controllers paired before must be paired again\n");
	else if (ruxc_address_counterfeit(xd->radio.addr))
		dev_warn(dev, "counterfeit receivers are known to share this receiver's radio address; if another receiver nearby disturbs it, set one with radio_address\n");
	other = ruxc_same_address(xd);
	if (other >= 0)
		dev_warn(dev, "rx%d has the same radio address, so controllers may connect to either; set one with radio_address\n",
			 other);
}

/* This receiver is not on air: the others need not look out for it. */
static void ruxc_off_air(struct ruxc_dev *xd)
{
	ruxc_take_channels(xd, 0, U16_MAX);
	guard(mutex)(&ruxc_bound_lock);
	xd->addr_known = false;
}

/* ---- start ---- */

/*
 * One attempt to bring the receiver up: the settings, the firmware file, the
 * firmware and the radio. On failure @why says what is shown.
 */
static int ruxc_attempt(struct ruxc_dev *xd,
			struct ruxc_receiver_status *status,
			struct ruxc_failure *why)
{
	struct device *dev = &xd->intf->dev;
	const struct firmware *fw;
	struct ruxc_fw_image img;
	u8 address[RUXC_ADDR_LEN];
	int entry, given, err;

	why->state = RUXC_RECEIVER_ERROR;
	why->final = true;
	if (channel && ruxc_channel_find(channel) < 0) {
		why->detail = "the channel parameter is not a supported channel";
		return -EINVAL;
	}
	given = ruxc_address_for_port(radio_address, dev_name(&xd->udev->dev),
				      address, &entry, &why->detail);
	if (given < 0) {
		dev_err(dev, "radio_address: entry %d is refused\n", entry);
		return given;
	}
	why->final = false;

	err = ruxc_fw_get(xd, &fw, &img, why);
	if (err)
		return err;
	status->firmware_loaded = true;
	sha256(fw->data, fw->size, status->firmware_sha256);

	why->state = RUXC_RECEIVER_ERROR;
	why->detail = "the receiver does not answer";
	err = ruxc_in_start_all(xd);
	if (err == -ENOMEM)
		why->detail = "out of memory";
	if (!err)
		err = ruxc_bring_up(xd, &img, why);
	release_firmware(fw);
	if (err)
		return err;

	why->detail = "the radio did not start";
	err = ruxc_radio_init(xd, channel, given ? address : NULL);
	if (!err)
		err = ruxc_radio_check(xd);
	if (!err && xd->starts <= test_start_errors)
		err = -EIO;
	if (err)
		return err;
	ruxc_check_address(xd, given);
	return 0;
}

/*
 * After a failed attempt: no beacon, nobody reads the receiver, and if its
 * MCU may have left the ROM, that is put back there (the next attempt or
 * probe resets the MAC and DMA), so that the chip is not left mid-start.
 */
static void ruxc_attempt_undo(struct ruxc_dev *xd)
{
	u32 dma;

	if (xd->radio.on && !ruxc_gone(xd))
		ruxc_radio_quiesce(xd);
	if (xd->uploaded && !ruxc_gone(xd) && !ruxc_mcu_to_rom(xd, &dma))
		dev_info(&xd->intf->dev, "start failed: MCU in ROM (FCE_DMA_ADDR %#010x)\n",
			 dma);
	ruxc_in_stop(xd);
	ruxc_off_air(xd);
	memset(&xd->radio, 0, sizeof(xd->radio));
}

/*
 * Whether the USB port @port may be reset now, and note that it is: a reset can
 * end in a new probe, and that must not lead to the next one. Under a lock.
 */
static bool ruxc_first_reset(const char *port)
{
	static struct {
		char port[32];
		unsigned long at;
	} last[4];
	int i, slot = 0;

	for (i = 0; i < ARRAY_SIZE(last); i++) {
		if (last[i].port[0] && !strcmp(last[i].port, port) &&
		    time_before(jiffies, last[i].at + RESET_AGAIN))
			return false;
		/* A free entry first, then the oldest. */
		if (last[slot].port[0] &&
		    (!last[i].port[0] ||
		     time_before(last[i].at, last[slot].at)))
			slot = i;
	}
	strscpy(last[slot].port, port);
	last[slot].at = jiffies;
	return true;
}

/*
 * Reset the receiver's USB port and stay bound. Loading the firmware again did
 * not bring missing beacons back; this did after a wake function was undone.
 * Fails if the receiver is being unbound meanwhile, and with -EALREADY if that
 * port was reset not long ago.
 */
static int ruxc_reset_port(struct ruxc_dev *xd)
{
	static DEFINE_MUTEX(lock);
	int err = usb_lock_device_for_reset(xd->udev, xd->intf);

	if (err)
		return err;
	scoped_guard(mutex, &lock)
		if (!ruxc_first_reset(dev_name(&xd->udev->dev)))
			err = -EALREADY;
	if (err) {
		usb_unlock_device(xd->udev);
		return err;
	}
	WRITE_ONCE(xd->resetter, current);
	err = usb_reset_device(xd->udev);
	WRITE_ONCE(xd->resetter, NULL);
	usb_unlock_device(xd->udev);
	return err;
}

/* The receiver may wake the system from sleep (its power/wakeup file). */
bool ruxc_may_wake(struct ruxc_dev *xd)
{
	return test_wake || device_may_wakeup(&xd->udev->dev);
}

/*
 * The driver has no suspend callbacks, so the USB core unbinds it when the
 * devices suspend and probes it again after the resume: the receiver starts
 * anew and its devices do not outlive the link of their controllers. This
 * runs before, while user space and the USB devices still work. A sleep that
 * fails before the devices' turn leaves the driver bound.
 */
static int ruxc_sleep(struct notifier_block *nb, unsigned long action,
		      void *unused)
{
	struct ruxc_dev *xd = container_of(nb, struct ruxc_dev, sleep);

	switch (action) {
	case PM_SUSPEND_PREPARE:
		ruxc_session_going(xd, RUXC_GOING_TO_SLEEP);
		break;
	case PM_HIBERNATION_PREPARE:
		ruxc_session_going(xd, RUXC_GOING_TO_HIBERNATE);
		break;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
		ruxc_session_stay(xd);
		break;
	}
	return NOTIFY_DONE;
}

/* The receiver is up: handle its events, and say so in the status files. */
static void ruxc_ready(struct ruxc_dev *xd,
		       struct ruxc_receiver_status *status)
{
	struct ruxc_session *s = &xd->s;

	if (test_auth_fail)
		dev_warn(&xd->intf->dev, "test_auth_fail is set: no controller can authenticate, their links are not encrypted\n");
	ruxc_session_start(xd, test_events, test_gip, test_pads,
			   min(test_busy, 100));
	WRITE_ONCE(xd->ready, true);
	xd->sleep.notifier_call = ruxc_sleep;
	xd->sleep_on = !register_pm_notifier(&xd->sleep);
	if (!xd->sleep_on)
		dev_warn(&xd->intf->dev, "controllers will stay on at suspend\n");
	ruxc_log_in(xd, "ready");

	status->state = RUXC_RECEIVER_READY;
	/* The channel work may have moved already. */
	scoped_guard(mutex, &s->lock) {
		status->channel = xd->radio.ch[xd->radio.cur].index;
		/* A controller that is there already found the receiver. */
		if (xd->silent && !s->associations)
			status->detail = RUXC_NO_BEACONS;
		if (!s->crypto_ok)
			status->detail = RUXC_NO_CRYPTO;
		ruxc_receiver_update(xd->rx, status);
	}

	if (test_in_error == 1 || test_in_error == 2) {
		xd->inject_status = test_in_error == 1 ? -EPROTO : -EPIPE;
		atomic_set(&xd->inject_left, RUXC_IN_COUNT * RUXC_URBS_PER_EP);
		dev_info(&xd->intf->dev, "test: ending all IN URBs with %d\n",
			 xd->inject_status);
		usb_kill_anchored_urbs(&xd->in[RUXC_IN_WLAN].anchor);
		usb_kill_anchored_urbs(&xd->in[RUXC_IN_CMD].anchor);
		/* Kills are synchronous; never rewrite a later real -ENOENT. */
		atomic_set(&xd->inject_left, 0);
	}
}

/* Bring the receiver up, or say why not and try again later. */
static void ruxc_start_work(struct work_struct *work)
{
	struct ruxc_dev *xd = container_of(to_delayed_work(work),
					   struct ruxc_dev, start);
	struct device *dev = &xd->intf->dev;
	struct ruxc_receiver_status status = { .firmware_name = xd->fw_name };
	struct ruxc_failure why = { };
	unsigned int wait;
	bool new;
	int err;

	if (xd->ready)
		return;
	xd->starts++;
	ruxc_receiver_begin(xd->rx);
	WRITE_ONCE(xd->starting, true);
	err = ruxc_attempt(xd, &status, &why);
	if (err == -ENOLINK && !xd->reset_done && !READ_ONCE(xd->ending)) {
		dev_warn(dev, "the radio sends no beacons, resetting the USB port\n");
		ruxc_attempt_undo(xd);
		/* From now on it is used as it is. */
		xd->reset_done = true;
		err = ruxc_reset_port(xd);
		if (err)
			dev_err(dev, "USB port not reset (%d)\n", err);
		err = ruxc_attempt(xd, &status, &why);
	}
	WRITE_ONCE(xd->starting, false);
	if (!err) {
		ruxc_ready(xd, &status);
		return;
	}

	ruxc_attempt_undo(xd);
	/* Unbound or unplugged meanwhile: no failure to report. */
	if (READ_ONCE(xd->ending) || ruxc_gone(xd))
		return;

	new = ruxc_retry_failed(&xd->retry, &why, &wait);
	if (new && wait)
		dev_err(dev, "not started: %s (%d); trying again, first in %u s\n",
			why.detail, err, wait / 1000);
	else if (new)
		dev_err(dev, "not started: %s\n", why.detail);
	/* Before the status: a restart written after that comes at once. */
	if (wait)
		queue_delayed_work(system_long_wq, &xd->start,
				   msecs_to_jiffies(wait));
	status.state = why.state;
	status.detail = why.detail;
	ruxc_receiver_update(xd->rx, &status);
}

/*
 * No start from now on; one in progress gives up, which takes up to a few
 * seconds. After this xd->ready does not change.
 */
static void ruxc_end_starts(struct ruxc_dev *xd)
{
	ruxc_receiver_close(xd->rx);
	WRITE_ONCE(xd->ending, true);
	cancel_delayed_work_sync(&xd->start);
}

/* ---- USB driver ---- */

/* Nothing of the session may run any more. */
static void ruxc_free(struct ruxc_dev *xd)
{
	scoped_guard(mutex, &ruxc_bound_lock) {
		list_del(&xd->bound);
		if (xd->channels)
			ruxc_tell_others(xd);
	}
	ida_free(&ruxc_receivers, xd->index);
	kfree(xd->out_buf);
	kfree(xd);
}

/*
 * The models differ in nothing else that xone knows of. That the others also
 * have their endpoints on interface 0 is assumed; xone does not look at its
 * number.
 */
static const struct usb_device_id ruxc_ids[] = {
	{ USB_DEVICE_INTERFACE_NUMBER(RUXC_VID, 0x02fe, 0),
	  .driver_info = (kernel_ulong_t)RUXC_FW_02FE },
	{ USB_DEVICE_INTERFACE_NUMBER(RUXC_VID, 0x02e6, 0),
	  .driver_info = (kernel_ulong_t)RUXC_FW_02E6 },
	{ USB_DEVICE_INTERFACE_NUMBER(RUXC_VID, 0x02f9, 0),
	  .driver_info = (kernel_ulong_t)RUXC_FW_02F9 },
	{ USB_DEVICE_INTERFACE_NUMBER(RUXC_VID, 0x091e, 0),
	  .driver_info = (kernel_ulong_t)RUXC_FW_091E },
	{ }
};
MODULE_DEVICE_TABLE(usb, ruxc_ids);

static int ruxc_probe(struct usb_interface *intf,
		      const struct usb_device_id *id)
{
	static const u8 eps[] = { RUXC_EP_IN_WLAN, RUXC_EP_IN_CMD,
				  RUXC_EP_OUT, 0 };
	struct ruxc_dev *xd;
	int i, err;

	/* An ID added through new_id has no known firmware. */
	id = usb_match_id(intf, ruxc_ids);
	if (!id) {
		dev_err(&intf->dev, "not a known receiver model or interface\n");
		return -ENODEV;
	}
	if (!usb_check_bulk_endpoints(intf, eps))
		return -ENODEV;

	xd = kzalloc_obj(*xd, GFP_KERNEL);
	if (!xd)
		return -ENOMEM;

	xd->out_buf = kmalloc(ruxc_mcu_msg_len(RUXC_MCU_MAX_PAYLOAD),
			      GFP_KERNEL);
	if (!xd->out_buf) {
		kfree(xd);
		return -ENOMEM;
	}
	xd->index = ida_alloc(&ruxc_receivers, GFP_KERNEL);
	if (xd->index < 0) {
		err = xd->index;
		kfree(xd->out_buf);
		kfree(xd);
		return err;
	}

	xd->udev = interface_to_usbdev(intf);
	xd->intf = intf;
	xd->fw_name = (const char *)id->driver_info;
	xd->beacons_known = !strcmp(xd->fw_name, RUXC_FW_02FE);
	xd->in[RUXC_IN_WLAN].addr = RUXC_EP_IN_WLAN;
	xd->in[RUXC_IN_WLAN].len = RUXC_LEN_WLAN;
	xd->in[RUXC_IN_CMD].addr = RUXC_EP_IN_CMD;
	xd->in[RUXC_IN_CMD].len = RUXC_LEN_CMD;
	for (i = 0; i < RUXC_IN_COUNT; i++) {
		xd->in[i].xd = xd;
		init_usb_anchor(&xd->in[i].anchor);
		init_usb_anchor(&xd->in[i].parked);
		INIT_DELAYED_WORK(&xd->in[i].recover, ruxc_in_recover);
	}
	mutex_init(&xd->mcu_lock);
	spin_lock_init(&xd->answer_lock);
	init_completion(&xd->answer_done);
	INIT_LIST_HEAD(&xd->bound);
	INIT_DELAYED_WORK(&xd->start, ruxc_start_work);
	err = ruxc_session_init(xd);
	if (err) {
		ruxc_free(xd);
		return err;
	}

	scoped_guard(mutex, &ruxc_bound_lock)
		list_add_tail(&xd->bound, &ruxc_bound);

	err = ruxc_receiver_new(xd);
	if (err) {
		ruxc_session_free(xd);
		mutex_destroy(&xd->mcu_lock);
		ruxc_free(xd);
		return err;
	}

	usb_set_intfdata(intf, xd);
	queue_delayed_work(system_long_wq, &xd->start, 0);
	return 0;
}

static void ruxc_disconnect(struct usb_interface *intf)
{
	struct ruxc_dev *xd = usb_get_intfdata(intf);

	ruxc_end_starts(xd);
	if (xd->ready) {
		ruxc_log_in(xd, "disconnect");
		/* Clients and beacon off while both IN endpoints are read. */
		ruxc_session_stop(xd);
		/* Waits for a notice that is being handled. */
		if (xd->sleep_on)
			unregister_pm_notifier(&xd->sleep);
		ruxc_session_cleanup(xd);
		ruxc_in_stop(xd);
	}
	ruxc_log_in(xd, "stopped");
	usb_set_intfdata(intf, NULL);
	ruxc_receiver_free(xd->rx);
	ruxc_session_free(xd);
	mutex_destroy(&xd->mcu_lock);
	ruxc_free(xd);
}

/*
 * The system goes down; USB still works. Before a power-off or halt the
 * controllers are switched off. For a restart (also kexec) they stay on, as
 * with xone, and find the receiver again. The driver core holds the device
 * lock, so neither probe nor disconnect runs meanwhile.
 */
static void ruxc_shutdown(struct usb_interface *intf)
{
	struct ruxc_dev *xd = usb_get_intfdata(intf);

	if (!xd || (system_state != SYSTEM_POWER_OFF &&
		    system_state != SYSTEM_HALT))
		return;
	ruxc_end_starts(xd);
	if (xd->ready)
		ruxc_session_going(xd, RUXC_GOING_OFF);
}

/*
 * Only the reset of a start (ruxc_reset_port()) leaves the driver bound. For
 * any other one the USB core unbinds it and probes it again.
 */
static int ruxc_pre_reset(struct usb_interface *intf)
{
	struct ruxc_dev *xd = usb_get_intfdata(intf);

	return !xd || READ_ONCE(xd->resetter) != current;
}

static int ruxc_post_reset(struct usb_interface *intf)
{
	return 0;
}

static struct usb_driver ruxc_driver = {
	.name = "ruxone_c",
	.probe = ruxc_probe,
	.disconnect = ruxc_disconnect,
	.pre_reset = ruxc_pre_reset,
	.post_reset = ruxc_post_reset,
	.shutdown = ruxc_shutdown,
	.id_table = ruxc_ids,
	.disable_hub_initiated_lpm = 1,
	/* Disconnect still talks to a present receiver; it kills its URBs. */
	.soft_unbind = 1,
};

static int __init ruxc_init(void)
{
	int err;

	err = ruxc_class_register();
	if (err)
		return err;
	err = usb_register(&ruxc_driver);
	if (err)
		ruxc_class_unregister();
	return err;
}
module_init(ruxc_init);

static void __exit ruxc_exit(void)
{
	usb_deregister(&ruxc_driver);
	ruxc_class_unregister();
}
module_exit(ruxc_exit);

MODULE_FIRMWARE(RUXC_FW_02FE);
MODULE_FIRMWARE(RUXC_FW_02E6);
MODULE_FIRMWARE(RUXC_FW_02F9);
MODULE_FIRMWARE(RUXC_FW_091E);
MODULE_DESCRIPTION("Xbox Wireless adapter receiver");
MODULE_LICENSE("GPL");
MODULE_VERSION("0.2.1");
