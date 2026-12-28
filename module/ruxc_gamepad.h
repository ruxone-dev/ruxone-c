/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Gamepad input reports and rumble, without I/O: which controls a pad has
 * (from its identify reply and announce), what class of device it is, the
 * state an input report, an Elite Series 2 raw report or the Guide virtual
 * key leaves, the rumble packet and its rate limit, the battery reading of a
 * STATUS message, the Guide light with its rate limit, and the keyboard a
 * Chatpad describes. Covered by ruxc_kunit.c; the devices themselves are
 * ruxc_input.c, ruxc_battery.c, ruxc_light.c and ruxc_chatpad.c.
 */
#ifndef RUXC_GAMEPAD_H
#define RUXC_GAMEPAD_H

#include <linux/types.h>

#define RUXC_GP_CMD_VIRTUAL_KEY	0x07	/* internal: the Guide button */
#define RUXC_GP_CMD_RUMBLE		0x09
#define RUXC_GP_CMD_RAW_REPORT		0x0c	/* Elite Series 2, 5.11+ */
#define RUXC_GP_CMD_INPUT		0x20
#define RUXC_GP_CMD_RAW_REQUEST	0x4d	/* asks for raw reports */
#define RUXC_GP_RUMBLE_LEN		9
#define RUXC_GP_RUMBLE_GAP_NS		10000000ULL	/* 10 ms, as xone */
#define RUXC_GP_NAME			"Microsoft Xbox Controller"

enum ruxc_gp_paddles {
	RUXC_GP_PADDLES_NONE,
	RUXC_GP_PADDLES_ELITE,		/* Elite: byte 28 */
	RUXC_GP_PADDLES_ELITE2_OLD,	/* Elite 2 before 5.0: byte 14 */
	RUXC_GP_PADDLES_ELITE2_5,	/* Elite 2 5.0 to 5.10: byte 18 */
	RUXC_GP_PADDLES_ELITE2_RAW,	/* Elite 2 5.11+: raw reports */
};

struct ruxc_gp_features {
	bool share;			/* Share button byte */
	bool dli;			/* two u32 counters at the end */
	bool adaptive;			/* Adaptive Controller: profile */
	enum ruxc_gp_paddles paddles;
};

/* Controls in the order of ruxc_gp_keys[] and ruxc_gp_axes[]. */
#define RUXC_GP_KEYS		16	/* 11 buttons, Share, four paddles */
#define RUXC_GP_KEY_SHARE	11
#define RUXC_GP_KEY_PADDLE	12	/* four from here */
#define RUXC_GP_AXES		9
#define RUXC_GP_AXIS_TRIGGER	4	/* left, then right */
#define RUXC_GP_AXIS_PROFILE	8

struct ruxc_gp_axis {
	u16 code;
	s32 min, max, fuzz, flat;
};

extern const u16 ruxc_gp_keys[RUXC_GP_KEYS];
extern const struct ruxc_gp_axis ruxc_gp_axes[RUXC_GP_AXES];

/* What the pad holds: the kernel's view after the last report. */
struct ruxc_gp_state {
	u32 keys;			/* bit per ruxc_gp_keys[] index */
	s32 abs[RUXC_GP_AXES];
};

/*
 * What a device is, by the first class name in its identify reply that is
 * known here (the names xone and xbox_gip register drivers for).
 */
enum ruxc_gp_class {
	RUXC_GP_CLASS_OTHER,		/* none of these, or unreadable */
	RUXC_GP_CLASS_GAMEPAD,
	RUXC_GP_CLASS_HEADSET,
	RUXC_GP_CLASS_CHATPAD,
	RUXC_GP_CLASS_STRATOCASTER,	/* Mad Catz Rock Band 4 guitar */
	RUXC_GP_CLASS_JAGUAR,		/* PDP Rock Band 4 guitar */
	RUXC_GP_CLASS_DRUMS,		/* Mad Catz Rock Band 4 */
	RUXC_GP_CLASS_ARCADE_STICK,
	RUXC_GP_CLASS_WHEEL,
	RUXC_GP_CLASS_TRUEFORCE,	/* Logitech wheel, extended report */
};

enum ruxc_gp_class ruxc_gp_class(const u8 *identify, size_t len);
const char *ruxc_gp_class_name(enum ruxc_gp_class class);

bool ruxc_gp_identify(const u8 *identify, size_t len,
		      struct ruxc_gp_features *f);
void ruxc_gp_for_device(struct ruxc_gp_features *f, u16 vendor,
			u16 product, u16 version);
bool ruxc_gp_has_key(const struct ruxc_gp_features *f, int index);
bool ruxc_gp_has_axis(const struct ruxc_gp_features *f, int index);
s32 ruxc_gp_profile_max(const struct ruxc_gp_features *f);

int ruxc_gp_input(const struct ruxc_gp_features *f,
		  struct ruxc_gp_state *st, const u8 *p, size_t len);
int ruxc_gp_raw_report(const struct ruxc_gp_features *f,
		       struct ruxc_gp_state *st, const u8 *p, size_t len);
int ruxc_gp_virtual_key(struct ruxc_gp_state *st, const u8 *p, size_t len);

u8 ruxc_gp_rumble_level(u32 magnitude);

/* Levels of the four motors, 0..100 each. */
struct ruxc_gp_motors {
	u8 left, right;			/* strong and weak main motor */
	u8 left_trigger, right_trigger;
};

void ruxc_gp_rumble_payload(u8 *out, const struct ruxc_gp_motors *m);

#define RUXC_GP_TEST_LEVEL	50	/* both main motors (ruxone-us) */
#define RUXC_GP_TEST_MS	600
#define RUXC_GP_RUMBLE_TRIES	3	/* failed sends before slowing down */
#define RUXC_GP_RUMBLE_RETRY_NS	(1000 * NSEC_PER_MSEC)	/* then between two */

/* The rumble settings, and the tests asked for (ruxc_controller.c). */
struct ruxc_gp_rumble_files {
	u8 strength;			/* of a game's rumble, in percent */
	bool follow;			/* a game's rumble on the triggers too */
	bool test;			/* run the main motors for a moment */
	bool triggers;			/* run the trigger motors: */
	u8 left, right;
	u16 ms;
};

/* The rumble of one pad: what its game and the tests want, and what it has. */
struct ruxc_gp_rumble {
	u8 left, right;			/* the game's, at full strength */
	u64 test_until;			/* main motor test; 0: none */
	u64 triggers_until;		/* trigger motor test; 0: none */
	u8 left_trigger, right_trigger;
	struct ruxc_gp_motors sent;	/* the last levels that went out */
	struct ruxc_gp_motors tried;	/* of the last attempt */
	u64 tried_ns;			/* its end */
	bool any;			/* there was one */
	u8 failures;			/* in a row, for tried */
};

void ruxc_gp_rumble_request(struct ruxc_gp_rumble *t, u16 strong, u16 weak);
void ruxc_gp_rumble_tests(struct ruxc_gp_rumble *t,
			  const struct ruxc_gp_rumble_files *files,
			  u64 now_ns);
bool ruxc_gp_rumble_poll(struct ruxc_gp_rumble *t,
			 const struct ruxc_gp_rumble_files *files,
			 const s32 *pulled, u64 now_ns, u64 *wait_ns,
			 struct ruxc_gp_motors *motors);
void ruxc_gp_rumble_sent(struct ruxc_gp_rumble *t,
			 const struct ruxc_gp_motors *motors, bool reached,
			 u64 now_ns);
void ruxc_gp_rumble_clear(struct ruxc_gp_rumble *t);
u64 ruxc_gp_rumble_gap(const struct ruxc_gp_rumble *t, u64 now_ns);
bool ruxc_gp_rumble_running(const struct ruxc_gp_rumble *t);

enum ruxc_gp_battery_kind {
	RUXC_GP_BATTERY_UNKNOWN,
	RUXC_GP_BATTERY_NONE,		/* USB power */
	RUXC_GP_BATTERY_STANDARD,	/* AA cells */
	RUXC_GP_BATTERY_RECHARGEABLE,
};

/* A battery reading, in the values of linux/power_supply.h. */
struct ruxc_gp_battery {
	enum ruxc_gp_battery_kind kind;
	int status;			/* POWER_SUPPLY_STATUS_* */
	int level;			/* POWER_SUPPLY_CAPACITY_LEVEL_* */
	int health;			/* POWER_SUPPLY_HEALTH_* */
	bool present;			/* false: no battery (USB power) */
};

extern const struct ruxc_gp_battery ruxc_gp_battery_unknown;

int ruxc_gp_battery(struct ruxc_gp_battery *b, const u8 *p, size_t len);
bool ruxc_gp_battery_equal(const struct ruxc_gp_battery *a,
			   const struct ruxc_gp_battery *b);

/* Guide light modes (xone gip_led_mode). */
#define RUXC_GP_LIGHT_OFF		0x00
#define RUXC_GP_LIGHT_SOLID		0x01
#define RUXC_GP_LIGHT_FAST_BLINK	0x02
#define RUXC_GP_LIGHT_SLOW_BLINK	0x03
#define RUXC_GP_LIGHT_CHARGING_BLINK	0x04
#define RUXC_GP_LIGHT_RAMP		0x0d
#define RUXC_GP_LIGHT_MAX		47
#define RUXC_GP_LIGHT_DEFAULT		20	/* at connect, solid */
#define RUXC_GP_LIGHT_LEN		3
#define RUXC_GP_LIGHT_GAP_NS		50000000ULL	/* 50 ms */

struct ruxc_gp_light {
	u8 mode, brightness;
};

/* The wanted and the last sent light of one pad. */
struct ruxc_gp_light_timer {
	struct ruxc_gp_light wanted, sent;
	u64 tried_ns;			/* end of the last attempt */
	bool tried;
	u8 failures;			/* in a row, for wanted */
	bool sent_ok;			/* sent is what the pad has */
};

void ruxc_gp_light_payload(u8 *out, struct ruxc_gp_light light);
void ruxc_gp_light_init(struct ruxc_gp_light_timer *t);
void ruxc_gp_light_request(struct ruxc_gp_light_timer *t,
			   struct ruxc_gp_light light);
bool ruxc_gp_light_poll(const struct ruxc_gp_light_timer *t, u64 now_ns,
			u64 *wait_ns);
void ruxc_gp_light_sent(struct ruxc_gp_light_timer *t,
			struct ruxc_gp_light light, bool reached,
			u64 now_ns);

/* What a Chatpad's identify reply says about its keys. */
struct ruxc_gp_hid {
	u8 country;
	const u8 *descriptor;		/* HID report descriptor, in the reply */
	size_t len;			/* 1 to 246 */
};

int ruxc_gp_hid(const u8 *identify, size_t len, struct ruxc_gp_hid *hid);

/*
 * How often a keyboard may be registered per controller: it is slow and logs
 * lines, and a loose plug announces the Chatpad again and again.
 */
#define RUXC_GP_KEYBOARD_GAP_MS	1000
#define RUXC_GP_KEYBOARD_LONG_GAP_MS	60000	/* after the quick ones */
#define RUXC_GP_KEYBOARDS_QUICK	8	/* until nobody asks for a long gap */

struct ruxc_gp_keyboards {
	u64 last_ms;			/* registered */
	u64 asked_ms;			/* also in vain */
	u8 recent;			/* since the last long gap; 0: none */
};

bool ruxc_gp_keyboard_take(struct ruxc_gp_keyboards *k, u64 now_ms);

#endif /* RUXC_GAMEPAD_H */
