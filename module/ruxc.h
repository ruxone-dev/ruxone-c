/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Shared state of the ruxone-c driver: the USB transport (ruxc_main.c), the
 * radio (ruxc_radio.c) and the wireless clients (ruxc_client.c).
 */
#ifndef RUXC_H
#define RUXC_H

#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#include "ruxc_channel.h"
#include "ruxc_driver.h"
#include "ruxc_gip.h"
#include "ruxc_idle.h"
#include "ruxc_proto.h"
#include "ruxc_slot.h"
#include "ruxc_status.h"
#include "ruxc_wlan.h"

#define RUXC_EP_OUT		0x04
#define RUXC_URBS_PER_EP		4
/*
 * Eight controllers that join at the same time (after a replug of the
 * receiver) send over 48 frames while the event work answers the first.
 */
#define RUXC_EVENT_QUEUE		128
#define RUXC_EVENT_DATA_MAX	112	/* data frames leave the rest free */
#define RUXC_EVENT_JOIN_MAX	120	/* requests to pair or associate, too */
#define RUXC_EVENT_SOUND_MAX	16	/* frames with nothing but samples */

/* test_gip: longest frame body, a packet from a headset's microphone. */
#define RUXC_TEST_BODY_MAX	400

enum { RUXC_IN_WLAN, RUXC_IN_CMD, RUXC_IN_COUNT };

struct ruxc_battery;
struct ruxc_chatpad;
struct ruxc_controller;
struct ruxc_dev;
struct ruxc_light;
struct ruxc_pad;
struct ruxc_receiver;
struct ruxc_sound;

struct ruxc_in_ep {
	u8 addr;
	size_t len;
	unsigned long flags;
	struct usb_anchor anchor;	/* submitted URBs */
	struct usb_anchor parked;	/* URBs waiting for recovery */
	struct delayed_work recover;	/* resubmits parked URBs */
	struct ruxc_dev *xd;
	atomic_t allocated;	/* URBs created for this endpoint */
	atomic_t released;	/* URBs whose last reference we dropped */
	atomic_t in_flight;	/* submitted to the host controller */
	atomic_t n_parked;	/* URBs in the parked anchor */
	atomic_t done;		/* successful completions */
	atomic64_t bytes;
	atomic_t errors;	/* error completions */
	atomic_t streak;	/* errors since the last success */
	atomic_t recovered;	/* resubmits by the recovery work */
	bool slow;		/* retrying every RUXC_RECOVER_SLOW_MS */
};

/*
 * Radio state, written during ruxc_radio_init(); later only the channel,
 * its load and the alternatives, under the session lock (ruxc_channel.c).
 */
struct ruxc_radio {
	u16 chip_id;
	u8 addr[RUXC_ADDR_LEN];
	const char *addr_from;	/* where the address is from, for the log */
	struct ruxc_channel ch[RUXC_CHANNELS];
	int cur;		/* index of the operating channel */
	bool surveyed;		/* channel chosen by load: it may move */
	u32 loads[RUXC_CHANNELS];
	u8 alt[3];		/* alternative channels in the beacon */
	bool on;		/* beacon set up: quiesce before unbind */
};

struct ruxc_client {
	struct ruxc_dev *xd;
	u8 wcid;
	u8 addr[RUXC_ADDR_LEN];
	bool used;
	bool remove_pending;	/* REMOVE_CLIENT failed; retried by the tick */
	struct ruxc_controller *controller;	/* status files */
	struct ruxc_gip_client *gip;	/* GIP host state, while used */
	struct ruxc_pad *pad;		/* input device (ruxc_input.c) */
	struct ruxc_battery *battery;	/* power supply (ruxc_battery.c) */
	struct ruxc_gp_battery reading;	/* from the last STATUS */
	struct ruxc_light *light;	/* Guide light (ruxc_light.c) */
	bool keyed;		/* link key installed in the receiver */
	bool protected_tx;	/* encryption enabled: frames sent protected */
	bool encrypt_again;	/* enabling it failed; the tick retries */
	u8 encrypt_tries;
	bool detached;		/* GIP state and devices dropped */
	bool off;		/* told to switch off: its frames are ignored */
	struct ruxc_off_timer off_timer;	/* while off */
	struct ruxc_idle idle;	/* how long nobody used it */
	bool heard;		/* it sent a GIP message */
	u64 since_ms;		/* when it associated */
	bool typed;		/* its Chatpad sent something since the last look */
	struct ruxc_gip_sim *sim;	/* test_gip simulated controller */
	unsigned int plugs;	/* accessories plugged in and out so far */
	struct ruxc_chatpad *chatpad;	/* the one in use (ruxc_chatpad.c) */
	struct ruxc_gp_keyboards keyboards;	/* registered for it */
	bool types;		/* it may type, as last seen in "chatpad" */
	struct ruxc_sound *sound;	/* of its headset (ruxc_sound.c) */
	u8 sound_tries;		/* that failed to make it */
	u64 sound_again_ms;	/* when to try again */
	bool off_air;		/* test_gip: frames go to the simulation only */
	unsigned int frames, frames_protected;
};

/* Where the system is going: unless "on", the controllers are switched off. */
enum ruxc_going {
	RUXC_GOING_ON,
	RUXC_GOING_OFF,		/* power-off or halt */
	RUXC_GOING_TO_SLEEP,
	RUXC_GOING_TO_HIBERNATE,
};

/* Whether the receiver's firmware is told to wake the system. */
enum ruxc_wake {
	RUXC_WAKE_NO,
	RUXC_WAKE_ARMED,
	RUXC_WAKE_UNSURE,		/* arming failed half way */
	RUXC_WAKE_UNDONE,		/* sleep called off: being reset */
};

/* Pairing and client slots. */
struct ruxc_session {
	struct mutex lock;		/* pairing, client slots, counters */
	bool pairing;
	bool pairing_closing;		/* closing it failed; the tick retries */
	bool led_pending;		/* LED update failed; the tick retries */
	bool closing;			/* unbind cleanup started */
	u64 pairing_end;		/* ktime_get() in ms */
	struct ruxc_pair_answers pair_answers;
	struct ruxc_client clients[RUXC_MAX_CLIENTS];
	struct ruxc_slots slots;	/* how those without a client got free */
	struct delayed_work tick;	/* pairing deadline, removal retries */
	struct work_struct events;	/* drains the event queue */
	struct delayed_work test;	/* test_events script */
	int test_step;
	struct delayed_work gip_test;	/* test_gip: associate the simulation */
	const char *test_pads;		/* their models */
	int test_gip;			/* simulated controllers, 0..8 */
	unsigned int sim_join;		/* test_gip: BIT(i) associates pad i */
	bool sim_rejoin_due;		/* test_gip>1: pad A left, join again */
	u8 sim_rejoin_wcid;		/* once this slot is free */
	bool sim_rejoined;
	bool crypto_ok;			/* self-test passed: GIP host on */
	struct delayed_work rumble;	/* sends stored rumble levels */
	bool ff_on;			/* under ruxc_ff_lock */
	struct delayed_work light;	/* sends stored Guide lights */
	bool light_on;			/* under ruxc_light_lock */
	struct delayed_work chunks;	/* repeats acknowledgments */
	struct delayed_work headsets;	/* starts them, sets their volume */
	/* By slot, for the receive completion; the same as in the client. */
	struct ruxc_sound __rcu *sound[RUXC_MAX_CLIENTS];
	struct delayed_work chatpads;	/* follows the "chatpad" files */
	struct delayed_work off;	/* switches controllers off */
	struct delayed_work idle;	/* finds those that nobody uses */
	enum ruxc_going going;		/* written under ev_lock */
	struct completion off_done;	/* pads off, the system may go on */
	bool power_off;			/* started: no client may join */
	bool powered_off;		/* finished */
	enum ruxc_going gone;		/* for what it finished */
	enum ruxc_wake wake;
	u64 reset_again;		/* wake undone: when to ask again, ms */
	struct ruxc_policy channel;	/* load, moves, alternates */
	struct delayed_work channel_work;	/* its steps */
	atomic_t epoch;			/* channel moves so far */

	unsigned int associations, repeats, removals, removal_failures;
	unsigned int pair_responses, encrypt_requests, unknown_client;
	unsigned int windows_ended;
	unsigned int data_unknown;	/* data frames for free slots */
	unsigned int strangers;		/* frames of a slot's client before */

	/* Event queue, filled in IN completion context. */
	spinlock_t ev_lock;
	bool ev_on;			/* accept events (after ready) */
	struct ruxc_rx_event ev[RUXC_EVENT_QUEUE];
	u8 *ev_body;			/* RUXC_DATA_MAX per queue slot */
	u8 *work_body;			/* body of the event being handled */
	unsigned int ev_head, ev_count;
	atomic_t ev_dropped;		/* queue full or not accepting */
	atomic_t rx_bad, rx_data, rx_data_protected;
	atomic_t rx_other_bss;		/* association requests for others */
};

struct ruxc_dev {
	struct usb_device *udev;
	struct usb_interface *intf;
	int index;		/* receiver number, the lowest one free */
	const char *fw_name;	/* firmware file of this receiver model */
	bool beacons_known;	/* its beacon counter is known to be right */
	struct ruxc_receiver *rx;	/* status files (ruxc_receiver.c) */

	struct delayed_work start;	/* brings the receiver up */
	struct notifier_block sleep;	/* before suspend and after */
	bool sleep_on;		/* it is registered; fixed once ending */
	/* Used by the start work only. */
	struct ruxc_retry retry;
	unsigned int starts;	/* attempts so far */
	bool uploaded;		/* the MCU may have left its ROM */
	bool silent;		/* no beacons counted at the last start */
	bool reset_done;	/* its USB port was reset for want of beacons */
	struct task_struct *resetter;	/* the start work during that reset */
	bool starting;		/* in an attempt: give up if ending */
	bool ending;		/* unbind or power-off: no start any more */
	bool ready;		/* session started; fixed once ending */

	/* Under ruxc_bound_lock: what the receivers know of each other. */
	struct list_head bound;
	u16 channels;		/* in use, as BIT(channel table index) */
	bool addr_known;	/* radio.addr is on air */
	unsigned long stopping;

	struct ruxc_in_ep in[RUXC_IN_COUNT];

	struct mutex mcu_lock;	/* bulk OUT buffer, MCU sequence, MCU stats */
	u8 *out_buf;
	u8 mcu_seq;
	unsigned int mcu_cmds, mcu_retries, mcu_slowest_ms;
	unsigned int mcu_unanswered;	/* tries in a row */
	spinlock_t answer_lock;	/* answer slot, shared with IN completion */
	u8 answer_seq;		/* awaited sequence, 0 when none */
	enum ruxc_mcu_answer answer;
	struct completion answer_done;

	atomic_t inject_left;	/* test_in_error: completions to rewrite */
	int inject_status;

	struct ruxc_radio radio;
	struct ruxc_session s;
};

/* ruxc_receiver.c */
int ruxc_class_register(void);
void ruxc_class_unregister(void);
int ruxc_receiver_new(struct ruxc_dev *xd);
void ruxc_receiver_begin(struct ruxc_receiver *rx);
void ruxc_receiver_update(struct ruxc_receiver *rx,
			  const struct ruxc_receiver_status *status);
void ruxc_receiver_heard(struct ruxc_receiver *rx);
void ruxc_receiver_set_channel(struct ruxc_receiver *rx, u8 channel);
void ruxc_receiver_set_pairing(struct ruxc_receiver *rx, u64 until);
int ruxc_receiver_take_pairing(struct ruxc_receiver *rx);
struct device *ruxc_receiver_device(struct ruxc_receiver *rx);
void ruxc_receiver_close(struct ruxc_receiver *rx);
void ruxc_receiver_free(struct ruxc_receiver *rx);

/* ruxc_controller.c */
void ruxc_controller_add(struct ruxc_dev *xd, struct ruxc_client *c,
			 bool paired);
void ruxc_controller_update(struct ruxc_controller *ctl,
			    const struct ruxc_controller_status *status);
struct device *ruxc_controller_parent(struct ruxc_client *c);
void ruxc_controller_set_serial(struct ruxc_controller *ctl,
				const u8 *serial, size_t len);
void ruxc_controller_take_rumble(struct ruxc_controller *ctl,
				 struct ruxc_gp_rumble_files *files);
bool ruxc_controller_chatpad(struct ruxc_controller *ctl);
bool ruxc_controller_take_disconnect(struct ruxc_controller *ctl);
void ruxc_controller_remove(struct ruxc_client *c);

/* ruxc_main.c */
bool ruxc_gone(struct ruxc_dev *xd);
int ruxc_rr(struct ruxc_dev *xd, u32 addr, u32 *val);
int ruxc_wr(struct ruxc_dev *xd, u32 addr, u32 val);
int ruxc_rmw(struct ruxc_dev *xd, u32 addr, u32 clear, u32 set);
int ruxc_mcu(struct ruxc_dev *xd, u8 cmd, const void *payload, size_t len);
int ruxc_mcu_once(struct ruxc_dev *xd, u8 cmd, const void *payload,
		  size_t len);
int ruxc_send_wlan(struct ruxc_dev *xd, const void *payload, size_t len);
bool ruxc_may_wake(struct ruxc_dev *xd);
bool ruxc_test_auth_fail(void);
unsigned int ruxc_idle_minutes(void);
int ruxc_send_cmd0(struct ruxc_dev *xd, const void *payload, size_t len);
void ruxc_out_wipe(struct ruxc_dev *xd);

/* ruxc_radio.c */
#define RUXC_LED_BLINK		0
#define RUXC_LED_ON		1
#define RUXC_LED_OFF		2

int ruxc_radio_init(struct ruxc_dev *xd, int channel, const u8 *address);
int ruxc_radio_check(struct ruxc_dev *xd);
int ruxc_radio_quiesce(struct ruxc_dev *xd);
int ruxc_arm_wake(struct ruxc_dev *xd);
int ruxc_beacon_count(struct ruxc_dev *xd, const char *when, u32 *beacons);
int ruxc_set_pairing(struct ruxc_dev *xd, bool on);
int ruxc_set_led(struct ruxc_dev *xd, u32 mode);
int ruxc_burst(struct ruxc_dev *xd, u32 offset, const void *data, size_t len);
int ruxc_burst_secret(struct ruxc_dev *xd, u32 offset, const void *data,
		      size_t len);
int ruxc_ms_cmd(struct ruxc_dev *xd, u32 sub, const void *data, size_t len);

/* ruxc_client.c */
int ruxc_session_init(struct ruxc_dev *xd);
void ruxc_session_free(struct ruxc_dev *xd);
void ruxc_session_start(struct ruxc_dev *xd, int test_events, int test_gip,
			const char *test_pads, unsigned int test_busy);
void ruxc_channel_kick(struct ruxc_dev *xd);
void ruxc_disconnect_kick(struct ruxc_dev *xd);
void ruxc_chatpads_kick(struct ruxc_dev *xd);
void ruxc_idle_kick(struct ruxc_dev *xd);
void ruxc_session_stop(struct ruxc_dev *xd);
void ruxc_session_cleanup(struct ruxc_dev *xd);
void ruxc_rx_message(struct ruxc_dev *xd, const u8 *msg, size_t len);
void ruxc_session_going(struct ruxc_dev *xd, enum ruxc_going going);
void ruxc_session_stay(struct ruxc_dev *xd);
void ruxc_sound_kick(struct ruxc_dev *xd);
void ruxc_test_sound(struct ruxc_dev *xd, u8 wcid, const u8 *addr,
		     const u8 *gip, size_t len);

/* ruxc_input.c */
void ruxc_pad_add(struct ruxc_dev *xd, struct ruxc_client *c,
		  const struct ruxc_controls *k);
void ruxc_pad_release(struct ruxc_client *c);
void ruxc_pad_input(struct ruxc_client *c, u8 cmd, const u8 *data,
		    size_t len);
bool ruxc_pad_used(struct ruxc_client *c);
void ruxc_pad_remove(struct ruxc_dev *xd, struct ruxc_client *c);
int ruxc_pad_rumble_stop(struct ruxc_client *c, bool only_running);
void ruxc_rumble_work(struct work_struct *work);
void ruxc_rumble_kick(struct ruxc_dev *xd);
void ruxc_ff_start(struct ruxc_dev *xd);
void ruxc_ff_stop(struct ruxc_dev *xd);

/* ruxc_battery.c */
void ruxc_battery_add(struct ruxc_dev *xd, struct ruxc_client *c);
void ruxc_battery_status(struct ruxc_client *c, const u8 *data, size_t len);
void ruxc_battery_remove(struct ruxc_dev *xd, struct ruxc_client *c);

/* ruxc_light.c */
void ruxc_light_add(struct ruxc_dev *xd, struct ruxc_client *c);
void ruxc_light_remove(struct ruxc_dev *xd, struct ruxc_client *c);
void ruxc_light_work(struct work_struct *work);
void ruxc_light_kick(struct ruxc_dev *xd);
void ruxc_light_start(struct ruxc_dev *xd);
void ruxc_light_stop(struct ruxc_dev *xd);

/* ruxc_chatpad.c */
bool ruxc_chatpad_add(struct ruxc_client *c, u8 id,
		      const struct ruxc_gip_id *dev, const u8 *identify,
		      size_t len);
bool ruxc_chatpad_is(const struct ruxc_client *c, u8 id);
enum ruxc_gip_start ruxc_chatpad_start(struct ruxc_client *c, u8 id);
void ruxc_chatpad_input(struct ruxc_client *c, u8 id, u8 cmd, const u8 *data,
			size_t len);
void ruxc_chatpad_stop(struct ruxc_client *c);
void ruxc_chatpad_remove(struct ruxc_client *c);

/* ruxc_sound.c */
void ruxc_sound_add(struct ruxc_client *c, const struct ruxc_headset *h);
u64 ruxc_sound_again(struct ruxc_client *c, const struct ruxc_headset *h,
		     u64 now_ms);
void ruxc_sound_remove(struct ruxc_client *c);
void ruxc_sound_volume(struct ruxc_client *c,
		       const struct ruxc_hs_volume *v);
void ruxc_sound_microphone(struct ruxc_client *c, const u8 *data, size_t len);
bool ruxc_sound_used(struct ruxc_client *c);
void ruxc_sound_take_want(struct ruxc_client *c, struct ruxc_hs_want *want);
bool ruxc_sound_receive(struct ruxc_dev *xd, u8 wcid, bool protected,
			const u8 *body, size_t len);

#endif /* RUXC_H */
