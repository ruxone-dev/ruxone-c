// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Gamepad reports, rumble, battery and Guide light, as xone's
 * driver/gamepad.c: one input layout for every gamepad (buttons, triggers
 * 0..1023, sticks with the Y axes inverted by a bitwise NOT), the Share
 * byte when the identify reply lists its interface, the Guide button as a
 * virtual key, and a rumble packet with levels 0..100, at most one per 10
 * ms. The Elite paddles and profile follow xone, mainline xpad and the
 * xbox_gip patches; no Elite has been run with this driver. Battery kind
 * and level follow xone (bus/protocol.c, driver/common.c), the charge bits
 * the xbox_gip patches; no controller was seen charging. See NOTICE.md.
 */
#include <linux/array_size.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/input-event-codes.h>
#include <linux/minmax.h>
#include <linux/power_supply.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_driver.h"
#include "ruxc_gamepad.h"

#define IDENTIFY_HEADER		16	/* before the offset table */
#define IDENTIFY_CLASSES	10	/* offsets in the table */
#define IDENTIFY_INTERFACES	12
#define IDENTIFY_HID		14
#define HID_DESCRIPTOR_LEN	9	/* struct hid_descriptor, one class */
#define GUID_LEN		16

#define INPUT_PREFIX		14
#define SHARE_FROM_END		18
#define DLI_LEN			8

#define VENDOR_MICROSOFT	0x045e
#define PRODUCT_ELITE		0x02e3
#define PRODUCT_ELITE_2		0x0b00
#define PRODUCT_ADAPTIVE	0x0b0a
#define VKEY_GUIDE		0x5b
#define RUMBLE_MAX		100	/* xone GIP_GP_RUMBLE_MAX */
#define TRIGGER_MAX		1023	/* pulled all the way */

/* ecddd2fe-d387-4294-bd96-1a712e3dc77d and 87f2e56b-c3bb-49b1-8265-fffff37799ee */
static const u8 guid_share[GUID_LEN] = {
	0xfe, 0xd2, 0xdd, 0xec, 0x87, 0xd3, 0x94, 0x42,
	0xbd, 0x96, 0x1a, 0x71, 0x2e, 0x3d, 0xc7, 0x7d,
};

static const u8 guid_dli[GUID_LEN] = {
	0x6b, 0xe5, 0xf2, 0x87, 0xbb, 0xc3, 0xb1, 0x49,
	0x82, 0x65, 0xff, 0xff, 0xf3, 0x77, 0x99, 0xee,
};

const u16 ruxc_gp_keys[RUXC_GP_KEYS] = {
	BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
	BTN_TL, BTN_TR, BTN_THUMBL, BTN_THUMBR,
	KEY_RECORD,
	BTN_GRIPL, BTN_GRIPR, BTN_GRIPL2, BTN_GRIPR2,
};

#define STICK(c)	{ c, -32768, 32767, 16, 128 }
#define TRIGGER(c)	{ c, 0, TRIGGER_MAX, 0, 0 }
#define HAT(c)		{ c, -1, 1, 0, 0 }

const struct ruxc_gp_axis ruxc_gp_axes[RUXC_GP_AXES] = {
	STICK(ABS_X), STICK(ABS_RX), STICK(ABS_Y), STICK(ABS_RY),
	TRIGGER(ABS_Z), TRIGGER(ABS_RZ), HAT(ABS_HAT0X), HAT(ABS_HAT0Y),
	{ ABS_PROFILE, 0, 3, 0, 0 },	/* maximum per model */
};

enum { AX_X, AX_RX, AX_Y, AX_RY, AX_Z, AX_RZ, AX_HX, AX_HY };

/* Report bit -> ruxc_gp_keys[] index (xone gip_gamepad_op_input). */
static const u8 button_bits[][2] = {
	{ 2, 1 }, { 3, 2 }, { 4, 3 }, { 5, 4 }, { 6, 5 }, { 7, 6 },
	{ 12, 7 }, { 13, 8 }, { 14, 9 }, { 15, 10 },
};

#define DPAD_UP		8
#define DPAD_DOWN	9
#define DPAD_LEFT	10
#define DPAD_RIGHT	11

static const u8 *identify_list(const u8 *id, size_t len, int field,
			       size_t *rest)
{
	const u8 *t = id + IDENTIFY_HEADER;
	size_t tlen = len - IDENTIFY_HEADER;
	u16 off = get_unaligned_le16(t + field);

	if (!off || off >= tlen)
		return NULL;
	*rest = tlen - off;
	return t + off;
}

/*
 * The first class listed that is known or, with @want, whether that one is
 * listed. Damage after it does not matter.
 */
static enum ruxc_gp_class identify_class(const u8 *identify, size_t len,
					 enum ruxc_gp_class want)
{
	enum ruxc_gp_class class;
	size_t rest, n;
	const u8 *p;
	int count;

	if (len < IDENTIFY_HEADER + 16)
		return RUXC_GP_CLASS_OTHER;
	p = identify_list(identify, len, IDENTIFY_CLASSES, &rest);
	if (!p)
		return RUXC_GP_CLASS_OTHER;
	count = p[0];
	p++;
	rest--;
	while (count-- && rest >= 2) {
		n = get_unaligned_le16(p);
		if (!n || n > rest - 2)
			break;
		class = ruxc_gip_class_of_type(p + 2, n);
		if (class != RUXC_GP_CLASS_OTHER && (!want || class == want))
			return class;
		p += 2 + n;
		rest -= 2 + n;
	}
	return RUXC_GP_CLASS_OTHER;
}

/**
 * ruxc_gp_class() - what a device is
 * @identify: reassembled identify payload
 * @len: its length
 *
 * Return: the first of its classes known here, or RUXC_GP_CLASS_OTHER.
 */
enum ruxc_gp_class ruxc_gp_class(const u8 *identify, size_t len)
{
	return identify_class(identify, len, RUXC_GP_CLASS_OTHER);
}

/* For messages. */
const char *ruxc_gp_class_name(enum ruxc_gp_class class)
{
	switch (class) {
	case RUXC_GP_CLASS_GAMEPAD:
		return "gamepad";
	case RUXC_GP_CLASS_HEADSET:
		return "headset";
	case RUXC_GP_CLASS_CHATPAD:
		return "Chatpad";
	case RUXC_GP_CLASS_STRATOCASTER:
	case RUXC_GP_CLASS_JAGUAR:
		return "guitar";
	case RUXC_GP_CLASS_DRUMS:
		return "drum kit";
	case RUXC_GP_CLASS_ARCADE_STICK:
		return "arcade stick";
	case RUXC_GP_CLASS_WHEEL:
	case RUXC_GP_CLASS_TRUEFORCE:
		return "racing wheel";
	default:
		return "unknown device class";
	}
}

/**
 * ruxc_gp_identify() - what a reassembled identify reply says
 * @identify: identify payload
 * @len: its length
 * @f: Share and DLI interfaces, set here (other features cleared)
 *
 * Return: true when one of its classes is the gamepad class (xone binds
 * its gamepad driver by that name).
 */
bool ruxc_gp_identify(const u8 *identify, size_t len,
		      struct ruxc_gp_features *f)
{
	const u8 *p;
	size_t rest;
	int count, i;

	memset(f, 0, sizeof(*f));
	if (len < IDENTIFY_HEADER + 16)
		return false;

	p = identify_list(identify, len, IDENTIFY_INTERFACES, &rest);
	if (p) {
		count = p[0];
		if (1 + (size_t)count * GUID_LEN <= rest) {
			for (i = 0; i < count; i++) {
				const u8 *g = p + 1 + i * GUID_LEN;

				f->share |= !memcmp(g, guid_share, GUID_LEN);
				f->dli |= !memcmp(g, guid_dli, GUID_LEN);
			}
		}
	}

	return identify_class(identify, len, RUXC_GP_CLASS_GAMEPAD) ==
	       RUXC_GP_CLASS_GAMEPAD;
}

/**
 * ruxc_gp_for_device() - add what only the announce tells
 * @f: features from the identify reply
 * @vendor: announced vendor
 * @product: announced product
 * @version: firmware major << 8 | minor
 */
void ruxc_gp_for_device(struct ruxc_gp_features *f, u16 vendor,
			u16 product, u16 version)
{
	if (vendor != VENDOR_MICROSOFT)
		return;
	switch (product) {
	case PRODUCT_ELITE:
		f->paddles = RUXC_GP_PADDLES_ELITE;
		f->share = false;	/* listed, but no button (xbox_gip) */
		break;
	case PRODUCT_ELITE_2:
		if (version < 0x0500)
			f->paddles = RUXC_GP_PADDLES_ELITE2_OLD;
		else if (version <= 0x050a)
			f->paddles = RUXC_GP_PADDLES_ELITE2_5;
		else
			f->paddles = RUXC_GP_PADDLES_ELITE2_RAW;
		break;
	case PRODUCT_ADAPTIVE:
		f->adaptive = true;
		break;
	default:
		break;
	}
}

bool ruxc_gp_has_key(const struct ruxc_gp_features *f, int index)
{
	if (index == RUXC_GP_KEY_SHARE)
		return f->share;
	if (index >= RUXC_GP_KEY_PADDLE)
		return f->paddles != RUXC_GP_PADDLES_NONE;
	return index >= 0 && index < RUXC_GP_KEY_SHARE;
}

/* Highest ABS_PROFILE value, 0 when the pad reports no profile. */
s32 ruxc_gp_profile_max(const struct ruxc_gp_features *f)
{
	if (f->paddles == RUXC_GP_PADDLES_ELITE)
		return 1;
	if (f->paddles != RUXC_GP_PADDLES_NONE || f->adaptive)
		return 3;
	return 0;
}

bool ruxc_gp_has_axis(const struct ruxc_gp_features *f, int index)
{
	if (index == RUXC_GP_AXIS_PROFILE)
		return ruxc_gp_profile_max(f) > 0;
	return index >= 0 && index < RUXC_GP_AXIS_PROFILE;
}

static void set_key(struct ruxc_gp_state *st, int index, bool down)
{
	if (down)
		st->keys |= BIT(index);
	else
		st->keys &= ~BIT(index);
}

static void set_profile(const struct ruxc_gp_features *f,
			struct ruxc_gp_state *st, int value)
{
	s32 max = ruxc_gp_profile_max(f);

	if (max)
		st->abs[RUXC_GP_AXIS_PROFILE] = min_t(s32, value, max);
}

/* Paddles in the order upper left, upper right, lower left, lower right. */
static void set_paddles(struct ruxc_gp_state *st, bool ul, bool ur, bool ll,
			bool lr)
{
	set_key(st, RUXC_GP_KEY_PADDLE, ul);
	set_key(st, RUXC_GP_KEY_PADDLE + 1, ur);
	set_key(st, RUXC_GP_KEY_PADDLE + 2, ll);
	set_key(st, RUXC_GP_KEY_PADDLE + 3, lr);
}

/* In a stored profile (not 0) the pad maps the paddles itself (xpad). */
static void elite2(const struct ruxc_gp_features *f,
		   struct ruxc_gp_state *st, u8 bits, u8 profile)
{
	bool raw = !(profile & 3);

	set_paddles(st, raw && (bits & 4), raw && (bits & 1),
		    raw && (bits & 8), raw && (bits & 2));
	set_profile(f, st, profile & 3);
}

static void input_extras(const struct ruxc_gp_features *f,
			 struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	bool raw;

	switch (f->paddles) {
	case RUXC_GP_PADDLES_ELITE:
		if (len <= 28)
			break;
		/* Mapped (0) and raw (14) buttons differ while remapped. */
		raw = !memcmp(p, p + 14, 2);
		set_paddles(st, raw && (p[28] & 1), raw && (p[28] & 2),
			    raw && (p[28] & 4), raw && (p[28] & 8));
		set_profile(f, st, p[28] >> 4);
		break;
	case RUXC_GP_PADDLES_ELITE2_OLD:
		if (len > 14)
			elite2(f, st, p[14], len > 15 ? p[15] : 0);
		break;
	case RUXC_GP_PADDLES_ELITE2_5:
		if (len > 18)
			elite2(f, st, p[18], len > 19 ? p[19] : 0);
		break;
	default:
		if (f->adaptive && len > 30)
			set_profile(f, st, p[30] & 3);
		break;
	}
}

/**
 * ruxc_gp_input() - decode an input report (command 0x20)
 * @f: the pad's features
 * @st: state, updated
 * @p: payload
 * @len: its length
 *
 * Return: 0, or -EINVAL for a report too short for its layout (the state
 * is then unchanged).
 */
int ruxc_gp_input(const struct ruxc_gp_features *f,
		  struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	size_t share_from_end = SHARE_FROM_END + (f->dli ? DLI_LEN : 0);
	u16 b;
	int i;

	if (len < INPUT_PREFIX || (f->share && len < share_from_end))
		return -EINVAL;
	if (f->share)
		set_key(st, RUXC_GP_KEY_SHARE, p[len - share_from_end]);

	b = get_unaligned_le16(p);
	for (i = 0; i < ARRAY_SIZE(button_bits); i++)
		set_key(st, button_bits[i][1], b & BIT(button_bits[i][0]));
	st->abs[AX_Z] = get_unaligned_le16(p + 2);
	st->abs[AX_RZ] = get_unaligned_le16(p + 4);
	st->abs[AX_X] = (s16)get_unaligned_le16(p + 6);
	st->abs[AX_Y] = ~(s16)get_unaligned_le16(p + 8);
	st->abs[AX_RX] = (s16)get_unaligned_le16(p + 10);
	st->abs[AX_RY] = ~(s16)get_unaligned_le16(p + 12);
	st->abs[AX_HX] = !!(b & BIT(DPAD_RIGHT)) - !!(b & BIT(DPAD_LEFT));
	st->abs[AX_HY] = !!(b & BIT(DPAD_DOWN)) - !!(b & BIT(DPAD_UP));
	input_extras(f, st, p, len);
	return 0;
}

/**
 * ruxc_gp_raw_report() - decode an Elite Series 2 raw report (0x0c)
 * @f: the pad's features
 * @st: state, updated
 * @p: payload
 * @len: its length
 *
 * Nothing for other pads. Return: 0, or -EINVAL when too short.
 */
int ruxc_gp_raw_report(const struct ruxc_gp_features *f,
		       struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	if (f->paddles != RUXC_GP_PADDLES_ELITE2_RAW)
		return 0;
	if (len < 16)
		return -EINVAL;
	elite2(f, st, p[14], p[15]);
	return 0;
}

/**
 * ruxc_gp_virtual_key() - the Guide button (command 0x07, [down, key])
 * @st: state, updated
 * @p: payload
 * @len: its length
 *
 * Return: 0, or -EINVAL for another length or key.
 */
int ruxc_gp_virtual_key(struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	if (len != 2 || p[1] != VKEY_GUIDE)
		return -EINVAL;
	set_key(st, 0, p[0]);
	return 0;
}

/* An FF_RUMBLE magnitude as xone scales it: 0..0xffff to 0..100. */
u8 ruxc_gp_rumble_level(u32 magnitude)
{
	return min_t(u32, magnitude, 0xffff) * RUMBLE_MAX / 0xffff;
}

/* Rumble payload: all four motors and xone's timing bytes. */
void ruxc_gp_rumble_payload(u8 *out, const struct ruxc_gp_motors *m)
{
	static const u8 tmpl[RUXC_GP_RUMBLE_LEN] = {
		0x00, 0x0f, 0, 0, 0, 0, 0xff, 0x00, 0xeb,
	};

	memcpy(out, tmpl, sizeof(tmpl));
	out[2] = min_t(u8, m->left_trigger, RUMBLE_MAX);
	out[3] = min_t(u8, m->right_trigger, RUMBLE_MAX);
	out[4] = min_t(u8, m->left, RUMBLE_MAX);
	out[5] = min_t(u8, m->right, RUMBLE_MAX);
}

static bool ruxc_gp_motors_equal(const struct ruxc_gp_motors *a,
				 const struct ruxc_gp_motors *b)
{
	return a->left == b->left && a->right == b->right &&
	       a->left_trigger == b->left_trigger &&
	       a->right_trigger == b->right_trigger;
}

/* The strength never silences a rumble, unless it is 0 %. */
static u8 ruxc_gp_scaled(u8 level, u8 strength)
{
	return DIV_ROUND_UP(level * min_t(u8, strength, 100), 100);
}

/* A trigger motor plays @level as far as its trigger is pulled. */
static u8 ruxc_gp_trigger_level(u8 level, s32 pulled)
{
	return level * clamp(pulled, 0, TRIGGER_MAX) / TRIGGER_MAX;
}

/*
 * Whether a trigger motor running at @sent is worth a packet because its
 * trigger moved and it should run at @next, with the main motors at @level:
 * always to stop it, otherwise only for a change that can be felt. A trigger
 * moves all the time and every packet takes air time. The step is at least
 * 2, so that a trembling trigger does not switch it on and off.
 */
static bool ruxc_gp_trigger_moved(u8 level, u8 sent, u8 next)
{
	return (!next && sent) || abs(sent - next) >= clamp(level / 4, 2, 10);
}

/* Somebody asks anew. What the pad has stays unknown after a failure. */
static void ruxc_gp_rumble_try_again(struct ruxc_gp_rumble *t)
{
	t->failures = min(t->failures, 1);
}

/* A game asks for these magnitudes. Ends the main motor test. */
void ruxc_gp_rumble_request(struct ruxc_gp_rumble *t, u16 strong, u16 weak)
{
	t->left = ruxc_gp_rumble_level(strong);
	t->right = ruxc_gp_rumble_level(weak);
	t->test_until = 0;
	ruxc_gp_rumble_try_again(t);
}

/**
 * ruxc_gp_rumble_tests() - start the tests that the files ask for
 * @t: rumble of the pad
 * @files: its files
 * @now_ns: current time
 *
 * The main motor test replaces a game's rumble until the game changes it. A
 * trigger motor test at 0 and 0 ends the one before.
 */
void ruxc_gp_rumble_tests(struct ruxc_gp_rumble *t,
			  const struct ruxc_gp_rumble_files *files,
			  u64 now_ns)
{
	if (files->test) {
		t->left = 0;
		t->right = 0;
		t->test_until = now_ns + RUXC_GP_TEST_MS * NSEC_PER_MSEC;
		ruxc_gp_rumble_try_again(t);
	}
	if (files->triggers) {
		t->left_trigger = files->left;
		t->right_trigger = files->right;
		t->triggers_until = files->left || files->right ?
				    now_ns + (u64)files->ms * NSEC_PER_MSEC : 0;
		ruxc_gp_rumble_try_again(t);
	}
}

static void ruxc_gp_rumble_wanted(const struct ruxc_gp_rumble *t,
				  const struct ruxc_gp_rumble_files *files,
				  const s32 *pulled,
				  struct ruxc_gp_motors *m)
{
	const struct ruxc_gp_motors *sent = &t->sent;
	u8 level;

	memset(m, 0, sizeof(*m));
	if (t->test_until) {
		m->left = RUXC_GP_TEST_LEVEL;
		m->right = RUXC_GP_TEST_LEVEL;
	} else {
		m->left = ruxc_gp_scaled(t->left, files->strength);
		m->right = ruxc_gp_scaled(t->right, files->strength);
	}
	if (t->triggers_until) {
		m->left_trigger = t->left_trigger;
		m->right_trigger = t->right_trigger;
		return;
	}
	if (!files->follow)
		return;

	level = max(m->left, m->right);
	m->left_trigger = ruxc_gp_trigger_level(level, pulled[0]);
	m->right_trigger = ruxc_gp_trigger_level(level, pulled[1]);
	if (m->left == sent->left && m->right == sent->right &&
	    !ruxc_gp_trigger_moved(level, sent->left_trigger,
				   m->left_trigger) &&
	    !ruxc_gp_trigger_moved(level, sent->right_trigger,
				   m->right_trigger))
		*m = *sent;
}

/**
 * ruxc_gp_rumble_poll() - what to do now
 * @t: rumble of the pad
 * @files: its settings
 * @pulled: how far the left and the right trigger are pulled, 0..1023
 * @now_ns: current time
 * @wait_ns: set on true: 0 to send @motors now, otherwise when to ask again
 * @motors: set on true with @wait_ns 0
 *
 * One packet sets all four motors; requests within 10 ms after the end of
 * the last attempt replace each other. A failed one is tried again until it
 * works, since it may be the one that stops the motors; after three times in a
 * row for the same levels only once a second.
 *
 * Return: false when there is nothing to do until something changes.
 */
bool ruxc_gp_rumble_poll(struct ruxc_gp_rumble *t,
			 const struct ruxc_gp_rumble_files *files,
			 const s32 *pulled, u64 now_ns, u64 *wait_ns,
			 struct ruxc_gp_motors *motors)
{
	u64 end = U64_MAX;

	if (now_ns >= t->test_until)
		t->test_until = 0;
	if (now_ns >= t->triggers_until)
		t->triggers_until = 0;

	ruxc_gp_rumble_wanted(t, files, pulled, motors);
	if (t->failures >= RUXC_GP_RUMBLE_TRIES &&
	    ruxc_gp_motors_equal(motors, &t->tried)) {
		end = t->tried_ns + RUXC_GP_RUMBLE_RETRY_NS;
		if (end <= now_ns) {
			*wait_ns = 0;
			return true;
		}
	} else if (t->failures || !ruxc_gp_motors_equal(motors, &t->sent)) {
		*wait_ns = ruxc_gp_rumble_gap(t, now_ns);
		return true;
	}

	/* The end of a test changes the levels, also before the retry. */
	if (t->test_until)
		end = min(end, t->test_until);
	if (t->triggers_until)
		end = min(end, t->triggers_until);
	if (end == U64_MAX)
		return false;
	*wait_ns = end - now_ns;
	return true;
}

/*
 * An attempt to send @motors ended at @now_ns; @reached: the receiver took
 * them. After a failed one the pad may have these or the ones before.
 */
void ruxc_gp_rumble_sent(struct ruxc_gp_rumble *t,
			 const struct ruxc_gp_motors *motors, bool reached,
			 u64 now_ns)
{
	if (reached) {
		t->sent = *motors;
		t->failures = 0;
	} else if (t->failures && ruxc_gp_motors_equal(motors, &t->tried)) {
		t->failures = min(t->failures + 1, RUXC_GP_RUMBLE_TRIES);
	} else {
		t->failures = 1;
	}
	t->tried = *motors;
	t->tried_ns = now_ns;
	t->any = true;
}

/* Nobody wants rumble any more. */
void ruxc_gp_rumble_clear(struct ruxc_gp_rumble *t)
{
	t->left = 0;
	t->right = 0;
	t->test_until = 0;
	t->triggers_until = 0;
}

/*
 * Nanoseconds to wait before the next rumble packet: 10 ms after the end of
 * the last attempt (taken after the send returned).
 */
u64 ruxc_gp_rumble_gap(const struct ruxc_gp_rumble *t, u64 now_ns)
{
	u64 elapsed = now_ns - t->tried_ns;

	if (!t->any || now_ns < t->tried_ns ||
	    elapsed >= RUXC_GP_RUMBLE_GAP_NS)
		return 0;
	return RUXC_GP_RUMBLE_GAP_NS - elapsed;
}

/*
 * Whether a motor may be running: the last packet ran one, or it failed and
 * the pad may still run an earlier level.
 */
bool ruxc_gp_rumble_running(const struct ruxc_gp_rumble *t)
{
	static const struct ruxc_gp_motors off;

	return t->failures || !ruxc_gp_motors_equal(&t->sent, &off);
}

#define STATUS_LEN		4	/* longer ones start the same */
#define STATUS_CONNECTED	0x80

/* Nothing known (yet). */
const struct ruxc_gp_battery ruxc_gp_battery_unknown = {
	.kind = RUXC_GP_BATTERY_UNKNOWN,
	.status = POWER_SUPPLY_STATUS_UNKNOWN,
	.level = POWER_SUPPLY_CAPACITY_LEVEL_UNKNOWN,
	.health = POWER_SUPPLY_HEALTH_UNKNOWN,
	.present = true,
};

/**
 * ruxc_gp_battery() - the battery reading of a STATUS message
 * @b: reading, set on success
 * @p: payload; only its first byte is read
 * @len: its length
 *
 * First byte: bit 7 connected, bits 5-4 charge, 3-2 kind, 1-0 level. A
 * report without the connected bit, or of an unknown kind, carries no
 * reading: everything unknown.
 *
 * Return: 0, or -EINVAL for a payload too short to be a STATUS.
 */
int ruxc_gp_battery(struct ruxc_gp_battery *b, const u8 *p, size_t len)
{
	static const int levels[] = {
		POWER_SUPPLY_CAPACITY_LEVEL_LOW,
		POWER_SUPPLY_CAPACITY_LEVEL_NORMAL,
		POWER_SUPPLY_CAPACITY_LEVEL_HIGH,
		POWER_SUPPLY_CAPACITY_LEVEL_FULL,
	};

	if (len < STATUS_LEN)
		return -EINVAL;
	*b = ruxc_gp_battery_unknown;
	if (!(p[0] & STATUS_CONNECTED))
		return 0;

	switch (p[0] >> 2 & 3) {
	case 0:				/* no battery: USB power */
		b->kind = RUXC_GP_BATTERY_NONE;
		b->status = POWER_SUPPLY_STATUS_NOT_CHARGING;
		b->present = false;
		return 0;
	case 1:				/* standard (AA) */
		b->kind = RUXC_GP_BATTERY_STANDARD;
		break;
	case 2:
		b->kind = RUXC_GP_BATTERY_RECHARGEABLE;
		break;
	default:
		return 0;
	}

	b->level = levels[p[0] & 3];
	switch (p[0] >> 4 & 3) {
	case 0:
		b->status = POWER_SUPPLY_STATUS_DISCHARGING;
		b->health = POWER_SUPPLY_HEALTH_GOOD;
		break;
	case 1:
		b->status = POWER_SUPPLY_STATUS_CHARGING;
		b->health = POWER_SUPPLY_HEALTH_GOOD;
		break;
	case 2:				/* charge error */
		b->health = POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
		break;
	default:
		break;
	}
	return 0;
}

bool ruxc_gp_battery_equal(const struct ruxc_gp_battery *a,
			   const struct ruxc_gp_battery *b)
{
	return a->kind == b->kind && a->status == b->status &&
	       a->level == b->level && a->health == b->health && a->present == b->present;
}

#define LIGHT_TRIES		3	/* failed sends before giving up */

/* LED payload (xone gip_pkt_led): unknown 0, mode, brightness. */
void ruxc_gp_light_payload(u8 *out, struct ruxc_gp_light light)
{
	out[0] = 0;
	out[1] = light.mode;
	out[2] = light.brightness;
}

/* After the handshake, which set the light to its default. */
void ruxc_gp_light_init(struct ruxc_gp_light_timer *t)
{
	memset(t, 0, sizeof(*t));
	t->wanted.mode = RUXC_GP_LIGHT_SOLID;
	t->wanted.brightness = RUXC_GP_LIGHT_DEFAULT;
	t->sent = t->wanted;
	t->sent_ok = true;
}

/* Ask for @light; only the latest one matters. */
void ruxc_gp_light_request(struct ruxc_gp_light_timer *t,
			   struct ruxc_gp_light light)
{
	t->wanted = light;
	t->failures = 0;
}

/**
 * ruxc_gp_light_poll() - whether the wanted light has to be sent
 * @t: timer
 * @now_ns: current time
 * @wait_ns: set to how long to wait for the gap, 0 to send now
 *
 * LED triggers ask for changes at any rate; the gap limits the messages.
 *
 * Return: false if the pad has the wanted light, or sending it was given up.
 */
bool ruxc_gp_light_poll(const struct ruxc_gp_light_timer *t, u64 now_ns,
			u64 *wait_ns)
{
	u64 elapsed = now_ns - t->tried_ns;

	*wait_ns = 0;
	if ((t->sent_ok && t->wanted.mode == t->sent.mode &&
	     t->wanted.brightness == t->sent.brightness) ||
	    t->failures >= LIGHT_TRIES)
		return false;
	if (t->tried && now_ns >= t->tried_ns &&
	    elapsed < RUXC_GP_LIGHT_GAP_NS)
		*wait_ns = RUXC_GP_LIGHT_GAP_NS - elapsed;
	return true;
}

/*
 * A send of @light ended at @now_ns; @reached: it went out. After a failed
 * one the pad may have either light, so the next request is always sent.
 */
void ruxc_gp_light_sent(struct ruxc_gp_light_timer *t,
			struct ruxc_gp_light light, bool reached,
			u64 now_ns)
{
	t->tried = true;
	t->tried_ns = now_ns;
	t->sent_ok = reached;
	if (reached) {
		t->sent = light;
		t->failures = 0;
	} else {
		t->failures++;
	}
}

/* ---- Chatpad ---- */

/**
 * ruxc_gp_hid() - the HID descriptor in an identify reply
 * @identify: reassembled identify payload
 * @len: its length
 * @hid: set on success; points into @identify
 *
 * A length byte, the descriptor with one class descriptor, then the report
 * descriptor (xone driver/chatpad.c).
 *
 * Return: 0, or -EINVAL if there is none or it is not valid.
 */
int ruxc_gp_hid(const u8 *identify, size_t len, struct ruxc_gp_hid *hid)
{
	const u8 *p;
	size_t rest;

	if (len < IDENTIFY_HEADER + 16)
		return -EINVAL;
	p = identify_list(identify, len, IDENTIFY_HID, &rest);
	if (!p || p[0] > rest - 1 || p[0] <= HID_DESCRIPTOR_LEN)
		return -EINVAL;
	if (p[1] < HID_DESCRIPTOR_LEN || p[1 + 5] != 1)
		return -EINVAL;
	hid->country = p[1 + 4];
	hid->descriptor = p + 1 + HID_DESCRIPTOR_LEN;
	hid->len = p[0] - HID_DESCRIPTOR_LEN;
	return 0;
}

/**
 * ruxc_gp_keyboard_take() - whether a keyboard may be registered now
 * @k: those of this controller so far, zeroed at first
 * @now_ms: current time
 *
 * Return: true if so; it is counted then.
 */
bool ruxc_gp_keyboard_take(struct ruxc_gp_keyboards *k, u64 now_ms)
{
	u64 since = now_ms - k->last_ms;

	/* One that waits keeps asking, so its wait is no quiet time. */
	if (now_ms - k->asked_ms >= RUXC_GP_KEYBOARD_LONG_GAP_MS)
		k->recent = 0;
	k->asked_ms = now_ms;
	if (k->recent && since < (k->recent < RUXC_GP_KEYBOARDS_QUICK ?
				  RUXC_GP_KEYBOARD_GAP_MS :
				  RUXC_GP_KEYBOARD_LONG_GAP_MS))
		return false;
	if (k->recent < RUXC_GP_KEYBOARDS_QUICK)
		k->recent++;
	k->last_ms = now_ms;
	return true;
}
