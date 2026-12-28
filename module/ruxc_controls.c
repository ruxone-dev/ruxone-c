// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Rock Band 4 instruments, arcade sticks and racing wheels: input
 * codes and report layouts. The instruments follow xone's
 * driver/madcatz_strat.c, pdp_jaguar.c and madcatz_glam.c, sticks and wheels
 * the xbox_gip v7 patches (gip-arcade-stick.c, gip-wheel.c), all through
 * ruxone. No such device was run with this driver. Wheels have no force
 * feedback, as in xbox_gip. See NOTICE.md.
 */
#include <linux/array_size.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/input-event-codes.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_controls.h"

#define HAPPY(n)	(BTN_TRIGGER_HAPPY1 + (n) - 1)

#define DPAD_AXES	2	/* first in every list */

/* Bits of the first two bytes, as in a gamepad's report. */
#define BIT_START	2
#define BIT_SELECT	3
#define BIT_DPAD_UP	8
#define BIT_DPAD_DOWN	9
#define BIT_DPAD_LEFT	10
#define BIT_DPAD_RIGHT	11

/* Upper frets green, red, yellow, blue, orange, then the lower ones. */
static const u16 guitar_keys[] = {
	BTN_MODE, BTN_START, BTN_SELECT,
	HAPPY(1), HAPPY(2), HAPPY(3), HAPPY(4), HAPPY(5),
	HAPPY(6), HAPPY(7), HAPPY(8), HAPPY(9), HAPPY(10),
};

/* In guitar_keys[]. */
#define IDX_UPPER	3
#define IDX_LOWER	8
#define FRETS		5

/*
 * The happy keys: two kick pedals; pads red, yellow, blue, green; cymbals
 * yellow, blue, green.
 */
static const u16 drum_keys[] = {
	BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
	HAPPY(1), HAPPY(2), HAPPY(3), HAPPY(4), HAPPY(5), HAPPY(6), HAPPY(7),
	HAPPY(8), HAPPY(9),
};

#define IDX_DRUMS	9	/* in drum_keys[]: the first pad */

/* The last two are there with at least seven and eight buttons. */
static const u16 stick_keys[] = {
	BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
	BTN_TL, BTN_TR, BTN_TR2, BTN_TL2,
};

#define STICK_BUTTONS	6	/* that every stick has */

/* The last two are there on some models. */
static const u16 wheel_keys[] = {
	BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
	BTN_TL, BTN_TR, BTN_THUMBL, BTN_THUMBR,
};

/* In both of these lists. */
#define IDX_START	1
#define IDX_SELECT	2
#define IDX_A		3
#define IDX_TL		7
#define IDX_TR		8
#define IDX_EXTRA	9

static_assert(ARRAY_SIZE(drum_keys) <= RUXC_GP_KEYS);

/* A stick's static configuration and a wheel's, and a wheel's state. */
#define STICK_CONFIG_LEN	4
#define STICK_MIN		6	/* shortest report */
#define WHEEL_CONFIG_LEN	11
#define WHEEL_STATE_LEN		17

/* Connected controls, byte 16 of the state. */
static const u8 pedal_bits[RUXC_PEDALS] = { BIT(7), BIT(6), BIT(5), BIT(4) };
static const u16 pedal_axes[RUXC_PEDALS] = {
	ABS_GAS, ABS_BRAKE, RUXC_ABS_CLUTCH, RUXC_ABS_HANDBRAKE,
};

#define VENDOR_THRUSTMASTER	0x044f
#define PRODUCT_T128X		0xb69c

/*
 * Requests without an answer before a stick is used as it is, and before the
 * log tells about a wheel.
 */
#define QUERY_ATTEMPTS		3
/*
 * Input reports without an answer until the request is repeated; a keep-alive
 * repeats it too. A stick reports only changes, a wheel all the time.
 */
#define STICK_REPORTS		10
#define WHEEL_REPORTS		50
#define CMD_STATIC_CONFIG	0x21	/* what a stick is asked for */

bool ruxc_is_instrument(enum ruxc_gp_class class)
{
	return class == RUXC_GP_CLASS_STRATOCASTER ||
	       class == RUXC_GP_CLASS_JAGUAR || class == RUXC_GP_CLASS_DRUMS;
}

static void add_axis(struct ruxc_controls *k, u16 code, s32 min, s32 max)
{
	k->axes[k->n_axes++] = (struct ruxc_gp_axis){
		.code = code, .min = min, .max = max,
	};
}

/* These keys and the D-pad, which every device has. */
static void controls_init(struct ruxc_controls *k, enum ruxc_gp_class class,
			  const u16 *keys, int n_keys)
{
	memset(k, 0, sizeof(*k));
	k->class = class;
	k->keys = keys;
	k->n_keys = n_keys;
	add_axis(k, ABS_HAT0X, -1, 1);
	add_axis(k, ABS_HAT0Y, -1, 1);
}

/**
 * ruxc_controls_instrument() - the controls of an instrument
 * @k: set here
 * @class: one for which ruxc_is_instrument() is true
 */
void ruxc_controls_instrument(struct ruxc_controls *k,
			      enum ruxc_gp_class class)
{
	if (class == RUXC_GP_CLASS_DRUMS) {
		controls_init(k, class, drum_keys, ARRAY_SIZE(drum_keys));
		return;
	}
	/* Pickup slider, whammy bar, tilt; the strum bar is the D-pad. */
	controls_init(k, class, guitar_keys, ARRAY_SIZE(guitar_keys));
	if (class == RUXC_GP_CLASS_STRATOCASTER)
		add_axis(k, ABS_X, 0, 64);
	add_axis(k, ABS_Y, 0, 255);
	add_axis(k, ABS_Z, 0, 255);
}

/*
 * A stick with @buttons and a lever of @bits; 0: a switched one, the D-pad
 * only.
 */
static void controls_stick(struct ruxc_controls *k, u8 buttons, u8 bits)
{
	int extra = clamp(buttons, STICK_BUTTONS, STICK_BUTTONS + 2) -
		    STICK_BUTTONS;

	controls_init(k, RUXC_GP_CLASS_ARCADE_STICK, stick_keys,
		      IDX_EXTRA + extra);
	if (!bits)
		return;
	k->centre = BIT(min(bits, 16) - 1);
	add_axis(k, ABS_X, -k->centre, k->centre - 1);
	add_axis(k, ABS_Y, -k->centre, k->centre - 1);
}

/* A wheel that said all. */
static void controls_wheel(struct ruxc_controls *k, const struct ruxc_query *q)
{
	int i;

	controls_init(k, q->class, wheel_keys,
		      q->model == RUXC_WHEEL_STANDARD ? IDX_EXTRA :
		      IDX_EXTRA + 2);
	k->model = q->model;
	k->centre = q->centre;
	memcpy(k->limits, q->limits, sizeof(k->limits));
	k->shifter = q->gears >= 0;

	add_axis(k, ABS_WHEEL, -k->centre, k->centre - 1);
	for (i = 0; i < RUXC_PEDALS; i++)
		if (k->limits[i])
			add_axis(k, pedal_axes[i], 0, k->limits[i]);
	if (k->shifter)
		add_axis(k, RUXC_ABS_SHIFTER, -1, q->gears);
}

static void put_key(struct ruxc_gp_state *st, int index, bool down)
{
	if (down)
		st->keys |= BIT(index);
	else
		st->keys &= ~BIT(index);
}

static void put_dpad(struct ruxc_gp_state *st, u16 b)
{
	st->abs[0] = !!(b & BIT(BIT_DPAD_RIGHT)) - !!(b & BIT(BIT_DPAD_LEFT));
	st->abs[1] = !!(b & BIT(BIT_DPAD_DOWN)) - !!(b & BIT(BIT_DPAD_UP));
}

/* The buttons and D-pad of a stick or wheel, then "previous" and "next". */
static void put_navigation(struct ruxc_gp_state *st, const u8 *p, int previous,
			   int next)
{
	u16 b = get_unaligned_le16(p);
	int i;

	put_key(st, IDX_START, b & BIT(BIT_START));
	put_key(st, IDX_SELECT, b & BIT(BIT_SELECT));
	for (i = 0; i < 4; i++)
		put_key(st, IDX_A + i, b & BIT(4 + i));
	put_key(st, previous, b & BIT(12));
	put_key(st, next, b & BIT(13));
	put_dpad(st, b);
}

static int guitar_input(const struct ruxc_controls *k,
			struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	/* Blue comes before yellow in the Jaguar's report. */
	static const u8 jaguar_frets[FRETS] = { 4, 5, 7, 6, 12 };
	bool jaguar = k->class == RUXC_GP_CLASS_JAGUAR;
	s32 *axis = st->abs + DPAD_AXES;
	bool upper, lower;
	u16 b;
	int i;

	if (len < (jaguar ? 4 : 7))
		return -EINVAL;
	b = get_unaligned_le16(p);
	put_key(st, IDX_START, b & BIT(BIT_START));
	put_key(st, IDX_SELECT, b & BIT(BIT_SELECT));
	put_dpad(st, b);
	for (i = 0; i < FRETS; i++) {
		if (jaguar) {
			/* One bit says that it is the lower row. */
			upper = b & BIT(jaguar_frets[i]);
			lower = upper && (b & BIT(14));
			upper = upper && !lower;
		} else {
			upper = p[5] & BIT(i);
			lower = p[6] & BIT(i);
		}
		put_key(st, IDX_UPPER + i, upper);
		put_key(st, IDX_LOWER + i, lower);
	}
	if (!jaguar)
		*axis++ = p[4];
	*axis++ = p[3];
	*axis = p[2];
	return 0;
}

static int drums_input(struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	/* Bits of BTN_A, B, X, Y and the pedals: X and Y are swapped. */
	static const u8 buttons[] = { 4, 5, 7, 6, 12, 13 };
	/*
	 * One nibble for each pad and cymbal; xone uses its lower three bits,
	 * any of them a hit.
	 */
	static const struct {
		u8 byte, shift;
	} hits[] = {
		{ 2, 4 }, { 2, 0 }, { 3, 4 }, { 3, 0 },
		{ 4, 4 }, { 4, 0 }, { 5, 4 },
	};
	u16 b;
	int i;

	if (len < 6)
		return -EINVAL;
	b = get_unaligned_le16(p);
	put_key(st, IDX_START, b & BIT(BIT_START));
	put_key(st, IDX_SELECT, b & BIT(BIT_SELECT));
	put_dpad(st, b);
	for (i = 0; i < ARRAY_SIZE(buttons); i++)
		put_key(st, IDX_A + i, b & BIT(buttons[i]));
	for (i = 0; i < ARRAY_SIZE(hits); i++)
		put_key(st, IDX_DRUMS + i, p[hits[i].byte] >> hits[i].shift & 7);
	return 0;
}

/* A reading of a lever or wheel, at most what the device said it sends. */
static s32 centred(const struct ruxc_controls *k, const u8 *p)
{
	return min((s32)get_unaligned_le16(p) - k->centre, k->centre - 1);
}

/* A report without byte 18 says nothing of the buttons beyond six. */
static int stick_input(const struct ruxc_controls *k,
		       struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	int i;

	if (len < STICK_MIN)
		return -EINVAL;
	/* "Previous" is the right one (xbox_gip). */
	put_navigation(st, p, IDX_TR, IDX_TL);
	if (k->centre) {
		st->abs[DPAD_AXES] = centred(k, p + 2);
		st->abs[DPAD_AXES + 1] = centred(k, p + 4);
	}
	for (i = IDX_EXTRA; i < k->n_keys && len >= RUXC_STICK_REPORT; i++)
		put_key(st, i, p[18] & BIT(STICK_BUTTONS + i - IDX_EXTRA));
	return 0;
}

static size_t wheel_state_len(enum ruxc_wheel_model model)
{
	return model == RUXC_WHEEL_TRUEFORCE ? WHEEL_STATE_LEN + 1 :
						WHEEL_STATE_LEN;
}

static int wheel_input(const struct ruxc_controls *k,
		       struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	s32 readings[RUXC_PEDALS];
	s32 *axis = st->abs + DPAD_AXES;
	u8 thumbs = 0, connected;
	int i;

	if (len < wheel_state_len(k->model))
		return -EINVAL;
	if (k->model == RUXC_WHEEL_T128X)
		thumbs = p[1] >> 6;
	else if (k->model == RUXC_WHEEL_TRUEFORCE)
		thumbs = p[WHEEL_STATE_LEN];
	for (i = IDX_EXTRA; i < k->n_keys; i++)
		put_key(st, i, thumbs & BIT(i - IDX_EXTRA));
	put_navigation(st, p, IDX_TL, IDX_TR);

	*axis++ = centred(k, p + 2);
	readings[RUXC_THROTTLE] = get_unaligned_le16(p + 4);
	readings[RUXC_BRAKE] = get_unaligned_le16(p + 6);
	readings[RUXC_CLUTCH] = get_unaligned_le16(p + 8);
	readings[RUXC_HANDBRAKE] = p[10];
	connected = p[16];
	if (k->model == RUXC_WHEEL_T128X)
		connected |= pedal_bits[RUXC_HANDBRAKE];
	/* One that was unplugged while pressed is released. */
	for (i = 0; i < RUXC_PEDALS; i++)
		if (k->limits[i])
			*axis++ = connected & pedal_bits[i] ?
				  min(readings[i], k->limits[i]) : 0;
	/* Gear: 0 is neutral, 0xff reverse. */
	if (k->shifter)
		*axis = clamp((s8)p[12], -1, k->axes[k->n_axes - 1].max);
	return 0;
}

/**
 * ruxc_controls_input() - decode an input report (command 0x20)
 * @k: the device's controls
 * @st: state, updated
 * @p: payload
 * @len: its length
 *
 * Return: 0, or -EINVAL for a report too short for its layout (the state
 * is then unchanged).
 */
int ruxc_controls_input(const struct ruxc_controls *k,
			struct ruxc_gp_state *st, const u8 *p, size_t len)
{
	switch (k->class) {
	case RUXC_GP_CLASS_STRATOCASTER:
	case RUXC_GP_CLASS_JAGUAR:
		return guitar_input(k, st, p, len);
	case RUXC_GP_CLASS_DRUMS:
		return drums_input(st, p, len);
	case RUXC_GP_CLASS_ARCADE_STICK:
		return stick_input(k, st, p, len);
	case RUXC_GP_CLASS_WHEEL:
	case RUXC_GP_CLASS_TRUEFORCE:
		return wheel_input(k, st, p, len);
	default:
		return -EINVAL;
	}
}

/* ---- asking a stick or wheel which controls it has ---- */

/**
 * ruxc_query_init() - start with a device that identified itself
 * @q: set here
 * @class: what it is; only sticks and wheels are asked
 * @vendor: announced vendor
 * @product: announced product
 */
void ruxc_query_init(struct ruxc_query *q, enum ruxc_gp_class class,
		     u16 vendor, u16 product)
{
	memset(q, 0, sizeof(*q));
	switch (class) {
	case RUXC_GP_CLASS_TRUEFORCE:
		q->model = RUXC_WHEEL_TRUEFORCE;
		/* Its shifter does not show in the first few (xbox_gip). */
		q->skip = 3;
		break;
	case RUXC_GP_CLASS_WHEEL:
		if (vendor == VENDOR_THRUSTMASTER && product == PRODUCT_T128X)
			q->model = RUXC_WHEEL_T128X;
		break;
	case RUXC_GP_CLASS_ARCADE_STICK:
		break;
	default:
		return;
	}
	q->class = class;
}

/**
 * ruxc_query_ask() - it is time to ask, or to ask again
 * @q: query
 * @request: RUXC_QUERY_MAX bytes, set for RUXC_QUERY_SEND
 * @len: length of the request
 * @silent: set to whether to log, once, that it did not answer
 * @k: set for RUXC_QUERY_ASSUME
 *
 * A stick that never answers is used as one with six buttons and a switched
 * lever. A wheel cannot be used without its ranges, so it is asked for as
 * long as it is there. Every call for a request counts as an attempt.
 *
 * Return: what to do.
 */
enum ruxc_query_step ruxc_query_ask(struct ruxc_query *q, u8 *request,
				    size_t *len, bool *silent,
				    struct ruxc_controls *k)
{
	*silent = false;
	if (!q->class || q->used)
		return RUXC_QUERY_NOTHING;
	*silent = q->attempts == QUERY_ATTEMPTS;
	if (q->class == RUXC_GP_CLASS_ARCADE_STICK) {
		if (*silent) {
			q->used = true;
			controls_stick(k, STICK_BUTTONS, 0);
			return RUXC_QUERY_ASSUME;
		}
		request[0] = CMD_STATIC_CONFIG;
		*len = 1;
	} else {
		/* Its configuration and its state. */
		memset(request, 0, RUXC_QUERY_MAX);
		*len = RUXC_QUERY_MAX;
	}
	if (q->attempts <= QUERY_ATTEMPTS)
		q->attempts++;
	q->reports = 0;
	return RUXC_QUERY_SEND;
}

static bool wheel_known(const struct ruxc_query *q, struct ruxc_controls *k)
{
	if (!q->configured || !q->seen)
		return false;
	controls_wheel(k, q);
	return true;
}

/* A wheel's state; true once all is known. */
static bool wheel_state(struct ruxc_query *q, const u8 *p, size_t len,
			struct ruxc_controls *k)
{
	if (len < wheel_state_len(q->model))
		return false;
	/* The angle setting in degrees: not ready without one (xbox_gip). */
	if (!get_unaligned_le16(p + 13))
		return false;
	if (q->skip) {
		if (q->configured)
			q->skip--;
		return false;
	}
	q->seen = true;
	q->gears = p[11] >> 5 ? p[11] & 0x1f : -1;
	return wheel_known(q, k);
}

/**
 * ruxc_query_report() - an input report (command 0x20)
 * @q: query
 * @p: payload
 * @len: its length
 * @k: set for RUXC_QUERY_READY
 *
 * Return: what it means.
 */
enum ruxc_query_report ruxc_query_report(struct ruxc_query *q, const u8 *p,
					 size_t len, struct ruxc_controls *k)
{
	bool stick = q->class == RUXC_GP_CLASS_ARCADE_STICK;

	if (!q->class)
		return RUXC_QUERY_INPUT;
	/* One without byte 18 leaves the buttons there as they were. */
	if (stick && len >= STICK_MIN) {
		len = min(len, sizeof(q->last));
		memcpy(q->last, p, len);
		q->last_len = max(q->last_len, len);
	}
	if (q->used)
		return RUXC_QUERY_INPUT;
	/* Nothing is taken from a device that was not asked. */
	if (!q->attempts)
		return RUXC_QUERY_ASK;
	if (!stick && wheel_state(q, p, len, k))
		return RUXC_QUERY_READY;
	if (++q->reports < (stick ? STICK_REPORTS : WHEEL_REPORTS))
		return RUXC_QUERY_WAIT;
	return RUXC_QUERY_ASK;
}

/**
 * ruxc_query_config() - a static configuration (command 0x21)
 * @q: query
 * @p: payload
 * @len: its length
 * @k: set on true
 *
 * Return: true once all is known.
 */
bool ruxc_query_config(struct ruxc_query *q, const u8 *p, size_t len,
		       struct ruxc_controls *k)
{
	/* Bits of throttle, brake, clutch (at most 16) and handbrake. */
	static const u8 most[RUXC_PEDALS] = { 16, 16, 16, 8 };
	int i;

	if (!q->class || !q->attempts)
		return false;
	if (q->class == RUXC_GP_CLASS_ARCADE_STICK) {
		if (len < STICK_CONFIG_LEN)
			return false;
		controls_stick(k, p[0], p[3]);
		return true;
	}
	if (len < WHEEL_CONFIG_LEN)
		return false;
	if (p[0] > 1) {
		q->centre = BIT(min(p[0], 16) - 1);
		for (i = 0; i < RUXC_PEDALS; i++)
			q->limits[i] = BIT(min(p[1 + i], most[i])) - 1;
		q->configured = true;
	}
	return wheel_known(q, k);
}
