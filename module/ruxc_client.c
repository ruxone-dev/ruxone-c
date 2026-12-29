// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Wireless clients: receive events, pairing window, pair response,
 * association with client slots, removal and the receiver LED.
 *
 * Events are decoded in IN completion context into small records (data
 * frames with their body) and handled in process context, one at a time,
 * under the session lock. Each client gets a GIP host state (ruxc_gip.c)
 * linked to the receiver by two operations: send GIP bytes as a data frame
 * and install the link key; an encryption request after the key install
 * is answered with the enable-encryption client command. Once a controller
 * is ready it gets an input device (ruxc_input.c), a battery
 * (ruxc_battery.c) and an LED device (ruxc_light.c), and a Chatpad plugged
 * into it a keyboard (ruxc_chatpad.c), removed with the client. Each client
 * has status files from the association on (ruxc_controller.c); one that is
 * asked to through them, and all when the system powers off or goes to sleep,
 * are switched off.
 * ruxc_channel.c moves them to another channel when the current one stays
 * busy; its work runs here.
 *
 * The client commands and frames follow xone's transport/mt76.c and
 * dongle.c. Unlike xone, a repeated association request from a known
 * controller is answered: the client is removed and added again, as
 * Windows' driver does after a loss (seen in USB captures). See NOTICE.md.
 */
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <linux/unaligned.h>

#include <crypto/utils.h>

#include "ruxc.h"

#define MS_ADD_CLIENT		0x01
#define MS_REMOVE_CLIENT	0x02

#define SWITCH_DRAIN_MS		20	/* frames from the old channel */

#define PAIRING_WINDOW_S	60
#define TICK			HZ
#define RUXC_PLUGS_LOGGED	16	/* per client */
#define POWER_OFF_MAX_MS	5000	/* a shutdown waits this long (xone) */
#define RUXC_ENCRYPT_TRIES	5	/* one a second */
#define RESET_RETRY_MS		5000	/* the USB core may drop a reset */
#define POWER_OFF_LOOK_MS	250ULL	/* to notice an unplug meanwhile */
#define IDLE_LOOK_MS		5000ULL	/* for what does not tell, as often as the load is read */

#define WCID_ADDR(w)		(0x1800 + 8 * (w))
#define WCID_KEY(w)		(0x8000 + 32 * (w))
#define WCID_IV(w)		(0xa000 + 8 * (w))
#define WCID_ATTR(w)		(0xa800 + 4 * (w))

static struct device *ruxc_dev_of(struct ruxc_dev *xd)
{
	return &xd->intf->dev;
}

static u32 ruxc_idle_led(struct ruxc_dev *xd)
{
	int i;

	for (i = 0; i < RUXC_MAX_CLIENTS; i++)
		if (xd->s.clients[i].used)
			return RUXC_LED_ON;
	return RUXC_LED_OFF;
}

/* ---- receive (completion context) ---- */

/**
 * ruxc_rx_message() - handle one message from a bulk IN endpoint
 * @xd: device
 * @msg: the message (not a command answer)
 * @len: its length
 *
 * Counts data and malformed frames; queues events for the event work
 * while the session accepts them. Data frames leave part of the queue
 * free, and requests to pair or associate, which anybody can send, a smaller
 * one, so that neither pushes out an event that nobody repeats (a lost
 * client). The works run on system_long_wq: receiver commands can
 * take seconds. Runs in completion context.
 */
void ruxc_rx_message(struct ruxc_dev *xd, const u8 *msg, size_t len)
{
	struct ruxc_session *s = &xd->s;
	struct ruxc_rx_event ev;
	unsigned long flags;
	unsigned int i, room = RUXC_EVENT_QUEUE;
	bool sound = false;

	ev.kind = ruxc_rx_decode(msg, len, &ev);
	ev.epoch = atomic_read(&s->epoch);
	switch (ev.kind) {
	case RUXC_RX_NONE:
		return;
	case RUXC_RX_BAD:
		atomic_inc(&s->rx_bad);
		return;
	case RUXC_RX_DATA:
		atomic_inc(&s->rx_data);
		if (ev.protected)
			atomic_inc(&s->rx_data_protected);
		room = RUXC_EVENT_DATA_MAX;
		/* The event only counts the frame then, if there is room. */
		sound = ruxc_sound_receive(xd, ev.wcid, ev.protected, ev.data,
					   ev.data_len);
		if (sound) {
			ev.data_len = 0;
			room = RUXC_EVENT_SOUND_MAX;
		}
		break;
	case RUXC_RX_PAIR:
		room = RUXC_EVENT_JOIN_MAX;
		break;
	case RUXC_RX_ASSOC:
		room = RUXC_EVENT_JOIN_MAX;
		/*
		 * Receive is promiscuous while pairing: keep only requests
		 * addressed to this receiver (RA or BSSID).
		 */
		if (memcmp(ev.ra, xd->radio.addr, RUXC_ADDR_LEN) &&
		    memcmp(ev.bssid, xd->radio.addr, RUXC_ADDR_LEN)) {
			atomic_inc(&s->rx_other_bss);
			return;
		}
		break;
	default:
		break;
	}

	spin_lock_irqsave(&s->ev_lock, flags);
	if (!s->ev_on || s->ev_count >= room) {
		if (!sound)
			atomic_inc(&s->ev_dropped);
	} else {
		i = (s->ev_head + s->ev_count) % RUXC_EVENT_QUEUE;
		if (ev.kind == RUXC_RX_DATA && ev.data_len)
			memcpy(s->ev_body + i * RUXC_DATA_MAX, ev.data,
			       ev.data_len);
		ev.data = NULL;
		s->ev[i] = ev;
		s->ev_count++;
		queue_work(system_long_wq, &s->events);
	}
	spin_unlock_irqrestore(&s->ev_lock, flags);
}

/* ---- clients (process context, session lock held) ---- */

/* The LED for the clients there are now; the tick retries a failure. */
static int ruxc_update_led(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;
	int err = ruxc_set_led(xd, ruxc_idle_led(xd));

	s->led_pending = err;
	if (err)
		queue_delayed_work(system_long_wq, &s->tick, TICK);
	return err;
}

/* Show the end of the pairing window in the status files. */
static void ruxc_show_pairing(struct ruxc_dev *xd)
{
	ruxc_receiver_set_pairing(xd->rx, xd->s.pairing ?
				  xd->s.pairing_end : 0);
}

/*
 * Pairing off. On failure the window stays open, also in the status files,
 * and the tick tries again about a second later.
 */
static int ruxc_pairing_off(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;
	int err;

	if (!s->pairing)
		return 0;
	err = ruxc_set_pairing(xd, false);
	if (err) {
		s->pairing_closing = true;
		s->pairing_end = ruxc_now_ms(xd) + MSEC_PER_SEC;
		ruxc_show_pairing(xd);
		return err;
	}
	s->pairing = false;
	s->pairing_closing = false;
	ruxc_show_pairing(xd);
	return ruxc_update_led(xd);
}

/* Open the pairing window for @seconds; @how asked for it. */
static int ruxc_pairing_on(struct ruxc_dev *xd, unsigned int seconds,
			   const char *how)
{
	struct ruxc_session *s = &xd->s;
	int err;

	/* Deadline first: whatever fails below, the tick ends the window. */
	s->pairing = true;
	s->pairing_closing = false;
	s->pairing_end = ruxc_now_ms(xd) + seconds * MSEC_PER_SEC;
	queue_delayed_work(system_long_wq, &s->tick, TICK);

	err = ruxc_set_pairing(xd, true);
	if (!err)
		err = ruxc_set_led(xd, RUXC_LED_BLINK);
	if (!err) {
		ruxc_show_pairing(xd);
		dev_info(ruxc_dev_of(xd), "%s: pairing on for %u s\n", how,
			 seconds);
		return 0;
	}

	/* No window after a failed start: end it now (the tick retries). */
	dev_err(ruxc_dev_of(xd), "%s: pairing failed (%d), %s\n",
		how, err, ruxc_pairing_off(xd) ? "turning it off again later" :
		"turned off again");
	return err;
}

/* What was last written to the receiver's "pairing" file. */
static void ruxc_pairing_asked(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;
	int seconds = ruxc_receiver_take_pairing(xd->rx);

	/* A window that is being closed has to be opened again. */
	if (seconds > 0 && (!s->pairing || s->pairing_closing)) {
		ruxc_pairing_on(xd, seconds, "status files");
	} else if (seconds > 0) {
		s->pairing_end = ruxc_now_ms(xd) + seconds * MSEC_PER_SEC;
		ruxc_show_pairing(xd);
		dev_info(ruxc_dev_of(xd), "status files: pairing on for %d s more\n",
			 seconds);
	} else if (!seconds && s->pairing) {
		dev_info(ruxc_dev_of(xd), "status files: pairing off%s\n",
			 ruxc_pairing_off(xd) ?
			 " (receiver update failed, retrying)" : "");
	}
}

static int ruxc_find(struct ruxc_dev *xd, const u8 *addr)
{
	int i;

	for (i = 0; i < RUXC_MAX_CLIENTS; i++)
		if (xd->s.clients[i].used &&
		    !memcmp(xd->s.clients[i].addr, addr, RUXC_ADDR_LEN))
			return i + 1;
	return 0;
}

/* ---- GIP link to one client ---- */

/*
 * test_gip: simulated pads A to H, as many as Microsoft documents for one
 * receiver. The address is the first one's; the others count up from it.
 */
#define RUXC_SIM_PADS	8
static const u8 test_pad_sim[RUXC_ADDR_LEN] = { 0x02, 0, 0, 0, 0, 0xb1 };

/*
 * After the association response no frame for a simulated controller in a
 * higher slot goes on air. Nobody acknowledges them there, and with the
 * handshakes of four such controllers on air the receiver stopped answering
 * MCU commands for good (seen on hardware; three were fine).
 */
#define RUXC_SIM_ON_AIR	2

static const u8 test_assoc[] = { 0x31, 0x04, 0x0a, 0x00 };
static const u8 test_encrypt[] = { 0x70, 0x10 };
/* Accessory 1: the C key, then unplugged. */
static const u8 test_forged[][12] = {
	{ RUXC_GIP_HID_REPORT, 0x21, 1, 8, 0, 0, 6 },
	{ RUXC_GIP_STATUS, 0x21, 2, 8 },
};

static void ruxc_test_frame(struct ruxc_dev *xd, u16 fc, u8 wcid,
			    const u8 *addr, const u8 *body, size_t len);

static void ruxc_test_event(struct ruxc_dev *xd, u8 type, const u8 *data,
			    size_t len);

/*
 * test_gip: a simulated controller hears a host frame. Its rumble frames
 * and Guide lights are logged; when it decides to leave (see enum
 * ruxc_sim_leave) or is told to switch off, its loss comes as a receiver
 * event.
 */
static void ruxc_test_gip_heard(struct ruxc_dev *xd, struct ruxc_client *c,
				const u8 *gip, size_t len)
{
	struct ruxc_gip_sim *sim = c->sim;
	unsigned int before = sim->rumbles, lights = sim->lights;
	u8 wcid = c->wcid;
	int error = sim->error;

	ruxc_gip_sim_host(sim, gip, len);
	if (sim->error && !error)
		dev_warn(ruxc_dev_of(xd), "test: client %d: the simulated controller got something unexpected (%d)\n",
			 c->wcid, sim->error);
	if (sim->rumbles != before)
		dev_info(ruxc_dev_of(xd), "test: client %d: the simulated controller got rumble %u/%u triggers %u/%u%s\n",
			 c->wcid, sim->rumble.left, sim->rumble.right,
			 sim->rumble.left_trigger, sim->rumble.right_trigger,
			 sim->script_now ? ", plays its input script" : "");
	sim->script_now = false;
	if (lights && sim->lights != lights)	/* not the handshake's */
		dev_info(ruxc_dev_of(xd), "test: client %d: the simulated controller got Guide light mode %u brightness %u\n",
			 c->wcid, sim->light.mode, sim->light.brightness);
	if (sim->leaving && !sim->left) {
		sim->left = true;
		dev_info(ruxc_dev_of(xd), "test: client %d: the simulated controller %sleaves%s\n",
			 wcid, sim->off ? "switches off and " : "",
			 sim->rumble.left || sim->rumble.right ||
			 sim->rumble.left_trigger || sim->rumble.right_trigger ?
			 " with its motors running" : "");
		ruxc_test_event(xd, 0x0e, &wcid, 1);	/* client lost */
	}
}

/* A frame for the client's radio, as MCU command 0. */
static int ruxc_send_client(struct ruxc_client *c, const void *frame,
			    size_t len)
{
	return c->off_air ? 0 : ruxc_send_cmd0(c->xd, frame, len);
}

/* Send GIP bytes to the client as a QoS data frame (MCU command 0). */
static int ruxc_link_send(void *ctx, const u8 *gip, size_t len)
{
	struct ruxc_client *c = ctx;
	struct ruxc_dev *xd = c->xd;
	u8 buf[RUXC_GIP_FRAME_HDR + RUXC_GIP_SEND_CHUNK + 16];
	int n, err;

	n = ruxc_gip_frame(xd->radio.addr, c->wcid, c->addr, c->protected_tx,
			   gip, len, buf, sizeof(buf));
	if (n < 0)
		return n;
	err = ruxc_send_client(c, buf, n);
	/* test_gip: the simulated controller hears what went out. */
	if (!err && c->sim)
		ruxc_test_gip_heard(xd, c, gip, len);
	return err;
}

/* test_gip: compare keys, then the controller's encryption request. */
static void ruxc_test_gip_keyed(struct ruxc_dev *xd, struct ruxc_client *c,
				const u8 *key)
{
	struct ruxc_gip_sim *sim = c->sim;

	dev_info(ruxc_dev_of(xd), "test: client %d: the simulated controller derived %s link key%s\n",
		 c->wcid, crypto_memneq(key, sim->key, RUXC_AUTH_KEY_LEN) ?
		 "a different" : "the same",
		 sim->error ? " (it reported an error)" : "");
	ruxc_test_frame(xd, 0x0070, c->wcid, c->addr, test_encrypt,
			sizeof(test_encrypt));
}

/* Key, IV and attribute of the client's WCID entry (xone, Windows). */
static int ruxc_link_key(void *ctx, const u8 *key)
{
	struct ruxc_client *c = ctx;
	struct ruxc_dev *xd = c->xd;
	__le32 attr = cpu_to_le32(RUXC_WCID_ATTR_AES);
	int err;

	err = ruxc_burst_secret(xd, WCID_KEY(c->wcid), key,
				RUXC_AUTH_KEY_LEN);
	if (!err)
		err = ruxc_burst(xd, WCID_IV(c->wcid), ruxc_wcid_iv,
				 sizeof(ruxc_wcid_iv));
	if (!err)
		err = ruxc_burst(xd, WCID_ATTR(c->wcid), &attr, sizeof(attr));
	if (err)
		return err;
	c->keyed = true;
	if (c->sim)
		ruxc_test_gip_keyed(xd, c, key);
	return 0;
}

/* test_gip: frames from a simulated controller enter the receive path. */
static void ruxc_test_gip_emit(void *ctx, const u8 *gip, size_t len)
{
	struct ruxc_client *c = ctx;
	int i;

	if (!c->used)
		return;
	/* Before a Chatpad's key, somebody else's in the clear. */
	for (i = 0; c->protected_tx && gip[0] == RUXC_GIP_HID_REPORT &&
	     i < ARRAY_SIZE(test_forged); i++)
		ruxc_test_frame(c->xd, 0x0088, c->wcid, c->addr,
				test_forged[i], sizeof(test_forged[i]));
	ruxc_test_frame(c->xd, c->protected_tx ? 0x4088 : 0x0088, c->wcid,
			c->addr, gip, len);
}

static void ruxc_test_gip_start(struct ruxc_dev *xd, struct ruxc_client *c,
				int pad, enum ruxc_sim_leave leave)
{
	static const char *const when[] = {
		[RUXC_SIM_LEAVE_AT_STOP] = "at the rumble stop after its script",
		[RUXC_SIM_LEAVE_RUNNING] = "with its motors running after its script",
		[RUXC_SIM_LEAVE_NEVER] = "never",
	};
	enum ruxc_sim_plugged plugged;
	int err, model;

	c->sim = kzalloc_obj(*c->sim, GFP_KERNEL);
	if (!c->sim)
		return;
	err = ruxc_gip_sim_init(c->sim, ruxc_test_gip_emit, c, leave);
	if (err) {
		dev_err(ruxc_dev_of(xd), "test: simulated controller: %d\n", err);
		kfree(c->sim);
		c->sim = NULL;
		return;
	}
	model = ruxc_gip_sim_model(xd->s.test_pads, pad, &plugged);
	if (model < 0) {
		dev_warn(ruxc_dev_of(xd), "test_pads: entry %d is unknown, a Series S instead\n",
			 pad + 1);
		model = RUXC_SIM_SERIES_S;
		plugged = RUXC_SIM_NOTHING;
	}
	c->sim->model = model;
	c->sim->plugged = plugged;
	c->sim->deaf = pad == 1;
	c->sim->no_serial = pad == 1;
	c->off_air = c->wcid > RUXC_SIM_ON_AIR;
	dev_info(ruxc_dev_of(xd), "test: client %d is simulated pad %c, leaves %s\n",
		 c->wcid, 'A' + pad, when[leave]);
	ruxc_gip_sim_start(c->sim);
}

/* test_gip: which simulated pad @addr is, or -1. */
static int ruxc_test_pad(struct ruxc_session *s, const u8 *addr)
{
	int pad = addr[RUXC_ADDR_LEN - 1] - test_pad_sim[RUXC_ADDR_LEN - 1];

	if (memcmp(addr, test_pad_sim, RUXC_ADDR_LEN - 1) || pad < 0 ||
	    pad >= s->test_gip)
		return -1;
	return pad;
}

/*
 * The controller is ready: its devices. The input device of one that is no
 * gamepad comes with its controls.
 */
static void ruxc_link_ready(void *ctx)
{
	struct ruxc_client *c = ctx;

	if (c->gip->gamepad)
		ruxc_pad_add(c->xd, c, NULL);
	ruxc_battery_add(c->xd, c);
	ruxc_light_add(c->xd, c);
}

static void ruxc_link_controls(void *ctx, const struct ruxc_controls *k)
{
	struct ruxc_client *c = ctx;

	ruxc_pad_add(c->xd, c, k);
}

static void ruxc_link_input(void *ctx, u8 cmd, const u8 *data, size_t len)
{
	ruxc_pad_input(ctx, cmd, data, len);
}

static void ruxc_link_status(void *ctx, const u8 *data, size_t len)
{
	ruxc_battery_status(ctx, data, len);
}

static void ruxc_link_serial(void *ctx, const u8 *serial, size_t len)
{
	struct ruxc_client *c = ctx;

	ruxc_controller_set_serial(c->controller, serial, len);
}

/*
 * Count an accessory plugged in or out. Only the first few are logged: a
 * loose plug must not fill the log.
 */
static bool ruxc_log_plug(struct ruxc_client *c)
{
	if (c->plugs > RUXC_PLUGS_LOGGED)
		return false;
	if (c->plugs++ < RUXC_PLUGS_LOGGED)
		return true;
	dev_info_ratelimited(ruxc_dev_of(c->xd), "client %d: more accessory changes, not logged any more\n",
			     c->wcid);
	return false;
}

static bool ruxc_link_accessory(void *ctx, u8 id,
				const struct ruxc_gip_id *dev,
				const u8 *identify, size_t len)
{
	struct ruxc_client *c = ctx;
	enum ruxc_gp_class class = ruxc_gp_class(identify, len);
	bool chatpad = class == RUXC_GP_CLASS_CHATPAD;
	bool headset = class == RUXC_GP_CLASS_HEADSET;
	bool used = chatpad && ruxc_chatpad_add(c, id, dev, identify, len);
	const char *note = ", not used yet";

	if (used && !ruxc_controller_chatpad(c->controller))
		note = ", does not type until it is switched on for this controller";
	else if (used || (headset && c->gip->headset.state == RUXC_HS_NONE))
		note = "";
	else if (chatpad)
		note = ", not used: no keyboard described, or a second one";
	else if (headset)
		note = ", not used: a second one";

	if (ruxc_log_plug(c))
		dev_info_ratelimited(ruxc_dev_of(c->xd), "client %d: accessory %u attached: %s %04x:%04x version %04x%s\n",
				     c->wcid, id, ruxc_gp_class_name(class), dev->vendor,
				     dev->product, dev->version, note);
	return used;
}

static enum ruxc_gip_start ruxc_link_accessory_start(void *ctx, u8 id)
{
	return ruxc_chatpad_start(ctx, id);
}

static void ruxc_link_accessory_stopped(void *ctx, u8 id)
{
	if (ruxc_chatpad_is(ctx, id))
		ruxc_chatpad_stop(ctx);
}

static void ruxc_link_accessory_input(void *ctx, u8 id, u8 cmd, const u8 *data,
				      size_t len)
{
	struct ruxc_client *c = ctx;

	ruxc_chatpad_input(c, id, cmd, data, len);
	c->typed |= ruxc_chatpad_is(c, id);
}

static void ruxc_link_accessory_gone(void *ctx, u8 id)
{
	struct ruxc_client *c = ctx;

	if (ruxc_chatpad_is(c, id))
		ruxc_chatpad_remove(c);
	if (ruxc_log_plug(c))
		dev_info_ratelimited(ruxc_dev_of(c->xd), "client %d: accessory %u detached\n",
				     c->wcid, id);
}

/* What the receiver carries of other controllers' headsets leaves room. */
static bool ruxc_link_headset_room(void *ctx, unsigned int channels)
{
	struct ruxc_client *c = ctx, *other;
	struct ruxc_session *s = &c->xd->s;
	int n = 0, stereo = 0;

	for (other = s->clients; other < s->clients + RUXC_MAX_CLIENTS;
	     other++) {
		if (other == c || !other->gip ||
		    !ruxc_hs_busy(&other->gip->headset))
			continue;
		n++;
		if (ruxc_hs_channels(other->gip->headset.formats.out) == 2)
			stereo++;
	}
	return n < RUXC_HS_MAX &&
	       (channels == 1 || stereo < RUXC_HS_MAX_STEREO);
}

static void ruxc_link_headset_on(void *ctx, const struct ruxc_headset *h)
{
	struct ruxc_client *c = ctx;

	c->sound_tries = 0;
	ruxc_sound_add(c, h);
}

static void ruxc_link_headset_off(void *ctx)
{
	ruxc_sound_remove(ctx);
}

static void ruxc_link_headset_volume(void *ctx,
				     const struct ruxc_hs_volume *v)
{
	ruxc_sound_volume(ctx, v);
}

static void ruxc_link_headset_samples(void *ctx, const u8 *data, size_t len)
{
	ruxc_sound_microphone(ctx, data, len);
}

/**
 * ruxc_sound_kick() - look at the headsets: one has something to do
 * @xd: device; nothing happens while its session is not running
 */
void ruxc_sound_kick(struct ruxc_dev *xd)
{
	unsigned long flags;

	spin_lock_irqsave(&xd->s.ev_lock, flags);
	if (xd->s.ev_on)
		mod_delayed_work(system_long_wq, &xd->s.headsets, 0);
	spin_unlock_irqrestore(&xd->s.ev_lock, flags);
}

static void ruxc_headsets_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, headsets);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	struct ruxc_hs_want want;
	u64 ms, wait = 0;
	bool busy;
	int i;

	mutex_lock(&s->lock);
	for (i = 0; i < RUXC_MAX_CLIENTS && !ruxc_gone(xd); i++) {
		struct ruxc_client *c = &s->clients[i];

		/* Not around a channel switch; a send takes time. */
		ms = ruxc_channel_hold(xd);
		if (ms) {
			wait = ms;
			break;
		}
		if (!c->used || c->remove_pending || c->off || !c->gip)
			continue;
		ruxc_sound_take_want(c, &want);
		ruxc_gip_headset_want(c->gip, &want);
		busy = ruxc_hs_busy(&c->gip->headset);
		ms = ruxc_gip_headset_step(c->gip, ruxc_now_ms(xd));
		/* It gave up: another one may have waited for its place. */
		if (busy && !ruxc_hs_busy(&c->gip->headset))
			ms = 1;
		if (ms)
			wait = wait ? min(wait, ms) : ms;
		if (c->gip->headset.state != RUXC_HS_RUNNING)
			continue;
		ms = ruxc_sound_again(c, &c->gip->headset, ruxc_now_ms(xd));
		if (ms)
			wait = wait ? min(wait, ms) : ms;
	}
	mutex_unlock(&s->lock);
	/* Does nothing if a kick queued it meanwhile. */
	if (wait)
		queue_delayed_work(system_long_wq, &s->headsets,
				   msecs_to_jiffies(wait) + 1);
}

/**
 * ruxc_chatpads_kick() - a "chatpad" file was written
 * @xd: device; nothing happens while its session is not running
 */
void ruxc_chatpads_kick(struct ruxc_dev *xd)
{
	unsigned long flags;

	spin_lock_irqsave(&xd->s.ev_lock, flags);
	if (xd->s.ev_on)
		mod_delayed_work(system_long_wq, &xd->s.chatpads, 0);
	spin_unlock_irqrestore(&xd->s.ev_lock, flags);
}

/*
 * Follow the "chatpad" files: remove the keyboard of a Chatpad that may not
 * type any more, at once, and start one that may.
 */
static void ruxc_chatpads_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, chatpads);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	u64 wait = 0;
	int i;

	mutex_lock(&s->lock);
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		struct ruxc_client *c = &s->clients[i];
		bool types = ruxc_controller_chatpad(c->controller);

		if (!c->used || c->remove_pending || !c->gip)
			continue;
		/*
		 * Whatever c->types says: a packet can have started one since
		 * the last run. Does nothing if none runs.
		 */
		if (!types)
			ruxc_gip_accessories_stop(c->gip);
		if (types == c->types)
			continue;
		if (types) {
			/* Not around a channel switch; a start is sent. */
			wait = ruxc_channel_hold(xd);
			if (wait)
				continue;
		}
		c->types = types;
		dev_info(ruxc_dev_of(xd), "client %d: a Chatpad on it may %s\n",
			 c->wcid, types ? "type now" : "not type any more");
		if (types)
			ruxc_gip_accessories_allowed(c->gip);
	}
	mutex_unlock(&s->lock);
	/* Does nothing if a kick queued it meanwhile. */
	if (wait)
		queue_delayed_work(system_long_wq, &s->chatpads,
				   msecs_to_jiffies(wait) + 1);
}

/* Bring the client's status files up to date. */
static void ruxc_client_show(struct ruxc_client *c)
{
	struct ruxc_controller_status status;

	ruxc_controller_status(&status, c->gip, c->reading.kind);
	ruxc_controller_update(c->controller, &status);
}

/* The receiver as a transport of GIP; both sides get the client. */
static const struct ruxc_gip_transport_ops ruxc_transport_ops = {
	.send = ruxc_link_send,
	.install_key = ruxc_link_key,
	.headset_room = ruxc_link_headset_room,
};

static const struct ruxc_gip_events ruxc_events = {
	.ready = ruxc_link_ready,
	.controls = ruxc_link_controls,
	.input = ruxc_link_input,
	.status = ruxc_link_status,
	.serial = ruxc_link_serial,
	.accessory = ruxc_link_accessory,
	.accessory_gone = ruxc_link_accessory_gone,
	.accessory_start = ruxc_link_accessory_start,
	.accessory_stopped = ruxc_link_accessory_stopped,
	.accessory_input = ruxc_link_accessory_input,
	.headset_on = ruxc_link_headset_on,
	.headset_off = ruxc_link_headset_off,
	.headset_volume = ruxc_link_headset_volume,
	.headset_samples = ruxc_link_headset_samples,
};

/* Status files and GIP host state for a new client. */
static void ruxc_gip_attach(struct ruxc_dev *xd, int wcid)
{
	struct ruxc_session *s = &xd->s;
	struct ruxc_client *c = &s->clients[wcid - 1];
	enum ruxc_sim_leave leave;
	int pad;
	const struct ruxc_gip_link link = {
		.transport = &ruxc_transport_ops,
		.port = c,
		.events = &ruxc_events,
		.ctx = c,
		.dev = ruxc_dev_of(xd),
		.id = wcid,
		.auth_must_fail = ruxc_test_auth_fail(),
	};

	c->xd = xd;
	c->wcid = wcid;
	c->reading = ruxc_gp_battery_unknown;
	ruxc_controller_add(xd, c, ruxc_paired_now(&s->pair_answers, c->addr,
						   ruxc_now_ms(xd)));
	if (s->crypto_ok) {
		c->gip = kmalloc_obj(*c->gip, GFP_KERNEL);
		if (!c->gip)
			dev_err(ruxc_dev_of(xd), "client %d: no memory for its GIP state\n",
				wcid);
	}
	if (!c->gip) {
		ruxc_client_show(c);
		return;
	}
	ruxc_gip_client_init(c->gip, &link);

	/*
	 * test_gip=1: pad A leaves at the rumble stop after its script.
	 * test_gip>1: pad A leaves with its motors running and joins once
	 * more, then stays; the others stay, pad B also when told to switch
	 * off.
	 */
	pad = ruxc_test_pad(s, c->addr);
	if (pad < 0)
		return;
	if (pad > 0 || s->sim_rejoined)
		leave = RUXC_SIM_LEAVE_NEVER;
	else if (s->test_gip > 1)
		leave = RUXC_SIM_LEAVE_RUNNING;
	else
		leave = RUXC_SIM_LEAVE_AT_STOP;
	ruxc_test_gip_start(xd, c, pad, leave);
}

/*
 * The client leaves: its counts, then its devices, secrets and state are
 * dropped. Once per client: a leave drops them before the removal at
 * the receiver, which may need retries.
 */
static void ruxc_gip_detach(struct ruxc_dev *xd, struct ruxc_client *c)
{
	if (c->detached)
		return;
	c->detached = true;
	if (c->used)
		ruxc_channel_gone(xd, c->wcid);
	if (c->used)
		dev_info_ratelimited(ruxc_dev_of(xd), "client %d: %u data frames received, %u of them protected\n",
				     c->wcid, c->frames, c->frames_protected);
	ruxc_sound_remove(c);
	/* Another headset may have waited for its place. */
	if (c->gip && ruxc_hs_busy(&c->gip->headset))
		ruxc_sound_kick(xd);
	ruxc_light_remove(xd, c);
	ruxc_battery_remove(xd, c);
	ruxc_pad_remove(xd, c);
	ruxc_chatpad_remove(c);
	ruxc_controller_remove(c);	/* after its children */
	if (c->gip) {
		if (c->gip->announces_ignored || c->gip->early_input)
			dev_info_ratelimited(ruxc_dev_of(xd), "client %d: %u announces after the key ignored, %u input messages before it dropped\n",
					     c->wcid, c->gip->announces_ignored,
					     c->gip->early_input);
		ruxc_gip_client_wipe(c->gip);
		kfree_sensitive(c->gip);
		c->gip = NULL;
	}
	if (c->sim) {
		/* test_gip>1: pad A joins again once its slot is free. */
		if (c->sim->leave == RUXC_SIM_LEAVE_RUNNING && c->sim->left) {
			xd->s.sim_rejoin_due = true;
			xd->s.sim_rejoin_wcid = c->wcid;
		}
		ruxc_gip_sim_free(c->sim);
		kfree_sensitive(c->sim);
		c->sim = NULL;
	}
	c->keyed = false;
	c->protected_tx = false;
}

/* ---- channel moves (ruxc_channel.c) ---- */

u64 ruxc_now_ms(struct ruxc_dev *xd)
{
	return ktime_to_ms(ktime_get());
}

/*
 * test_gip: what a simulated controller answers to a client command. The
 * one in slot 1 finds no network on any channel, the others three on each,
 * so that the advertised alternates change; all accept a switch.
 */
static void ruxc_test_gip_told(struct ruxc_dev *xd, struct ruxc_client *c,
			       u8 cmd, const u8 *data)
{
	u8 body[4 + 2 + 3 * 9 + 1] = { 0x70 };
	size_t len;

	switch (cmd) {
	case RUXC_CLIENT_SURVEY:
		body[1] = 0x08;
		body[3] = data[0];
		if (c->wcid == 1) {
			body[4] = 3;
			len = 7;
		} else {
			body[4] = 1;
			body[5] = 3;
			len = sizeof(body);
		}
		break;
	case RUXC_CLIENT_SWITCH:
		body[1] = 0x04;
		body[3] = data[8];
		memcpy(body + 4, data + 9, 8);
		len = 12;
		break;
	default:
		return;
	}
	ruxc_test_frame(xd, 0x0070, c->wcid, c->addr, body, len);
}

/* Send a client command to the controller in slot @wcid. */
int ruxc_tell_client(struct ruxc_dev *xd, u8 wcid, u8 cmd, const u8 *data,
		     size_t len)
{
	struct ruxc_client *c = &xd->s.clients[wcid - 1];
	u8 buf[96];
	int n, err;

	n = ruxc_client_command(xd->radio.addr, wcid, c->addr, cmd, data, len,
				buf, sizeof(buf));
	if (n < 0)
		return n;
	err = ruxc_send_client(c, buf, n);
	if (!err && c->sim)
		ruxc_test_gip_told(xd, c, cmd, data);
	return err;
}

/*
 * The receiver is on another channel: frames that arrive from now on came in
 * there. test_gip: the simulated controllers are heard on it.
 */
void ruxc_moved(struct ruxc_dev *xd)
{
	int i;

	msleep(SWITCH_DRAIN_MS);
	atomic_inc(&xd->s.epoch);
	ruxc_receiver_set_channel(xd->rx, xd->radio.ch[xd->radio.cur].index);
	for (i = 0; i < RUXC_MAX_CLIENTS; i++)
		if (xd->s.clients[i].used && xd->s.clients[i].sim)
			ruxc_gip_sim_traffic(xd->s.clients[i].sim, 1);
}

/* An authenticated controller on an encrypted link that is to stay. */
static bool ruxc_linked(const struct ruxc_client *c)
{
	return c->used && !c->remove_pending && !c->detached && !c->off &&
	       c->protected_tx && c->gip && ruxc_gip_authenticated(c->gip);
}

static void ruxc_channel_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session,
					      channel_work);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	struct ruxc_channel_context context = { };
	u64 wait = 0;
	int i;

	if (ruxc_gone(xd))
		return;
	mutex_lock(&s->lock);
	if (!s->closing && !s->powered_off) {
		for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
			if (s->clients[i].used)
				context.clients |= BIT(i);
			if (ruxc_linked(&s->clients[i]))
				context.linked |= BIT(i);
		}
		context.allowed = !s->power_off;
		wait = ruxc_channel_step(xd, &context);
	}
	mutex_unlock(&s->lock);
	/* Does nothing if a kick queued it meanwhile. */
	if (wait)
		queue_delayed_work(system_long_wq, &s->channel_work,
				   msecs_to_jiffies(wait) + 1);
}

/**
 * ruxc_channel_kick() - look at the channel again: something changed
 * @xd: device; nothing happens while its session is not running
 */
void ruxc_channel_kick(struct ruxc_dev *xd)
{
	unsigned long flags;

	spin_lock_irqsave(&xd->s.ev_lock, flags);
	if (xd->s.ev_on)
		mod_delayed_work(system_long_wq, &xd->s.channel_work, 0);
	spin_unlock_irqrestore(&xd->s.ev_lock, flags);
}

/*
 * Have the controller encrypt its link: frames to it are sent protected from
 * then on. The tick repeats a command that failed, as the controller may not
 * ask again.
 */
static void ruxc_encrypt_now(struct ruxc_dev *xd, struct ruxc_client *c)
{
	static const u8 data[2];
	u8 buf[64];
	bool first;
	int n, err;

	n = ruxc_client_command(xd->radio.addr, c->wcid, c->addr,
				RUXC_CLIENT_ENCRYPT, data, sizeof(data), buf,
				sizeof(buf));
	err = n < 0 ? n : ruxc_send_client(c, buf, n);
	c->encrypt_again = err && ++c->encrypt_tries < RUXC_ENCRYPT_TRIES;
	if (err) {
		dev_err_ratelimited(ruxc_dev_of(xd), "client %d: encryption request: enable failed (%d)%s\n",
				    c->wcid, err,
				    c->encrypt_again ? ", trying again" : "");
		if (c->encrypt_again)
			queue_delayed_work(system_long_wq, &xd->s.tick, TICK);
		return;
	}
	first = !c->protected_tx;
	if (first)
		dev_info_ratelimited(ruxc_dev_of(xd), "client %d: encryption request: encryption enabled\n",
				     c->wcid);
	c->protected_tx = true;
	if (c->gip)
		ruxc_gip_protected(c->gip);
	if (first && c->sim)
		ruxc_gip_sim_traffic(c->sim, 3);
	ruxc_light_kick(xd);
	ruxc_sound_kick(xd);
}

/*
 * The client asks for encryption (after its link key): answer with the
 * enable-encryption client command.
 */
static void ruxc_encrypt(struct ruxc_dev *xd, int wcid)
{
	struct ruxc_client *c = &xd->s.clients[wcid - 1];

	xd->s.encrypt_requests++;
	if (!c->used || c->remove_pending) {
		xd->s.unknown_client++;
		return;
	}
	if (c->off)
		return;
	if (!c->keyed) {
		dev_info_ratelimited(ruxc_dev_of(xd), "client %d asks for encryption before its link key: not answered\n",
				     wcid);
		return;
	}
	c->encrypt_tries = 0;
	ruxc_encrypt_now(xd, c);
}

/* A data frame: counted per client, its GIP bytes to the GIP layer. */
static void ruxc_data(struct ruxc_dev *xd, const struct ruxc_rx_event *ev,
		      const u8 *body)
{
	struct ruxc_client *c = &xd->s.clients[ev->wcid - 1];
	struct ruxc_gip_hdr h;
	const u8 *p;

	/* Free slots: counted only (no message per frame). */
	if (!c->used || c->remove_pending) {
		xd->s.data_unknown++;
		return;
	}
	c->frames++;
	if (!c->heard && ev->data_len)
		c->heard = ruxc_gip_parse(body, ev->data_len, &h, &p) > 0;
	if (ev->protected) {
		c->frames_protected++;
		if (ev->epoch == (u8)atomic_read(&xd->s.epoch))
			ruxc_channel_heard(xd, ev->wcid);
	}
	/* Told to switch off: the handshake would tell it to stay on. */
	if (c->gip && ev->data_len && !c->off) {
		bool given_up = c->gip->auth_given_up;

		ruxc_gip_receive(c->gip, body, ev->data_len, ev->protected);
		ruxc_client_show(c);
		/* It announced itself again: watch its authentication again. */
		if (given_up && !c->gip->auth_given_up)
			ruxc_idle_kick(xd);
		if (c->gip->headset_due)
			ruxc_sound_kick(xd);
		/* Does nothing if it is queued already. */
		if (ruxc_gip_receiving(c->gip))
			queue_delayed_work(system_long_wq, &xd->s.chunks,
					   msecs_to_jiffies(RUXC_GIP_CHUNK_MS) + 1);
	}
}

/* Acknowledge again what a controller stopped sending in the middle of. */
static void ruxc_chunks_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, chunks);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	u64 ms, wait = 0;
	int i;

	mutex_lock(&s->lock);
	/* The next chunk may be waiting already. */
	if (READ_ONCE(s->ev_count)) {
		mutex_unlock(&s->lock);
		queue_delayed_work(system_long_wq, &s->chunks, 1);
		return;
	}
	for (i = 0; i < RUXC_MAX_CLIENTS && !ruxc_gone(xd); i++) {
		struct ruxc_client *c = &s->clients[i];

		/* Not around a channel switch; a send takes time. */
		ms = ruxc_channel_hold(xd);
		if (ms) {
			wait = ms;
			break;
		}
		if (!c->used || c->remove_pending || c->off || !c->gip)
			continue;
		ms = ruxc_gip_chunk_step(c->gip);
		if (ms)
			wait = wait ? min(wait, ms) : ms;
	}
	mutex_unlock(&s->lock);
	if (wait)
		queue_delayed_work(system_long_wq, &s->chunks,
				   msecs_to_jiffies(wait) + 1);
}

/* test_gip>1: pad A left to join again; once its slot is free it does. */
static void ruxc_sim_rejoin(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;

	if (!s->sim_rejoin_due || s->clients[s->sim_rejoin_wcid - 1].used ||
	    s->closing || s->power_off)
		return;
	s->sim_rejoin_due = false;
	s->sim_rejoined = true;
	s->sim_join |= BIT(0);
	schedule_delayed_work(&s->gip_test, HZ);
}

/*
 * REMOVE_CLIENT and clear the slot's WCID entries. On failure the slot
 * stays taken and the tick retries.
 */
static int ruxc_remove(struct ruxc_dev *xd, int wcid)
{
	static const u8 zero[16];
	struct ruxc_client *c = &xd->s.clients[wcid - 1];
	u8 slot[4] = { wcid - 1 };
	int err;

	err = ruxc_ms_cmd(xd, MS_REMOVE_CLIENT, slot, sizeof(slot));
	if (!err)
		err = ruxc_burst(xd, WCID_ADDR(wcid), zero, RUXC_ADDR_LEN);
	if (!err)
		err = ruxc_burst(xd, WCID_IV(wcid), zero, 8);
	if (!err)
		err = ruxc_burst(xd, WCID_ATTR(wcid), zero, 4);
	if (!err)
		err = ruxc_burst(xd, WCID_KEY(wcid), zero, 16);
	if (err) {
		xd->s.removal_failures++;
		if (!c->remove_pending)
			dev_err_ratelimited(ruxc_dev_of(xd), "client %d: removal failed (%d), retrying\n",
					    wcid, err);
		c->remove_pending = true;
		queue_delayed_work(system_long_wq, &xd->s.tick, TICK);
		return err;
	}

	ruxc_gip_detach(xd, c);
	memset(c, 0, sizeof(*c));
	ruxc_slot_freed(&xd->s.slots, wcid - 1, ruxc_now_ms(xd));
	xd->s.removals++;
	ruxc_sim_rejoin(xd);
	return 0;
}

/*
 * Client @wcid is about to be removed although the receiver did not report its
 * loss, and may still do so: let the slot rest afterwards.
 */
static void ruxc_give_up(struct ruxc_dev *xd, int wcid)
{
	xd->s.slots.given_up |= BIT(wcid - 1);
}

/* The slot for a new client, from 0, or -1. */
static int ruxc_pick_slot(struct ruxc_dev *xd)
{
	u16 used = 0;
	int i;

	for (i = 0; i < RUXC_MAX_CLIENTS; i++)
		if (xd->s.clients[i].used)
			used |= BIT(i);
	return ruxc_slot_free(&xd->s.slots, used, ruxc_now_ms(xd));
}

/* Slot, ADD_CLIENT and the association response. */
static int ruxc_add(struct ruxc_dev *xd, int wcid, const u8 *addr)
{
	u8 add[8] = { wcid - 1, 0, 0, 0, 0x40, 0x1f, 0, 0 };
	u8 resp[RUXC_WLAN_PACKET_MAX];
	int len, err;

	memcpy(xd->s.clients[wcid - 1].addr, addr, RUXC_ADDR_LEN);
	xd->s.clients[wcid - 1].used = true;
	xd->s.clients[wcid - 1].xd = xd;
	xd->s.clients[wcid - 1].wcid = wcid;
	xd->s.clients[wcid - 1].since_ms = ruxc_now_ms(xd);
	xd->s.slots.given_up &= ~BIT(wcid - 1);

	len = ruxc_assoc_response(xd->radio.addr, addr, resp, sizeof(resp));
	err = ruxc_burst(xd, WCID_ADDR(wcid), addr, RUXC_ADDR_LEN);
	if (!err)
		err = ruxc_ms_cmd(xd, MS_ADD_CLIENT, add, sizeof(add));
	if (!err)
		err = ruxc_send_wlan(xd, resp, len);
	if (err) {
		/* ADD_CLIENT may have gone through: remove it at the receiver. */
		ruxc_give_up(xd, wcid);
		ruxc_remove(xd, wcid);
	}
	return err;
}

static void ruxc_associate(struct ruxc_dev *xd, const u8 *addr)
{
	struct ruxc_session *s = &xd->s;
	struct device *dev = ruxc_dev_of(xd);
	int wcid, err, i;

	/*
	 * A request from a known controller means it did not get our
	 * response, or it restarted: start over as Windows' driver does.
	 */
	wcid = ruxc_find(xd, addr);
	if (wcid) {
		s->repeats++;
		/* The receiver may still report the loss of the old link. */
		ruxc_give_up(xd, wcid);
		/* Its devices go now, even if the removal has to be retried. */
		ruxc_gip_detach(xd, &s->clients[wcid - 1]);
		if (s->clients[wcid - 1].remove_pending ||
		    ruxc_remove(xd, wcid)) {
			dev_info_ratelimited(dev, "repeated association request from ..:%02x: client %d not removed yet, ignored\n",
					     addr[5], wcid);
			return;
		}
	}

	i = ruxc_pick_slot(xd);
	if (i < 0) {
		dev_info_ratelimited(dev, "association request from ..:%02x: no free client slot\n",
				     addr[5]);
		return;
	}
	err = ruxc_add(xd, i + 1, addr);
	if (err) {
		dev_err_ratelimited(dev, "association request from ..:%02x: client %d failed: %d\n",
				    addr[5], i + 1, err);
		/* A repeat may have removed the only client. */
		if (!s->pairing)
			ruxc_update_led(xd);
		return;
	}
	if (!s->pairing)
		ruxc_update_led(xd);
	s->associations++;
	/* Without its crypto the receiver has another warning, which stays. */
	if (s->crypto_ok)
		ruxc_receiver_heard(xd->rx);
	dev_info_ratelimited(dev, "%sassociation request from ..:%02x: client %d added, response sent\n",
			     wcid ? "repeated " : "", addr[5], i + 1);
	ruxc_gip_attach(xd, i + 1);
	ruxc_idle_kick(xd);
}

/* The system waits for the controllers to switch off: one left. */
static void ruxc_off_kick(struct ruxc_dev *xd)
{
	if (xd->s.power_off && !xd->s.powered_off)
		mod_delayed_work(system_long_wq, &xd->s.off, 0);
}

static void ruxc_client_left(struct ruxc_dev *xd, int wcid, const char *how)
{
	struct ruxc_client *c = &xd->s.clients[wcid - 1];
	int err;

	if (!c->used || c->remove_pending) {
		xd->s.unknown_client++;
		dev_info_ratelimited(ruxc_dev_of(xd), "client %d %s: %s\n", wcid, how,
				     c->used ? "removal already pending" : "not a client");
		return;
	}

	/*
	 * Motors running: stop them while the client is still in the
	 * receiver's tables (a pad that only lost the link keeps the last
	 * level otherwise). Its input device goes now, even if the removal
	 * at the receiver has to be retried.
	 */
	err = ruxc_pad_rumble_stop(c, true);
	if (err <= 0)
		dev_info_ratelimited(ruxc_dev_of(xd), "client %d: rumble stop %s as it left\n",
				     wcid, err ? "not sent" : "sent");
	ruxc_gip_detach(xd, c);
	ruxc_off_kick(xd);
	if (ruxc_remove(xd, wcid))
		return;
	if (!xd->s.pairing)
		ruxc_update_led(xd);
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d left (%s): removed\n", wcid, how);
}

static void ruxc_pair_request(struct ruxc_dev *xd, const u8 *addr)
{
	u8 resp[RUXC_WLAN_PACKET_MAX];
	bool was = xd->s.pairing;
	int len, err;

	len = ruxc_pair_response(xd->radio.addr, addr, resp, sizeof(resp));
	err = ruxc_send_wlan(xd, resp, len);
	if (err) {
		dev_err_ratelimited(ruxc_dev_of(xd), "pair request from ..:%02x: response failed: %d\n",
				    addr[5], err);
		return;
	}
	xd->s.pair_responses++;
	if (was)
		ruxc_pair_answered(&xd->s.pair_answers, addr,
				   ruxc_now_ms(xd));
	err = ruxc_pairing_off(xd);
	dev_info_ratelimited(ruxc_dev_of(xd), "pair request from ..:%02x: pair response sent%s%s\n",
			     addr[5], was ? ", pairing off" : " (pairing was off)",
			     err ? " (receiver update failed, retrying)" : "");
}

static void ruxc_handle(struct ruxc_dev *xd, const struct ruxc_rx_event *ev)
{
	if (xd->s.power_off &&
	    (ev->kind == RUXC_RX_BUTTON || ev->kind == RUXC_RX_PAIR ||
	     ev->kind == RUXC_RX_ASSOC)) {
		dev_info_ratelimited(ruxc_dev_of(xd), "%s ignored: the system is going down or to sleep\n",
				     ev->kind == RUXC_RX_BUTTON ? "pair button" :
				     ev->kind == RUXC_RX_PAIR ? "pair request" :
				     "association request");
		return;
	}

	/* Late, for whoever has the slot by now. */
	if (ev->wcid && xd->s.clients[ev->wcid - 1].used &&
	    ruxc_slot_stranger(ev, xd->s.clients[ev->wcid - 1].addr)) {
		xd->s.strangers++;
		return;
	}

	switch (ev->kind) {
	case RUXC_RX_BUTTON:
		if (xd->s.pairing && !xd->s.pairing_closing)
			dev_info(ruxc_dev_of(xd), "pair button: pairing already on\n");
		else
			ruxc_pairing_on(xd, PAIRING_WINDOW_S, "pair button");
		break;
	case RUXC_RX_PAIR:
		ruxc_pair_request(xd, ev->addr);
		break;
	case RUXC_RX_ASSOC:
		ruxc_associate(xd, ev->addr);
		break;
	case RUXC_RX_DISASSOC:
		ruxc_client_left(xd, ev->wcid, "disassociation");
		break;
	case RUXC_RX_LOST:
		ruxc_client_left(xd, ev->wcid, "lost");
		break;
	case RUXC_RX_ENCRYPT:
		ruxc_encrypt(xd, ev->wcid);
		break;
	case RUXC_RX_SWITCHED:
		ruxc_channel_answered(xd, ev->wcid, ev->status, ev->channel,
				      ev->tsf_low);
		break;
	case RUXC_RX_SURVEY:
		ruxc_channel_surveyed(xd, ev->wcid, ev->channel, ev->networks);
		break;
	case RUXC_RX_DATA:
		ruxc_data(xd, ev, xd->s.work_body);
		return;
	default:
		break;
	}
	/* Clients, pairing or a survey: anything but data may matter. */
	ruxc_channel_kick(xd);
}

static void ruxc_events_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(work, struct ruxc_session,
					      events);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	struct ruxc_rx_event ev;

	for (;;) {
		spin_lock_irq(&s->ev_lock);
		/* At an unbind the rest is dropped: each may wait for the MCU. */
		if (!s->ev_on || !s->ev_count) {
			spin_unlock_irq(&s->ev_lock);
			return;
		}
		ev = s->ev[s->ev_head];
		if (ev.kind == RUXC_RX_DATA && ev.data_len)
			memcpy(s->work_body,
			       s->ev_body + s->ev_head * RUXC_DATA_MAX,
			       ev.data_len);
		s->ev_head = (s->ev_head + 1) % RUXC_EVENT_QUEUE;
		s->ev_count--;
		spin_unlock_irq(&s->ev_lock);

		if (ruxc_gone(xd))
			continue;
		mutex_lock(&s->lock);
		ruxc_handle(xd, &ev);
		mutex_unlock(&s->lock);
	}
}

/*
 * Every second while needed, and at a write to the "pairing" file: end the
 * pairing window at its deadline, then retry failed removals and encryptions.
 */
static void ruxc_tick_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, tick);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	bool again = false;
	int i, err;

	if (ruxc_gone(xd))
		return;

	mutex_lock(&s->lock);
	if (s->closing || s->power_off) {
		mutex_unlock(&s->lock);
		return;
	}

	ruxc_pairing_asked(xd);

	/* The deadline first, so that failing retries never delay it. */
	if (s->pairing && ruxc_now_ms(xd) >= s->pairing_end) {
		err = ruxc_pairing_off(xd);
		if (!s->pairing) {
			s->windows_ended++;
			dev_info(ruxc_dev_of(xd), "pairing window ended%s\n",
				 err ? " (LED update failed, retrying)" : "");
		}
	}
	if (s->led_pending && !s->pairing)
		ruxc_update_led(xd);

	/* One removal retry per tick: each failure can take a few seconds. */
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		if (!s->clients[i].remove_pending)
			continue;
		if (ruxc_remove(xd, i + 1)) {
			again = true;
			break;
		}
		dev_info_ratelimited(ruxc_dev_of(xd), "client %d: removed on retry\n", i + 1);
		if (!s->pairing)
			ruxc_update_led(xd);
		break;
	}
	for (; i < RUXC_MAX_CLIENTS; i++)
		again |= s->clients[i].remove_pending;
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		struct ruxc_client *c = &s->clients[i];

		if (!c->encrypt_again || c->remove_pending || c->off)
			continue;
		ruxc_encrypt_now(xd, c);
		again |= c->encrypt_again;
	}
	again |= s->pairing || s->led_pending;
	mutex_unlock(&s->lock);
	ruxc_channel_kick(xd);

	if (again)
		queue_delayed_work(system_long_wq, &s->tick, TICK);
}

/* ---- switching controllers off ---- */

/**
 * ruxc_disconnect_kick() - a "disconnect" file was written
 * @xd: device; nothing happens while its session is not running
 */
void ruxc_disconnect_kick(struct ruxc_dev *xd)
{
	unsigned long flags;

	spin_lock_irqsave(&xd->s.ev_lock, flags);
	if (xd->s.ev_on)
		mod_delayed_work(system_long_wq, &xd->s.off, 0);
	spin_unlock_irqrestore(&xd->s.ev_lock, flags);
}

/*
 * From now on client @c is being switched off. Its frames are ignored then, so
 * no button and no key of its Chatpad may stay down, and there is no sound any
 * more.
 */
static void ruxc_off_begin(struct ruxc_dev *xd, struct ruxc_client *c)
{
	c->off = true;
	ruxc_pad_release(c);
	ruxc_chatpad_stop(c);
	ruxc_sound_remove(c);
	/* Its leaving says nothing about the channel. */
	ruxc_channel_leaving(xd, c->wcid);
	ruxc_off_init(&c->off_timer, ruxc_now_ms(xd));
}

/*
 * The next step of switching off the controller in slot @wcid, if it is to;
 * @wait: when to look again, unchanged once it is gone or only waits for its
 * removal.
 */
static void ruxc_switch_off(struct ruxc_dev *xd, int wcid, u64 *wait)
{
	struct ruxc_client *c = &xd->s.clients[wcid - 1];
	u64 ms;
	int err;

	while (c->used && !c->remove_pending && c->off) {
		/* Without GIP state there is nothing to tell it with. */
		switch (c->gip ? ruxc_off_poll(&c->off_timer,
					       ruxc_now_ms(xd), &ms) :
			RUXC_OFF_DROP) {
		case RUXC_OFF_WAIT:
			*wait = *wait ? min(*wait, ms) : ms;
			return;
		case RUXC_OFF_DROP:
			ruxc_give_up(xd, wcid);
			ruxc_client_left(xd, wcid, "did not switch off");
			ruxc_channel_kick(xd);
			return;
		case RUXC_OFF_SEND:
			err = ruxc_gip_power_off(c->gip);
			ruxc_off_sent(&c->off_timer, !err,
				      ruxc_now_ms(xd));
			if (err)
				dev_err(ruxc_dev_of(xd), "client %d: power off not sent (%d)\n",
					wcid, err);
			else
				dev_info(ruxc_dev_of(xd), "client %d: power off sent\n",
					 wcid);
			break;
		}
	}
}

/**
 * ruxc_idle_kick() - look at how long the controllers were idle
 * @xd: device; nothing happens while its session is not running
 *
 * A controller joined or the time to wait changed.
 */
void ruxc_idle_kick(struct ruxc_dev *xd)
{
	unsigned long flags;

	spin_lock_irqsave(&xd->s.ev_lock, flags);
	if (xd->s.ev_on)
		mod_delayed_work(system_long_wq, &xd->s.idle, 0);
	spin_unlock_irqrestore(&xd->s.ev_lock, flags);
}

/*
 * Remove client @c if it associated and never sent a GIP message: it would
 * keep its slot and the light on, and take part in every channel move without
 * answering. One that has sent anything stays, whatever became of its
 * authentication: instruments do not authenticate. True if it is gone or
 * waits for its removal; @wait: when to look again.
 */
static bool ruxc_silent(struct ruxc_dev *xd, struct ruxc_client *c,
			u64 *wait)
{
	int wcid = c->wcid;
	u64 ms;

	if (c->heard)
		return false;
	if (ruxc_silent_due(c->since_ms, ruxc_now_ms(xd), &ms))
		/* Not while the controllers are changing the channel. */
		ms = ruxc_channel_hold(xd);
	if (ms) {
		*wait = *wait ? min(*wait, ms) : ms;
		return false;
	}
	ruxc_give_up(xd, wcid);
	/* Its leaving says nothing about the channel. */
	ruxc_channel_leaving(xd, wcid);
	ruxc_client_left(xd, wcid, "sent nothing for 30 s");
	ruxc_channel_kick(xd);
	return true;
}

/* Go on with the authentication of one that stopped answering. */
static void ruxc_auth_look(struct ruxc_dev *xd, struct ruxc_client *c,
			   u64 *wait)
{
	u64 ms;

	if (!c->gip)
		return;
	/* Not around a channel switch; a send takes time. */
	ms = ruxc_channel_hold(xd);
	if (!ms) {
		ms = ruxc_gip_auth_step(c->gip);
		ruxc_client_show(c);
		if (c->gip->headset_due)
			ruxc_sound_kick(xd);
	}
	if (ms)
		*wait = *wait ? min(*wait, ms) : ms;
}

/*
 * Have the controllers that nobody uses switched off, remove those that never
 * said anything, and go on with those that stopped authenticating. Runs again
 * when the time of the next one may be over.
 */
static void ruxc_idle_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, idle);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	unsigned int minutes = ruxc_idle_minutes();
	u64 ms, wait = 0;
	bool off = false;
	int i;

	guard(mutex)(&s->lock);
	/* All of them are switched off then. */
	if (READ_ONCE(s->going) != RUXC_GOING_ON || s->power_off)
		return;
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		struct ruxc_client *c = &s->clients[i];
		bool used;

		if (!c->used || c->remove_pending || c->off ||
		    ruxc_silent(xd, c, &wait))
			continue;
		ruxc_auth_look(xd, c, &wait);
		/* Each is asked, as that also forgets what was. */
		used = ruxc_pad_used(c);
		used |= ruxc_sound_used(c);
		used |= c->typed;
		c->typed = false;
		switch (ruxc_idle_poll(&c->idle, minutes, used,
				       ruxc_now_ms(xd), &ms)) {
		case RUXC_IDLE_NEVER:
			break;
		case RUXC_IDLE_WAIT:
			wait = wait ? min(wait, ms) : ms;
			break;
		case RUXC_IDLE_OFF:
			dev_info(ruxc_dev_of(xd), "client %d: idle for %u min, switching off\n",
				 c->wcid, minutes);
			ruxc_off_begin(xd, c);
			ruxc_channel_kick(xd);
			off = true;
			break;
		}
	}
	if (off)
		ruxc_disconnect_kick(xd);
	if (wait)
		mod_delayed_work(system_long_wq, &s->idle,
				 msecs_to_jiffies(min(wait, IDLE_LOOK_MS)) + 1);
}

/*
 * Every controller is off before a sleep: have the firmware wake the system
 * if the receiver may. The radio stays as it is until the unbind, which
 * follows unless the sleep is called off.
 */
static void ruxc_prepare_sleep(struct ruxc_dev *xd, enum ruxc_going going)
{
	struct ruxc_session *s = &xd->s;
	struct device *dev = ruxc_dev_of(xd);
	int err;

	ruxc_pairing_off(xd);
	if (s->pairing) {
		dev_warn(dev, "pairing not ended before sleep, the receiver will not wake the system\n");
		return;
	}
	/* After a hibernation the receiver starts anew, whatever it was told. */
	if (going != RUXC_GOING_TO_SLEEP || !ruxc_may_wake(xd)) {
		dev_info(dev, "no controller left, the receiver will not wake the system\n");
		return;
	}
	err = ruxc_arm_wake(xd);
	s->wake = err ? RUXC_WAKE_UNSURE : RUXC_WAKE_ARMED;
	if (err)
		dev_warn(dev, "the receiver will not wake the system (%d)\n",
			 err);
	else
		dev_info(dev, "no controller left, the receiver will wake the system (channel %u)\n",
			 xd->radio.ch[xd->radio.cur].index);
}

/*
 * The system stays on although the controllers were switched off: the sleep
 * was called off before the USB core unbound the driver. Let them connect
 * again. Returns when to look again in ms, or 0.
 */
static u64 ruxc_stay(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;
	u64 now = ruxc_now_ms(xd);

	if (s->wake == RUXC_WAKE_UNDONE && now < s->reset_again)
		return s->reset_again - now;
	if (s->wake != RUXC_WAKE_NO) {
		/*
		 * Its radio does not come back otherwise. The USB core unbinds
		 * the driver for the reset and probes it again; it may also
		 * drop the reset without a word.
		 */
		s->wake = RUXC_WAKE_UNDONE;
		s->reset_again = now + RESET_RETRY_MS;
		dev_info(ruxc_dev_of(xd), "sleep called off, resetting the receiver\n");
		usb_queue_reset_device(xd->intf);
		return RESET_RETRY_MS;
	}

	/* A controller that has not left yet is still switched off. */
	s->power_off = false;
	s->powered_off = false;
	dev_info(ruxc_dev_of(xd), "sleep called off, controllers may connect again\n");
	/* What waited: the pairing window, removals, the channel, idle ones. */
	mod_delayed_work(system_long_wq, &s->tick, 0);
	ruxc_sim_rejoin(xd);
	ruxc_channel_kick(xd);
	ruxc_idle_kick(xd);
	return 0;
}

/*
 * Let the system go on, unless it meanwhile told of something else: the run
 * queued by that notice ends the wait.
 */
static void ruxc_off_complete(struct ruxc_session *s, enum ruxc_going going)
{
	guard(spinlock_irqsave)(&s->ev_lock);
	if (s->going == going)
		complete_all(&s->off_done);
}

/*
 * Switch off the controllers whose "disconnect" file was written and drop
 * those that do not leave. When the system is powering off or going to sleep:
 * all of them, then stop the radio or prepare the receiver for the sleep, and
 * let the system go on.
 */
static void ruxc_off_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, off);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	enum ruxc_going going;
	int i, n = 0, err;
	u64 wait, next = 0;
	bool all;

	mutex_lock(&s->lock);
	going = READ_ONCE(s->going);
	all = going != RUXC_GOING_ON;
	if (!all && s->power_off) {
		wait = ruxc_stay(xd);
		if (wait) {
			if (!ruxc_gone(xd))
				mod_delayed_work(system_long_wq, &s->off,
						 msecs_to_jiffies(wait) + 1);
			goto out;
		}
	}
	if (all && s->powered_off && s->gone == going &&
	    s->wake != RUXC_WAKE_UNDONE) {
		/* Another notice after the first one. */
		ruxc_off_complete(s, going);
		goto out;
	}
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		struct ruxc_client *c = &s->clients[i];
		bool asked = ruxc_controller_take_disconnect(c->controller);

		if (!c->used || c->remove_pending)
			continue;
		n++;
		if (c->off || (!asked && !all))
			continue;
		ruxc_off_begin(xd, c);
		if (!all) {
			dev_info(ruxc_dev_of(xd), "client %d: switching off, as asked\n",
				 c->wcid);
			ruxc_channel_kick(xd);
		}
	}
	if (all && !s->power_off) {
		s->power_off = true;
		dev_info(ruxc_dev_of(xd), "system %s: switching off %d controllers\n",
			 going == RUXC_GOING_OFF ? "power-off" :
			 going == RUXC_GOING_TO_SLEEP ? "suspend" :
			 "hibernation", n);
	}
	/* Not while the controllers are changing the channel. */
	wait = ruxc_channel_hold(xd);
	for (i = 0; i < RUXC_MAX_CLIENTS && !wait && !ruxc_gone(xd); i++)
		ruxc_switch_off(xd, i + 1, &next);
	wait = wait ?: next;
	/* A switch that is still to come would leave the wake channel. */
	if (!wait && going == RUXC_GOING_TO_SLEEP && s->channel.move.on &&
	    ruxc_may_wake(xd))
		wait = POWER_OFF_LOOK_MS;
	if (wait && !ruxc_gone(xd)) {
		/*
		 * A shutdown holds the device lock, so no disconnect ends
		 * this after an unplug: look often enough to notice one.
		 */
		if (all)
			wait = min(wait, POWER_OFF_LOOK_MS);
		mod_delayed_work(system_long_wq, &s->off,
				 msecs_to_jiffies(wait) + 1);
		goto out;
	}
	if (!all)
		goto out;

	/* Not removed at the receiver (no retries now): the link ends anyway. */
	for (i = 0, n = 0; i < RUXC_MAX_CLIENTS; i++)
		n += s->clients[i].used;

	s->powered_off = true;
	s->gone = going;
	if (going != RUXC_GOING_OFF) {
		if (!ruxc_gone(xd))
			ruxc_prepare_sleep(xd, going);
		ruxc_off_complete(s, going);
		goto out;
	}

	/*
	 * A receiver that keeps its USB power would go on beaconing, and
	 * blinking if a pairing window is open.
	 */
	err = ruxc_gone(xd) ? -ENODEV : ruxc_radio_quiesce(xd);
	if (err)
		dev_info(ruxc_dev_of(xd), "system power-off: radio not stopped (%d)\n",
			 err);
	else
		dev_info(ruxc_dev_of(xd), "system power-off: radio stopped, %d controllers left\n",
			 n);
	if (!err && s->pairing) {
		s->pairing = false;
		s->pairing_closing = false;
		ruxc_show_pairing(xd);
		ruxc_update_led(xd);
	}
	ruxc_off_complete(s, going);
out:
	mutex_unlock(&s->lock);
}

/**
 * ruxc_session_going() - switch the controllers off before the system goes
 * @xd: device
 * @going: at a power-off also stop the radio, before a sleep prepare for it
 *
 * Returns when that is done, when the session is stopped, or after
 * POWER_OFF_MAX_MS.
 */
void ruxc_session_going(struct ruxc_dev *xd, enum ruxc_going going)
{
	struct ruxc_session *s = &xd->s;

	scoped_guard(spinlock_irqsave, &s->ev_lock) {
		if (!s->ev_on)
			return;
		reinit_completion(&s->off_done);
		WRITE_ONCE(s->going, going);
		mod_delayed_work(system_long_wq, &s->off, 0);
	}
	if (!wait_for_completion_timeout(&s->off_done,
					 msecs_to_jiffies(POWER_OFF_MAX_MS)))
		dev_warn(ruxc_dev_of(xd), "controllers not off after %d ms, going on\n",
			 POWER_OFF_MAX_MS);
}

/**
 * ruxc_session_stay() - a sleep is over or was called off
 * @xd: device; nothing happens if it was not told of one
 */
void ruxc_session_stay(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;

	guard(spinlock_irqsave)(&s->ev_lock);
	if (s->going == RUXC_GOING_OFF)
		return;
	WRITE_ONCE(s->going, RUXC_GOING_ON);
	if (s->ev_on)
		mod_delayed_work(system_long_wq, &s->off, 0);
}

/* ---- test_events: synthetic messages through the receive path ---- */

static const u8 test_pad_a[RUXC_ADDR_LEN] = { 0x02, 0, 0, 0, 0, 0xa1 };
static const u8 test_pad_b[RUXC_ADDR_LEN] = { 0x02, 0, 0, 0, 0, 0xa2 };

/* Port 1 firmware event @type with @data. */
static void ruxc_test_event(struct ruxc_dev *xd, u8 type, const u8 *data,
			    size_t len)
{
	u8 msg[16] = { };

	put_unaligned_le32(1U << 27 | (u32)type << 20 | 4, msg);
	if (len)
		memcpy(msg + 4, data, len);
	ruxc_rx_message(xd, msg, 12);
}

/*
 * Port 0 frame from @addr (slot @wcid) to @bss (RA and BSSID) with frame
 * control @fc and @body; a protected one is marked as decrypted.
 */
static void ruxc_test_frame_to(struct ruxc_dev *xd, const u8 *bss, u16 fc,
			       u8 wcid, const u8 *addr, const u8 *body,
			       size_t len)
{
	size_t hlen = (fc & 0x00fc) == 0x0088 ? 26 : 24;
	u8 msg[4 + 32 + 26 + RUXC_TEST_BODY_MAX + 4] = { };
	u8 *f = msg + 4 + 32;

	if (WARN_ON(len > RUXC_TEST_BODY_MAX))
		return;
	put_unaligned_le32(wcid | (u32)(hlen + len) << 16, msg + 4 + 4);
	if (fc & 0x4000)
		put_unaligned_le32(RUXC_RXINFO_DECRYPT, msg + 4);
	put_unaligned_le16(fc, f);
	memcpy(f + 4, bss, RUXC_ADDR_LEN);
	memcpy(f + 10, addr, RUXC_ADDR_LEN);
	memcpy(f + 16, bss, RUXC_ADDR_LEN);
	if (len)
		memcpy(f + hlen, body, len);
	ruxc_rx_message(xd, msg, 4 + 32 + hlen + len + 4);
}

static void ruxc_test_frame(struct ruxc_dev *xd, u16 fc, u8 wcid,
			    const u8 *addr, const u8 *body, size_t len)
{
	ruxc_test_frame_to(xd, xd->radio.addr, fc, wcid, addr, body, len);
}

/* test_gip: a packet of a simulated headset's microphone; in any context. */
void ruxc_test_sound(struct ruxc_dev *xd, u8 wcid, const u8 *addr,
		     const u8 *gip, size_t len)
{
	ruxc_test_frame(xd, 0x4088, wcid, addr, gip, len);
}

/* The slot a synthetic pad got: not the first one if that rests. */
static u8 ruxc_test_wcid(struct ruxc_dev *xd, const u8 *addr)
{
	guard(mutex)(&xd->s.lock);
	return ruxc_find(xd, addr);
}

static void ruxc_test_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, test);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	static const u8 pair[] = { 0x70, 0x01 };
	static const u8 gip[] = { 0x20, 0x00, 0x01, 0x00 };
	unsigned long next = HZ;
	u8 wcid;

	dev_info(ruxc_dev_of(xd), "test event %d\n", s->test_step);
	switch (s->test_step++) {
	case 0:
		ruxc_test_event(xd, 0x04, NULL, 0);	/* pair button */
		break;
	case 1:
	case 2:					/* and its repeat */
		ruxc_test_frame(xd, 0x0000, 0xff, test_pad_a, test_assoc,
				sizeof(test_assoc));
		break;
	case 3:
		ruxc_test_frame(xd, 0x0000, 0xff, test_pad_b, test_assoc,
				sizeof(test_assoc));
		break;
	case 4:
		ruxc_test_frame(xd, 0x0088, ruxc_test_wcid(xd, test_pad_b),
				test_pad_b, gip, sizeof(gip));
		/* For another network: counted, not answered. */
		ruxc_test_frame_to(xd, test_pad_b, 0x0000, 0xff, test_pad_a,
				   test_assoc, sizeof(test_assoc));
		break;
	case 5:
		ruxc_test_frame(xd, 0x0070, ruxc_test_wcid(xd, test_pad_b),
				test_pad_b, test_encrypt, sizeof(test_encrypt));
		break;
	case 6:
		ruxc_test_frame(xd, 0x00a0, ruxc_test_wcid(xd, test_pad_a),
				test_pad_a, NULL, 0);
		break;
	case 7:
		wcid = ruxc_test_wcid(xd, test_pad_b);
		ruxc_test_event(xd, 0x0e, &wcid, 1);	/* client lost */
		break;
	case 8:
		wcid = 5;
		ruxc_test_event(xd, 0x0e, &wcid, 1);	/* not a client */
		next = PAIRING_WINDOW_S * HZ;	/* let the first window end */
		break;
	case 9:
		ruxc_test_event(xd, 0x04, NULL, 0);
		break;
	case 10:
		ruxc_test_frame(xd, 0x0070, 0xff, test_pad_a, pair,
				sizeof(pair));
		/* test_gip waits for this script (both want client 1). */
		if (s->test_gip)
			schedule_delayed_work(&s->gip_test, HZ);
		return;
	default:
		return;
	}
	schedule_delayed_work(&s->test, next);
}

static void ruxc_gip_test_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, gip_test);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	u8 addr[RUXC_ADDR_LEN];
	unsigned int join;
	bool again;
	int i;

	mutex_lock(&s->lock);
	join = s->sim_join;
	s->sim_join = 0;
	again = s->sim_rejoined;
	mutex_unlock(&s->lock);
	for (i = 0; i < RUXC_SIM_PADS; i++) {
		if (!(join & BIT(i)))
			continue;
		memcpy(addr, test_pad_sim, sizeof(addr));
		addr[RUXC_ADDR_LEN - 1] += i;
		dev_info(ruxc_dev_of(xd), "test: simulated pad %c (..:%02x) asks to associate%s\n",
			 'A' + i, addr[RUXC_ADDR_LEN - 1],
			 again ? " again" : "");
		ruxc_test_frame(xd, 0x0000, 0xff, addr, test_assoc,
				sizeof(test_assoc));
	}
}

/* ---- session lifetime ---- */

int ruxc_session_init(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;

	s->ev_body = kvcalloc(RUXC_EVENT_QUEUE, RUXC_DATA_MAX, GFP_KERNEL);
	s->work_body = kmalloc(RUXC_DATA_MAX, GFP_KERNEL);
	if (!s->ev_body || !s->work_body) {
		kvfree(s->ev_body);
		kfree(s->work_body);
		return -ENOMEM;
	}
	mutex_init(&s->lock);
	spin_lock_init(&s->ev_lock);
	INIT_WORK(&s->events, ruxc_events_work);
	INIT_DELAYED_WORK(&s->tick, ruxc_tick_work);
	INIT_DELAYED_WORK(&s->test, ruxc_test_work);
	INIT_DELAYED_WORK(&s->gip_test, ruxc_gip_test_work);
	INIT_DELAYED_WORK(&s->rumble, ruxc_rumble_work);
	INIT_DELAYED_WORK(&s->light, ruxc_light_work);
	INIT_DELAYED_WORK(&s->headsets, ruxc_headsets_work);
	INIT_DELAYED_WORK(&s->chatpads, ruxc_chatpads_work);
	INIT_DELAYED_WORK(&s->chunks, ruxc_chunks_work);
	INIT_DELAYED_WORK(&s->off, ruxc_off_work);
	INIT_DELAYED_WORK(&s->idle, ruxc_idle_work);
	INIT_DELAYED_WORK(&s->channel_work, ruxc_channel_work);
	init_completion(&s->off_done);
	return 0;
}

/* After ruxc_session_cleanup() or a failed probe. */
void ruxc_session_free(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;

	kvfree(s->ev_body);
	kfree_sensitive(s->work_body);
	mutex_destroy(&s->lock);
}

/**
 * ruxc_session_start() - accept events from now on
 * @xd: device with the radio on
 * @test_events: start the synthetic event script
 * @test_gip: number of simulated controllers
 * @test_pads: their models, separated by commas, or NULL
 * @test_busy: load in percent to take for the operating channel, or 0
 *
 * Events that arrived before (a previous session's clients, frames from
 * the survey) were dropped; their count is logged.
 */
void ruxc_session_start(struct ruxc_dev *xd, int test_events, int test_gip,
			const char *test_pads, unsigned int test_busy)
{
	struct ruxc_session *s = &xd->s;
	unsigned long t0 = jiffies;
	int err;

	/* Known answers of the crypto the authentication needs. */
	err = ruxc_auth_selftest();
	s->crypto_ok = !err;
	if (err)
		dev_err(ruxc_dev_of(xd), "crypto self-test failed (%d): controllers will not be authenticated\n",
			err);
	else
		dev_info(ruxc_dev_of(xd), "crypto self-test passed in %u ms\n",
			 jiffies_to_msecs(jiffies - t0));
	s->test_gip = s->crypto_ok ? clamp(test_gip, 0, RUXC_SIM_PADS) : 0;
	s->test_pads = test_pads;
	s->sim_join = BIT(s->test_gip) - 1;

	ruxc_channel_init(xd, ruxc_dev_of(xd), test_busy * 1000);
	/* The other receivers' channels may have changed since the survey. */
	s->channel.refresh = true;

	spin_lock_irq(&s->ev_lock);
	s->ev_head = 0;
	s->ev_count = 0;
	s->ev_on = true;
	spin_unlock_irq(&s->ev_lock);
	ruxc_ff_start(xd);
	ruxc_light_start(xd);
	ruxc_channel_kick(xd);

	dev_info(ruxc_dev_of(xd), "session: events on (%d dropped before ready, %d malformed)\n",
		 atomic_read(&s->ev_dropped), atomic_read(&s->rx_bad));
	atomic_set(&s->ev_dropped, 0);
	atomic_set(&s->rx_bad, 0);
	atomic_set(&s->rx_data, 0);
	atomic_set(&s->rx_data_protected, 0);
	atomic_set(&s->rx_other_bss, 0);

	if (test_events == 1) {
		dev_info(ruxc_dev_of(xd), "test: synthetic events start in 1 s\n");
		schedule_delayed_work(&s->test, HZ);
	} else if (s->test_gip) {
		dev_info(ruxc_dev_of(xd), "test: %d simulated controller%s start in 1 s\n",
			 s->test_gip, s->test_gip == 1 ? "" : "s");
		schedule_delayed_work(&s->gip_test, HZ);
	}
}

/* Stop accepting events; after this no session work runs. */
void ruxc_session_stop(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;

	spin_lock_irq(&s->ev_lock);
	s->ev_on = false;
	spin_unlock_irq(&s->ev_lock);

	ruxc_ff_stop(xd);
	ruxc_light_stop(xd);
	cancel_delayed_work_sync(&s->test);
	cancel_work_sync(&s->events);
	cancel_delayed_work_sync(&s->idle);	/* queued by the event work */
	cancel_delayed_work_sync(&s->chunks);	/* as well */
	cancel_delayed_work_sync(&s->off);	/* and this one also by those */
	/* A notice of a sleep need not wait any longer. */
	complete_all(&s->off_done);
	cancel_delayed_work_sync(&s->tick);
	cancel_delayed_work_sync(&s->channel_work);
	cancel_delayed_work_sync(&s->headsets);
	cancel_delayed_work_sync(&s->chatpads);
	/* Last: the works above may queue a rejoin (test_gip>1). */
	cancel_delayed_work_sync(&s->gip_test);
}

/**
 * ruxc_session_cleanup() - remove clients, end pairing, stop the beacon
 * @xd: device, after ruxc_session_stop()
 *
 * Nothing is sent when the receiver is gone, or told to wake the system.
 */
void ruxc_session_cleanup(struct ruxc_dev *xd)
{
	struct ruxc_session *s = &xd->s;
	int i, err, left = 0, pads = 0, stops = 0;
	bool armed;

	mutex_lock(&s->lock);
	/* A tick queued by a failed removal below does nothing. */
	s->closing = true;
	/* Told to wake the system just before: keep the radio as it is. */
	armed = s->wake == RUXC_WAKE_ARMED && s->going == RUXC_GOING_TO_SLEEP;
	dev_info(ruxc_dev_of(xd), "session: %u channel moves, %u controllers followed, %u lost, %u alternate updates\n",
		 s->channel.moves, s->channel.followed, s->channel.lost,
		 s->channel.refreshed);
	/* Leaving now is no sign that a controller did not follow. */
	ruxc_channel_init(xd, ruxc_dev_of(xd), 0);
	for (i = 0; i < RUXC_MAX_CLIENTS; i++)
		if (s->clients[i].pad)
			pads++;

	/*
	 * Every pad with an input device gets a rumble stop first, whatever
	 * it played last (the memless helper may still hold an effect), so
	 * no pad keeps rumbling once the receiver is gone.
	 */
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		struct ruxc_client *c = &s->clients[i];

		if (!c->pad || !c->gip || !c->gip->gamepad)
			continue;
		if (ruxc_gone(xd)) {
			dev_info(ruxc_dev_of(xd), "client %d: rumble stop at unbind not sent (receiver gone)\n",
				 c->wcid);
			continue;
		}
		err = ruxc_pad_rumble_stop(c, false);
		if (err > 0)
			continue;
		if (err)
			dev_info(ruxc_dev_of(xd), "client %d: rumble stop at unbind not sent (%d)\n",
				 c->wcid, err);
		else
			dev_info(ruxc_dev_of(xd), "client %d: rumble stop sent at unbind\n",
				 c->wcid);
		stops += !err;
	}
	/* Let the stops go out before the clients are removed. */
	if (stops)
		msleep(50);
	mutex_unlock(&s->lock);

	if (armed && !ruxc_gone(xd))
		dev_info(ruxc_dev_of(xd), "session: the receiver waits for a controller to wake the system\n");
	if (!armed && !ruxc_gone(xd)) {
		mutex_lock(&s->lock);
		ruxc_pairing_off(xd);
		/*
		 * A receiver that stopped answering costs seconds per command:
		 * no further removals then (the next probe resets it).
		 */
		for (i = 0, err = 0; i < RUXC_MAX_CLIENTS; i++) {
			if (!s->clients[i].used)
				continue;
			if (err != -ETIMEDOUT && err != -ENODEV)
				err = ruxc_remove(xd, i + 1);
			left += !s->clients[i].used;
		}
		if (err != -ETIMEDOUT && err != -ENODEV)
			ruxc_set_led(xd, RUXC_LED_OFF);
		mutex_unlock(&s->lock);
		/* The tick may have been queued again by a failed removal. */
		cancel_delayed_work_sync(&s->tick);

		ruxc_radio_quiesce(xd);
	}

	/* What a failed removal or a gone receiver left: free and wipe. */
	for (i = 0; i < RUXC_MAX_CLIENTS; i++)
		ruxc_gip_detach(xd, &s->clients[i]);

	dev_info(ruxc_dev_of(xd), "session: %u associations (%u repeated requests), %u removals (%u failed tries), %u removed at unbind, %u pair responses, %u pairing windows ended, %u encryption requests, %u events for unknown clients, %d data frames (%d protected, %u for free slots), %d association requests for other networks, %d malformed, %d events dropped%s\n",
		 s->associations, s->repeats, s->removals, s->removal_failures,
		 left, s->pair_responses, s->windows_ended, s->encrypt_requests,
		 s->unknown_client, atomic_read(&s->rx_data),
		 atomic_read(&s->rx_data_protected), s->data_unknown,
		 atomic_read(&s->rx_other_bss), atomic_read(&s->rx_bad),
		 atomic_read(&s->ev_dropped),
		 ruxc_gone(xd) ? ", receiver gone" : "");
	if (s->strangers)
		dev_info(ruxc_dev_of(xd), "session: %u frames ignored: from the controller that had the slot before\n",
			 s->strangers);
	dev_info(ruxc_dev_of(xd), "session: at unbind %d rumble stops sent, %d input devices removed\n",
		 stops, pads);
}
