// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * One input device per controller that is ready. A gamepad's is as xone's
 * driver registers it: name "Microsoft Xbox Controller", BUS_VIRTUAL, the
 * announced vendor and product, firmware major and minor as the version,
 * its buttons, sticks, triggers and D-pad, Share where the identify reply
 * lists it, the Elite paddles and profile, and force feedback through the
 * memoryless helper (FF_RUMBLE, strong motor left, weak motor right). The
 * instruments, arcade sticks and wheels of ruxc_controls.c get theirs with
 * their own name and controls and without force feedback. The controls and
 * the reports are the business of the device's driver (ruxc_driver.c).
 *
 * The helper calls the play function in atomic context, so play only stores
 * the magnitudes and queues the session's rumble work, which sends the packet
 * under the session lock. The client's rumble files (ruxc_controller.c) queue
 * it too, and so does its input while the trigger motors follow the triggers.
 * What to send when is decided in ruxc_gamepad.c. The play function finds its
 * pad through the input device's driver data under ruxc_ff_lock; removal
 * clears it there first, so the helper may outlive the pad.
 */
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "ruxc.h"

struct ruxc_pad {
	struct ruxc_dev *xd;
	struct input_dev *input;
	struct ruxc_gip_input data;	/* the client's driver_data */
	char phys[64];

	/* Under ruxc_ff_lock. */
	u16 strong, weak;
	bool ff_new;

	/* Under the session lock. */
	struct ruxc_gp_rumble rumble;
	bool follow;			/* as of the last rumble work */
	struct ruxc_idle_controls controls;
	bool buzzed;			/* a motor ran since the last look */
	unsigned int reports, refused, rumbles, rumble_failed;
};

static DEFINE_SPINLOCK(ruxc_ff_lock);

static struct device *ruxc_dev_of(struct ruxc_dev *xd)
{
	return &xd->intf->dev;
}

static int ruxc_ff_play(struct input_dev *dev, void *data,
			struct ff_effect *effect)
{
	struct ruxc_pad *pad;
	unsigned long flags;

	if (effect->type != FF_RUMBLE)
		return 0;
	spin_lock_irqsave(&ruxc_ff_lock, flags);
	pad = input_get_drvdata(dev);
	if (pad && pad->xd->s.ff_on) {
		pad->strong = effect->u.rumble.strong_magnitude;
		pad->weak = effect->u.rumble.weak_magnitude;
		pad->ff_new = true;
		mod_delayed_work(system_percpu_wq, &pad->xd->s.rumble, 0);
	}
	spin_unlock_irqrestore(&ruxc_ff_lock, flags);
	return 0;
}

static bool ruxc_pad_is_gamepad(const struct ruxc_pad *pad)
{
	return pad->data.driver == &ruxc_driver_gamepad;
}

static void ruxc_pad_free(struct ruxc_dev *xd, struct ruxc_client *c,
			  struct ruxc_pad *pad);

/**
 * ruxc_pad_add() - input device for a controller
 * @xd: device
 * @c: client, under the session lock
 * @k: its controls, or NULL for a gamepad
 *
 * With @k one that is there already is replaced, and stays if that fails.
 */
void ruxc_pad_add(struct ruxc_dev *xd, struct ruxc_client *c,
		  const struct ruxc_controls *k)
{
	struct ruxc_gip_client *g = c->gip;
	struct ruxc_pad *pad, *old = c->pad;
	struct input_dev *in;
	int n, err;

	if (!g || (old && !k))
		return;
	pad = kzalloc_obj(*pad, GFP_KERNEL);
	in = input_allocate_device();
	if (!pad || !in) {
		err = -ENOMEM;
		goto fail;
	}
	pad->xd = xd;
	pad->input = in;
	pad->data.feat = g->feat;
	pad->data.driver = &ruxc_driver_gamepad;
	if (k) {
		pad->data.controls = *k;
		pad->data.driver = ruxc_gip_find_driver(k->class);
	}
	n = usb_make_path(xd->udev, pad->phys, sizeof(pad->phys));
	if (n > 0)
		snprintf(pad->phys + n, sizeof(pad->phys) - n, "/client%d",
			 c->wcid);

	in->name = pad->data.driver->name;
	in->phys = pad->phys;
	in->id.bustype = BUS_VIRTUAL;
	in->id.vendor = g->vendor;
	in->id.product = g->product;
	in->id.version = g->fw[0] << 8 | g->fw[1];
	in->dev.parent = ruxc_controller_parent(c);
	input_set_drvdata(in, pad);
	g->driver_data = &pad->data;
	err = pad->data.driver->setup_input(g, in);
	if (err)
		goto fail;
	if (ruxc_pad_is_gamepad(pad)) {
		input_set_capability(in, EV_FF, FF_RUMBLE);
		err = input_ff_create_memless(in, NULL, ruxc_ff_play);
		if (err)
			goto fail;
	}
	err = input_register_device(in);
	if (err)
		goto fail;	/* frees the memless state with the device */
	c->pad = pad;
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: input device %s registered (%04x:%04x version %04x)\n",
			     c->wcid, dev_name(&in->dev), in->id.vendor, in->id.product,
			     in->id.version);
	if (old)
		ruxc_pad_free(xd, c, old);
	return;
fail:
	g->driver_data = old ? &old->data : NULL;
	input_free_device(in);
	kfree(pad);
	dev_err_ratelimited(ruxc_dev_of(xd), "client %d: no input device (%d)\n", c->wcid,
			    err);
}

/* What a message did to the controls. @report: an input report. */
static void ruxc_pad_idle(struct ruxc_pad *pad, bool report)
{
	const struct ruxc_controls *k = &pad->data.controls;

	if (ruxc_pad_is_gamepad(pad))
		ruxc_idle_state(&pad->controls, ruxc_gp_axes, RUXC_GP_AXES,
				true, &pad->data.st, report);
	else
		ruxc_idle_state(&pad->controls, k->axes, k->n_axes,
				k->class == RUXC_GP_CLASS_ARCADE_STICK,
				&pad->data.st, report);
}

static bool ruxc_pad_buzzes(const struct ruxc_pad *pad)
{
	return memchr_inv(&pad->rumble.sent, 0, sizeof(pad->rumble.sent));
}

/**
 * ruxc_pad_used() - whether somebody uses a client's input device
 * @c: client, under the session lock
 *
 * Return: true if a control was used or a motor ran since the last call, or
 * a control is held or a motor runs.
 */
bool ruxc_pad_used(struct ruxc_client *c)
{
	struct ruxc_pad *pad = c->pad;
	bool used;

	if (!pad)
		return false;
	used = ruxc_idle_take(&pad->controls) || pad->buzzed ||
	       ruxc_pad_buzzes(pad);
	pad->buzzed = false;
	return used;
}

/**
 * ruxc_pad_input() - an input message of a client that is ready
 * @c: client, under the session lock
 * @cmd: GIP command (input, raw report, virtual key)
 * @data: payload
 * @len: its length
 *
 * The device's driver reads it.
 */
void ruxc_pad_input(struct ruxc_client *c, u8 cmd, const u8 *data,
		    size_t len)
{
	const struct ruxc_gip_driver *driver;
	struct ruxc_pad *pad = c->pad;
	int err;

	if (!pad)
		return;
	driver = pad->data.driver;
	if (cmd == RUXC_GP_CMD_INPUT)
		err = driver->handle_input_report(c->gip, pad->input, data, len);
	else if (cmd != RUXC_GP_CMD_RAW_REPORT)
		err = ruxc_gip_guide_button(c->gip, pad->input, data, len);
	else if (driver->handle_raw_report)
		err = driver->handle_raw_report(c->gip, pad->input, data, len);
	else
		err = 0;	/* nothing in it for this device */
	if (err) {
		pad->refused++;
		return;
	}
	pad->reports++;
	input_sync(pad->input);
	ruxc_pad_idle(pad, cmd == RUXC_GP_CMD_INPUT);
	if (pad->follow && cmd == RUXC_GP_CMD_INPUT &&
	    ruxc_gp_rumble_running(&pad->rumble))
		ruxc_rumble_kick(c->xd);
}

/**
 * ruxc_pad_release() - let go of every control of a client's input device
 * @c: client that is being switched off, under the session lock
 */
void ruxc_pad_release(struct ruxc_client *c)
{
	struct ruxc_pad *pad = c->pad;

	if (!pad)
		return;
	ruxc_gip_release(&pad->data, pad->input);
	input_sync(pad->input);
}

/**
 * ruxc_pad_remove() - unregister a client's input device
 * @xd: device
 * @c: client, under the session lock (or after ruxc_session_stop())
 */
void ruxc_pad_remove(struct ruxc_dev *xd, struct ruxc_client *c)
{
	struct ruxc_pad *pad = c->pad;

	if (!pad)
		return;
	c->pad = NULL;
	if (c->gip)
		c->gip->driver_data = NULL;
	ruxc_pad_free(xd, c, pad);
}

static void ruxc_pad_free(struct ruxc_dev *xd, struct ruxc_client *c,
			  struct ruxc_pad *pad)
{
	spin_lock_irq(&ruxc_ff_lock);
	input_set_drvdata(pad->input, NULL);
	spin_unlock_irq(&ruxc_ff_lock);
	input_unregister_device(pad->input);
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: input device removed (%u reports, %u refused, %u rumble packets, %u failed)\n",
			     c->wcid, pad->reports, pad->refused, pad->rumbles,
			     pad->rumble_failed);
	kfree(pad);
}

/**
 * ruxc_pad_rumble_stop() - stop a client's motors now
 * @c: client, under the session lock
 * @only_running: only if the last packet may have left a motor running
 *
 * Levels the play function stored and not sent yet are dropped, so the
 * rumble work does not start the motors again. The stop keeps the 10 ms
 * gap after the last packet (it may wait that long).
 *
 * Return: 0 when the stop went out, 1 when none was needed (no input
 * device or no gamepad, not authenticated, or motors off with
 * @only_running), or the send error.
 */
int ruxc_pad_rumble_stop(struct ruxc_client *c, bool only_running)
{
	static const struct ruxc_gp_motors off;
	struct ruxc_pad *pad = c->pad;
	u64 wait;
	int err;

	if (!pad || !ruxc_pad_is_gamepad(pad) || !c->gip ||
	    !ruxc_gip_drives(c->gip))
		return 1;
	spin_lock_irq(&ruxc_ff_lock);
	pad->strong = 0;
	pad->weak = 0;
	pad->ff_new = false;
	spin_unlock_irq(&ruxc_ff_lock);
	ruxc_gp_rumble_clear(&pad->rumble);
	if (only_running && !ruxc_gp_rumble_running(&pad->rumble))
		return 1;
	wait = ruxc_gp_rumble_gap(&pad->rumble, ktime_get_ns());
	if (wait)
		usleep_range(div_u64(wait, 1000) + 1, div_u64(wait, 1000) + 200);
	err = ruxc_gip_send_rumble(c->gip, &off);
	ruxc_gp_rumble_sent(&pad->rumble, &off, !err, ktime_get_ns());
	if (err)
		pad->rumble_failed++;
	else
		pad->rumbles++;
	return err;
}

/* Send what the game and the files want, keeping the gap; @wait: next run. */
static void ruxc_pad_rumble(struct ruxc_client *c, u64 *wait)
{
	struct ruxc_pad *pad = c->pad;
	const s32 *pulled = &pad->data.st.abs[RUXC_GP_AXIS_TRIGGER];
	struct ruxc_gp_rumble_files files;
	struct ruxc_gp_motors motors;
	u16 strong, weak;
	bool asked;
	u64 w;
	int err;

	spin_lock_irq(&ruxc_ff_lock);
	asked = pad->ff_new;
	pad->ff_new = false;
	strong = pad->strong;
	weak = pad->weak;
	spin_unlock_irq(&ruxc_ff_lock);
	if (asked)
		ruxc_gp_rumble_request(&pad->rumble, strong, weak);
	ruxc_controller_take_rumble(c->controller, &files);
	pad->follow = files.follow;
	ruxc_gp_rumble_tests(&pad->rumble, &files, ktime_get_ns());

	if (ruxc_gp_rumble_poll(&pad->rumble, &files, pulled, ktime_get_ns(),
				&w, &motors) && !w) {
		err = ruxc_gip_send_rumble(c->gip, &motors);
		/* They ran until now. */
		pad->buzzed |= ruxc_pad_buzzes(pad);
		ruxc_gp_rumble_sent(&pad->rumble, &motors, !err,
				    ktime_get_ns());
		if (err) {
			pad->rumble_failed++;
			dev_err_ratelimited(ruxc_dev_of(c->xd), "client %d: rumble send failed (%d)\n",
					    c->wcid, err);
		} else {
			pad->rumbles++;
			pad->buzzed |= ruxc_pad_buzzes(pad);
		}
	}
	/* Waiting for the gap, the end of a test or a failed send. */
	if (ruxc_gp_rumble_poll(&pad->rumble, &files, pulled, ktime_get_ns(),
				&w, &motors))
		*wait = *wait ? min(*wait, max(w, 1)) : max(w, 1);
}

void ruxc_rumble_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, rumble);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	u64 hold, wait = 0;
	int i;

	mutex_lock(&s->lock);
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		/* Not around a channel switch; a send takes time. */
		hold = ruxc_channel_hold(xd);
		if (hold) {
			wait = hold * NSEC_PER_MSEC;
			break;
		}
		if (s->clients[i].used && s->clients[i].pad &&
		    ruxc_pad_is_gamepad(s->clients[i].pad) &&
		    s->clients[i].gip && !s->clients[i].off)
			ruxc_pad_rumble(&s->clients[i], &wait);
	}
	mutex_unlock(&s->lock);
	if (wait)
		schedule_delayed_work(&s->rumble,
				      usecs_to_jiffies(div_u64(wait, 1000) + 1));
}

/* Look at the rumble again: a file was written or a trigger moved. */
void ruxc_rumble_kick(struct ruxc_dev *xd)
{
	unsigned long flags;

	spin_lock_irqsave(&ruxc_ff_lock, flags);
	if (xd->s.ff_on)
		mod_delayed_work(system_percpu_wq, &xd->s.rumble, 0);
	spin_unlock_irqrestore(&ruxc_ff_lock, flags);
}

/* No more plays reach the work; then the work is stopped. */
void ruxc_ff_stop(struct ruxc_dev *xd)
{
	spin_lock_irq(&ruxc_ff_lock);
	xd->s.ff_on = false;
	spin_unlock_irq(&ruxc_ff_lock);
	cancel_delayed_work_sync(&xd->s.rumble);
}

void ruxc_ff_start(struct ruxc_dev *xd)
{
	spin_lock_irq(&ruxc_ff_lock);
	xd->s.ff_on = true;
	spin_unlock_irq(&ruxc_ff_lock);
}
