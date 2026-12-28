// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * KUnit tests for ruxc_controls.c, included by ruxc_kunit.c. The reports
 * are made up from the layouts in the sources named there; the cases follow
 * the unit tests of ruxone.
 */
#include <kunit/test.h>
#include <linux/unaligned.h>

#include "ruxc_controls.c"

struct ctl_want {
	u16 code;
	s32 value;
};

#define CTL_MAX		6

/* The value of @code in @st, or -9999 if the device does not have it. */
static s32 ctl_value(const struct ruxc_controls *k,
		     const struct ruxc_gp_state *st, u16 code)
{
	int i;

	for (i = 0; i < k->n_axes; i++)
		if (code < BTN_MISC && k->axes[i].code == code)
			return st->abs[i];
	for (i = 0; i < k->n_keys; i++)
		if (k->keys[i] == code)
			return !!(st->keys & BIT(i));
	return -9999;
}

/*
 * After report @p exactly these controls are away from 0, whatever the state
 * was before, and all are within their ranges. @want ends at a value of 0.
 */
static void ctl_expect(struct kunit *test, const struct ruxc_controls *k,
		       const u8 *p, size_t len, const struct ctl_want *want,
		       const char *what)
{
	struct ruxc_gp_state st;
	int i, n = 0, count = 0;

	/* All but the Guide button, which comes in another message. */
	st.keys = ~1u;
	memset(st.abs, 0x55, sizeof(st.abs));
	KUNIT_ASSERT_EQ_MSG(test, ruxc_controls_input(k, &st, p, len), 0, "%s",
			    what);
	for (i = 0; i < CTL_MAX && want[i].value; i++, n++)
		KUNIT_EXPECT_EQ_MSG(test, ctl_value(k, &st, want[i].code),
				    want[i].value, "%s: code %#x", what,
				    want[i].code);
	for (i = 0; i < k->n_axes; i++) {
		count += !!st.abs[i];
		KUNIT_EXPECT_GE_MSG(test, st.abs[i], k->axes[i].min, "%s", what);
		KUNIT_EXPECT_LE_MSG(test, st.abs[i], k->axes[i].max, "%s", what);
	}
	count += hweight32(st.keys & GENMASK(k->n_keys - 1, 0));
	KUNIT_EXPECT_EQ_MSG(test, count, n, "%s", what);
}

/* Reports shorter than @len are refused and change nothing. */
static void ctl_expect_short(struct kunit *test, const struct ruxc_controls *k,
			     size_t len)
{
	struct ruxc_gp_state st = { }, before = { };
	u8 p[32];
	size_t n;

	memset(p, 0xff, sizeof(p));
	for (n = 0; n < len; n++)
		KUNIT_EXPECT_EQ(test, ruxc_controls_input(k, &st, p, n), -EINVAL);
	KUNIT_EXPECT_MEMEQ(test, &st, &before, sizeof(st));
	KUNIT_EXPECT_EQ(test, ruxc_controls_input(k, &st, p, len), 0);
}

static void ctl_expect_axis(struct kunit *test, const struct ruxc_controls *k,
			    int i, u16 code, s32 min, s32 max)
{
	KUNIT_ASSERT_LT(test, i, k->n_axes);
	KUNIT_EXPECT_EQ(test, k->axes[i].code, code);
	KUNIT_EXPECT_EQ(test, k->axes[i].min, min);
	KUNIT_EXPECT_EQ(test, k->axes[i].max, max);
	KUNIT_EXPECT_EQ(test, k->axes[i].fuzz, 0);
	KUNIT_EXPECT_EQ(test, k->axes[i].flat, 0);
}

static void ctl_expect_keys(struct kunit *test, const struct ruxc_controls *k,
			    const u16 *keys, int n)
{
	int i;

	KUNIT_ASSERT_EQ(test, k->n_keys, n);
	for (i = 0; i < n; i++)
		KUNIT_EXPECT_EQ(test, k->keys[i], keys[i]);
	ctl_expect_axis(test, k, 0, ABS_HAT0X, -1, 1);
	ctl_expect_axis(test, k, 1, ABS_HAT0Y, -1, 1);
}

static void ruxc_controls_names(struct kunit *test)
{
	static const struct {
		enum ruxc_gp_class class;
		const char *name;
	} k[] = {
		{ RUXC_GP_CLASS_GAMEPAD, "Microsoft Xbox Controller" },
		{ RUXC_GP_CLASS_STRATOCASTER, "Mad Catz Rock Band 4 Stratocaster" },
		{ RUXC_GP_CLASS_JAGUAR, "PDP Rock Band 4 Jaguar" },
		{ RUXC_GP_CLASS_DRUMS, "Mad Catz Rock Band 4 Drum Kit" },
		{ RUXC_GP_CLASS_ARCADE_STICK, "Xbox Arcade Stick" },
		{ RUXC_GP_CLASS_WHEEL, "Xbox Racing Wheel" },
		{ RUXC_GP_CLASS_TRUEFORCE, "Xbox Racing Wheel" },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(k); i++)
		KUNIT_EXPECT_STREQ(test, ruxc_gip_find_driver(k[i].class)->name,
				   k[i].name);
	KUNIT_EXPECT_NULL(test, ruxc_gip_find_driver(RUXC_GP_CLASS_OTHER));
	KUNIT_EXPECT_NULL(test, ruxc_gip_find_driver(RUXC_GP_CLASS_HEADSET)->name);
	KUNIT_EXPECT_NULL(test, ruxc_gip_find_driver(RUXC_GP_CLASS_CHATPAD)->name);
}

/* Each class name leads to one driver, and back. */
static void ruxc_driver_table(struct kunit *test)
{
	const struct ruxc_gip_driver *d;
	const char *const *t;
	int i;

	for (i = 0; i < ARRAY_SIZE(drivers); i++) {
		d = drivers[i];
		KUNIT_EXPECT_PTR_EQ(test, ruxc_gip_find_driver(d->class), d);
		KUNIT_EXPECT_NOT_NULL(test, d->types[0]);
		for (t = d->types; *t; t++)
			KUNIT_EXPECT_EQ(test,
					ruxc_gip_class_of_type((const u8 *)*t,
							       strlen(*t)),
					d->class);
		/* A name, an input device and its reports go together. */
		KUNIT_EXPECT_EQ(test, !d->name, !d->setup_input);
		KUNIT_EXPECT_EQ(test, !d->name, !d->handle_input_report);
	}
	KUNIT_EXPECT_EQ(test, ruxc_gip_class_of_type("Windows.Xbox.Input", 18),
			RUXC_GP_CLASS_OTHER);
	KUNIT_EXPECT_EQ(test, ruxc_gip_class_of_type("", 0),
			RUXC_GP_CLASS_OTHER);
}

/* The drivers with an input device that nobody registered. */
static void ruxc_driver_input(struct kunit *test)
{
	static const u8 guide[] = { 1, 0x5b };
	const struct ruxc_gip_driver *d;
	struct ruxc_gip_input *data;
	struct ruxc_gip_client *a;
	struct input_dev *in;
	u8 p[32] = { };

	a = kunit_kzalloc(test, sizeof(*a), GFP_KERNEL);
	data = kunit_kzalloc(test, sizeof(*data), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, a);
	KUNIT_ASSERT_NOT_NULL(test, data);
	a->driver_data = data;

	/* A gamepad without extras; A and half a left trigger. */
	in = input_allocate_device();
	KUNIT_ASSERT_NOT_NULL(test, in);
	d = &ruxc_driver_gamepad;
	data->driver = d;
	KUNIT_EXPECT_EQ(test, d->setup_input(a, in), 0);
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_A, in->keybit));
	KUNIT_EXPECT_FALSE(test, test_bit(KEY_RECORD, in->keybit));
	KUNIT_EXPECT_FALSE(test, test_bit(ABS_PROFILE, in->absbit));
	KUNIT_EXPECT_EQ(test, input_abs_get_max(in, ABS_Z), 1023);
	p[0] = BIT(4);
	p[3] = 2;
	KUNIT_EXPECT_EQ(test, d->handle_input_report(a, in, p, 14), 0);
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_A, in->key));
	KUNIT_EXPECT_EQ(test, input_abs_get_val(in, ABS_Z), 512);
	KUNIT_EXPECT_EQ(test, d->handle_input_report(a, in, p, 13), -EINVAL);
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_A, in->key));
	/* The Guide button leaves the others as they are. */
	KUNIT_EXPECT_EQ(test, ruxc_gip_guide_button(a, in, guide, 2), 0);
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_MODE, in->key));
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_A, in->key));
	input_free_device(in);

	/* An Elite Series 2 with Share: what the features add. */
	in = input_allocate_device();
	KUNIT_ASSERT_NOT_NULL(test, in);
	memset(data, 0, sizeof(*data));
	memset(p, 0, sizeof(p));
	data->driver = d;
	data->feat.share = true;
	data->feat.paddles = RUXC_GP_PADDLES_ELITE2_RAW;
	KUNIT_EXPECT_EQ(test, d->setup_input(a, in), 0);
	KUNIT_EXPECT_TRUE(test, test_bit(KEY_RECORD, in->keybit));
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_GRIPL, in->keybit));
	KUNIT_EXPECT_EQ(test, input_abs_get_max(in, ABS_PROFILE), 3);
	p[14] = BIT(2);
	KUNIT_EXPECT_EQ(test, d->handle_raw_report(a, in, p, 16), 0);
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_GRIPL, in->key));
	p[14] = 0;
	p[15] = 2;
	KUNIT_EXPECT_EQ(test, d->handle_raw_report(a, in, p, 16), 0);
	KUNIT_EXPECT_FALSE(test, test_bit(BTN_GRIPL, in->key));
	KUNIT_EXPECT_EQ(test, input_abs_get_val(in, ABS_PROFILE), 2);
	KUNIT_EXPECT_EQ(test, d->handle_raw_report(a, in, p, 15), -EINVAL);
	input_free_device(in);

	/* A guitar: the whammy bar. */
	in = input_allocate_device();
	KUNIT_ASSERT_NOT_NULL(test, in);
	memset(data, 0, sizeof(*data));
	memset(p, 0, sizeof(p));
	d = ruxc_gip_find_driver(RUXC_GP_CLASS_JAGUAR);
	data->driver = d;
	ruxc_controls_instrument(&data->controls, d->class);
	KUNIT_EXPECT_EQ(test, d->setup_input(a, in), 0);
	KUNIT_EXPECT_FALSE(test, test_bit(BTN_A, in->keybit));
	KUNIT_EXPECT_EQ(test, input_abs_get_max(in, ABS_Y), 255);
	p[3] = 77;
	KUNIT_EXPECT_EQ(test, d->handle_input_report(a, in, p, 4), 0);
	KUNIT_EXPECT_EQ(test, input_abs_get_val(in, ABS_Y), 77);
	KUNIT_EXPECT_EQ(test, ruxc_gip_guide_button(a, in, guide, 2), 0);
	KUNIT_EXPECT_TRUE(test, test_bit(BTN_MODE, in->key));
	KUNIT_EXPECT_EQ(test, input_abs_get_val(in, ABS_Y), 77);
	KUNIT_EXPECT_NULL(test, d->handle_raw_report);
	input_free_device(in);
}

static void ruxc_controls_guitars(struct kunit *test)
{
	static const u16 keys[] = {
		BTN_MODE, BTN_START, BTN_SELECT,
		0x2c0, 0x2c1, 0x2c2, 0x2c3, 0x2c4,
		0x2c5, 0x2c6, 0x2c7, 0x2c8, 0x2c9,
	};
	/* Green, red, yellow, blue, orange. */
	static const u8 frets[] = { 4, 5, 7, 6, 12 };
	static const struct ctl_want common[] = {
		{ BTN_START, 1 }, { BTN_SELECT, 1 }, { ABS_HAT0X, 1 },
		{ ABS_HAT0Y, -1 }, { },
	};
	static const struct ctl_want levers[] = {
		{ ABS_X, 33 }, { ABS_Y, 22 }, { ABS_Z, 11 }, { },
	};
	struct ctl_want one[2] = { };
	struct ruxc_controls strat, jaguar;
	u8 p[7];
	int i, row;

	ruxc_controls_instrument(&strat, RUXC_GP_CLASS_STRATOCASTER);
	ctl_expect_keys(test, &strat, keys, ARRAY_SIZE(keys));
	KUNIT_EXPECT_EQ(test, strat.n_axes, 5);
	ctl_expect_axis(test, &strat, 2, ABS_X, 0, 64);
	ctl_expect_axis(test, &strat, 3, ABS_Y, 0, 255);
	ctl_expect_axis(test, &strat, 4, ABS_Z, 0, 255);
	ctl_expect_short(test, &strat, 7);

	ruxc_controls_instrument(&jaguar, RUXC_GP_CLASS_JAGUAR);
	ctl_expect_keys(test, &jaguar, keys, ARRAY_SIZE(keys));
	KUNIT_EXPECT_EQ(test, jaguar.n_axes, 4);
	ctl_expect_axis(test, &jaguar, 2, ABS_Y, 0, 255);
	ctl_expect_axis(test, &jaguar, 3, ABS_Z, 0, 255);
	ctl_expect_short(test, &jaguar, 4);

	memcpy(p, ((const u8[]){ 12, 9, 0, 0, 0, 0, 0 }), 7);
	ctl_expect(test, &strat, p, 7, common, "Stratocaster");
	ctl_expect(test, &jaguar, p, 4, common, "Jaguar");
	/* Tilt, whammy, slider; the Jaguar has no slider. */
	memcpy(p, ((const u8[]){ 0, 0, 11, 22, 33, 0, 0 }), 7);
	ctl_expect(test, &strat, p, 7, levers, "Stratocaster levers");
	ctl_expect(test, &jaguar, p, 4, levers + 1, "Jaguar levers");

	for (i = 0; i < 5; i++) {
		for (row = 0; row < 2; row++) {
			one[0] = (struct ctl_want){ 0x2c0 + 5 * row + i, 1 };
			memset(p, 0, sizeof(p));
			p[5 + row] = BIT(i);
			ctl_expect(test, &strat, p, 7, one, "Stratocaster fret");
			memset(p, 0, sizeof(p));
			put_unaligned_le16(BIT(frets[i]) | row << 14, p);
			ctl_expect(test, &jaguar, p, 4, one, "Jaguar fret");
		}
	}
	/* The bit for the lower row alone is no fret. */
	memcpy(p, ((const u8[]){ 0, 0x40, 0, 0 }), 4);
	ctl_expect(test, &jaguar, p, 4, one + 1, "Jaguar row");
}

static void ruxc_controls_drums(struct kunit *test)
{
	static const u16 keys[] = {
		BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
		0x2c0, 0x2c1, 0x2c2, 0x2c3, 0x2c4, 0x2c5, 0x2c6, 0x2c7, 0x2c8,
	};
	static const struct {
		u8 at;
		u16 mask, code;
	} k[] = {
		{ 0, BIT(4), BTN_A }, { 0, BIT(5), BTN_B },
		{ 0, BIT(7), BTN_X }, { 0, BIT(6), BTN_Y },
		{ 0, BIT(12), 0x2c0 }, { 0, BIT(13), 0x2c1 },
		/* xone's masks of the little-endian pad and cymbal words. */
		{ 2, 0x0070, 0x2c2 }, { 2, 0x0007, 0x2c3 },
		{ 2, 0x7000, 0x2c4 }, { 2, 0x0700, 0x2c5 },
		{ 4, 0x0070, 0x2c6 }, { 4, 0x0007, 0x2c7 },
		{ 4, 0x7000, 0x2c8 },
	};
	struct ctl_want one[2] = { };
	struct ruxc_controls drums;
	u8 p[6];
	int i, bit;

	ruxc_controls_instrument(&drums, RUXC_GP_CLASS_DRUMS);
	ctl_expect_keys(test, &drums, keys, ARRAY_SIZE(keys));
	KUNIT_EXPECT_EQ(test, drums.n_axes, 2);
	ctl_expect_short(test, &drums, 6);
	for (i = 0; i < ARRAY_SIZE(k); i++) {
		one[0] = (struct ctl_want){ k[i].code, 1 };
		for (bit = 0; bit < 16; bit++) {
			if (!(k[i].mask & BIT(bit)))
				continue;
			memset(p, 0, sizeof(p));
			put_unaligned_le16(BIT(bit), p + k[i].at);
			ctl_expect(test, &drums, p, 6, one, "drums");
		}
	}
	/* Bits outside them are nothing. */
	memcpy(p, ((const u8[]){ 0, 0, 0x88, 0x88, 0x88, 0x8f }), 6);
	ctl_expect(test, &drums, p, 6, one + 1, "drums, other bits");
}

/* A stick that answered with this configuration. */
static void ctl_stick(struct kunit *test, struct ruxc_controls *k, u8 buttons,
		      u8 bits)
{
	const u8 config[] = { buttons, 0, 0, bits };
	struct ruxc_query q;
	u8 request[RUXC_QUERY_MAX];
	bool silent;
	size_t len;

	ruxc_query_init(&q, RUXC_GP_CLASS_ARCADE_STICK, 0, 0);
	/* Nothing is taken from one that was not asked. */
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, config, 4, k));
	KUNIT_ASSERT_EQ(test, ruxc_query_ask(&q, request, &len, &silent, k),
			RUXC_QUERY_SEND);
	KUNIT_EXPECT_EQ(test, len, 1);
	KUNIT_EXPECT_EQ(test, request[0], 0x21);
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, config, 3, k));
	KUNIT_ASSERT_TRUE(test, ruxc_query_config(&q, config, 4, k));
}

static void ruxc_controls_sticks(struct kunit *test)
{
	static const u16 keys[] = {
		BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
		BTN_TL, BTN_TR, BTN_TR2, BTN_TL2,
	};
	static const struct {
		u8 buttons, keys;
	} counts[] = { { 0, 9 }, { 6, 9 }, { 7, 10 }, { 8, 11 }, { 255, 11 } };
	static const struct {
		u8 bits;
		s32 min, max;
	} levers[] = {
		{ 1, -1, 0 }, { 10, -512, 511 }, { 16, -32768, 32767 },
		{ 255, -32768, 32767 },
	};
	static const struct {
		u8 byte, bit;
		u16 code;
		s32 value;
	} k[] = {
		{ 0, 2, BTN_START, 1 }, { 0, 3, BTN_SELECT, 1 },
		{ 0, 4, BTN_A, 1 }, { 0, 5, BTN_B, 1 },
		{ 0, 6, BTN_X, 1 }, { 0, 7, BTN_Y, 1 },
		{ 1, 0, ABS_HAT0Y, -1 }, { 1, 1, ABS_HAT0Y, 1 },
		{ 1, 2, ABS_HAT0X, -1 }, { 1, 3, ABS_HAT0X, 1 },
		{ 1, 4, BTN_TR, 1 }, { 1, 5, BTN_TL, 1 },
		{ 18, 6, BTN_TR2, 1 }, { 18, 7, BTN_TL2, 1 },
	};
	static const struct ctl_want several[] = {
		{ ABS_HAT0X, 1 }, { ABS_HAT0Y, -1 }, { BTN_A, 1 },
		{ BTN_B, 1 }, { BTN_TR2, 1 }, { },
	};
	static const struct ctl_want corner[] = {
		{ ABS_X, -512 }, { ABS_Y, 511 }, { },
	};
	static const struct ctl_want over[] = { { ABS_X, 511 }, { } };
	struct ctl_want one[2] = { };
	struct ruxc_gp_state st = { };
	struct ruxc_controls s;
	u8 p[22];
	int i;

	for (i = 0; i < ARRAY_SIZE(counts); i++) {
		ctl_stick(test, &s, counts[i].buttons, 0);
		ctl_expect_keys(test, &s, keys, counts[i].keys);
		KUNIT_EXPECT_EQ(test, s.n_axes, 2);
	}
	for (i = 0; i < ARRAY_SIZE(levers); i++) {
		ctl_stick(test, &s, 8, levers[i].bits);
		KUNIT_EXPECT_EQ(test, s.n_axes, 4);
		ctl_expect_axis(test, &s, 2, ABS_X, levers[i].min, levers[i].max);
		ctl_expect_axis(test, &s, 3, ABS_Y, levers[i].min, levers[i].max);
	}

	ctl_stick(test, &s, 8, 0);
	ctl_expect_short(test, &s, 6);
	for (i = 0; i < ARRAY_SIZE(k); i++) {
		one[0] = (struct ctl_want){ k[i].code, k[i].value };
		memset(p, 0, sizeof(p));
		p[k[i].byte] = BIT(k[i].bit);
		ctl_expect(test, &s, p, sizeof(p), one, "stick");
	}
	/* Several at once; the six are repeated in byte 18. */
	memset(p, 0, sizeof(p));
	p[0] = 0x30;
	p[1] = 0x09;
	p[18] = 0x43;
	ctl_expect(test, &s, p, sizeof(p), several, "stick, several");
	/* A report without byte 18 leaves the seventh as it was. */
	KUNIT_EXPECT_EQ(test, ruxc_controls_input(&s, &st, p, sizeof(p)), 0);
	memset(p, 0, 6);
	KUNIT_EXPECT_EQ(test, ruxc_controls_input(&s, &st, p, 18), 0);
	KUNIT_EXPECT_EQ(test, st.keys, BIT(9));

	/* Left and up are 0, the centre 512. */
	ctl_stick(test, &s, 6, 10);
	memset(p, 0, sizeof(p));
	put_unaligned_le16(512, p + 2);
	put_unaligned_le16(512, p + 4);
	ctl_expect(test, &s, p, 6, one + 1, "lever at rest");
	put_unaligned_le16(0, p + 2);
	put_unaligned_le16(1023, p + 4);
	ctl_expect(test, &s, p, 6, corner, "lever in a corner");
	/* More than the stick said it would send. */
	put_unaligned_le16(0xffff, p + 2);
	put_unaligned_le16(512, p + 4);
	ctl_expect(test, &s, p, 6, over, "lever over its range");
}

/* 16-bit wheel, 10-bit throttle and brake, 8-bit clutch and handbrake. */
static const u8 ctl_wheel_config[] = { 16, 10, 10, 8, 8, 14, 1, 132, 3, 1, 0 };

/* Straight, all connected, six-gear shifter in neutral, 900 degrees. */
static const u8 ctl_wheel_state[18] = {
	[3] = 0x80, [11] = 5 << 5 | 6, [13] = 900 & 0xff, [14] = 900 >> 8,
	[16] = 0xf0,
};

/* A wheel that was asked. */
static void ctl_wheel_asked(struct kunit *test, struct ruxc_query *q,
			    enum ruxc_gp_class class, u16 vendor, u16 product)
{
	struct ruxc_controls k;
	u8 request[RUXC_QUERY_MAX] = { 1, 1, 1 };
	bool silent;
	size_t len;

	ruxc_query_init(q, class, vendor, product);
	KUNIT_ASSERT_EQ(test, ruxc_query_ask(q, request, &len, &silent, &k),
			RUXC_QUERY_SEND);
	KUNIT_EXPECT_EQ(test, len, 3);
	KUNIT_EXPECT_EQ(test, request[0] | request[1] | request[2], 0);
}

static void ctl_wheel(struct kunit *test, struct ruxc_controls *k,
		      const u8 *config, const u8 *state)
{
	struct ruxc_query q;

	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_WHEEL, 0, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, config, 11, k));
	KUNIT_ASSERT_EQ(test, ruxc_query_report(&q, state, 17, k),
			RUXC_QUERY_READY);
}

static void ruxc_controls_wheel_setup(struct kunit *test)
{
	struct ruxc_controls first, second, k;
	struct ruxc_query q;
	u8 p[18];
	int i;

	/* Configuration and state, in either order. */
	ctl_wheel(test, &first, ctl_wheel_config, ctl_wheel_state);
	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_WHEEL, 0, 0);
	KUNIT_EXPECT_EQ(test, ruxc_query_report(&q, ctl_wheel_state, 17, &second),
			RUXC_QUERY_WAIT);
	KUNIT_ASSERT_TRUE(test, ruxc_query_config(&q, ctl_wheel_config, 11,
						  &second));
	KUNIT_EXPECT_MEMEQ(test, &first, &second, sizeof(first));

	/* Too short, no angle yet, no precision. */
	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_WHEEL, 0, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, ctl_wheel_config, 10, &k));
	KUNIT_EXPECT_EQ(test, ruxc_query_report(&q, ctl_wheel_state, 16, &k),
			RUXC_QUERY_WAIT);
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, ctl_wheel_config, 11, &k));
	memcpy(p, ctl_wheel_state, sizeof(p));
	put_unaligned_le16(0, p + 13);
	KUNIT_EXPECT_EQ(test, ruxc_query_report(&q, p, 17, &k),
			RUXC_QUERY_WAIT);
	KUNIT_EXPECT_EQ(test, ruxc_query_report(&q, ctl_wheel_state, 17, &k),
			RUXC_QUERY_READY);
	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_WHEEL, 0, 0);
	memcpy(p, ctl_wheel_config, 11);
	p[0] = 1;
	ruxc_query_report(&q, ctl_wheel_state, 17, &k);
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, p, 11, &k));

	/* A TrueForce wheel's shifter counts as seen in the fourth state. */
	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_TRUEFORCE, 0, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, ctl_wheel_config, 11, &k));
	memcpy(p, ctl_wheel_state, sizeof(p));
	p[11] = 0;
	for (i = 0; i < 3; i++) {
		KUNIT_EXPECT_EQ(test, ruxc_query_report(&q, p, 18, &k),
				RUXC_QUERY_WAIT);
		/* One that is too short does not count. */
		KUNIT_EXPECT_EQ(test, ruxc_query_report(&q, p, 17, &k),
				RUXC_QUERY_WAIT);
	}
	/* Nor does the configuration again complete it. */
	KUNIT_EXPECT_FALSE(test, ruxc_query_config(&q, ctl_wheel_config, 11, &k));
	KUNIT_ASSERT_EQ(test, ruxc_query_report(&q, ctl_wheel_state, 18, &k),
			RUXC_QUERY_READY);
	KUNIT_EXPECT_TRUE(test, k.shifter);
}

static void ruxc_controls_wheels(struct kunit *test)
{
	static const u16 keys[] = {
		BTN_MODE, BTN_START, BTN_SELECT, BTN_A, BTN_B, BTN_X, BTN_Y,
		BTN_TL, BTN_TR, BTN_THUMBL, BTN_THUMBR,
	};
	static const struct {
		u8 byte, bit;
		u16 code;
	} b[] = {
		{ 0, 2, BTN_START }, { 0, 3, BTN_SELECT }, { 0, 4, BTN_A },
		{ 0, 5, BTN_B }, { 0, 6, BTN_X }, { 0, 7, BTN_Y },
		{ 1, 3, ABS_HAT0X }, { 1, 1, ABS_HAT0Y },
		{ 1, 4, BTN_TL }, { 1, 5, BTN_TR },
	};
	static const struct {
		u8 at;
		u16 reading, code;
		s32 value;
	} r[] = {
		{ 2, 0, ABS_WHEEL, -32768 }, { 2, 0x8001, ABS_WHEEL, 1 },
		{ 2, 0xffff, ABS_WHEEL, 32767 },
	};
	static const struct {
		u8 byte;
		s32 gear;
	} g[] = { { 1, 1 }, { 6, 6 }, { 0xff, -1 }, { 0x80, -1 }, { 7, 6 } };
	static const struct ctl_want pressed[] = {
		{ ABS_GAS, 0x201 }, { ABS_BRAKE, 0x103 }, { 0x0b, 5 },
		{ 0x0c, 6 }, { },
	};
	static const u8 odd[] = { 200, 200, 10, 0, 0, 0, 0, 0, 0, 0, 0 };
	static const u8 narrow[] = { 10, 8, 8, 0, 200, 0, 0, 0, 0, 0, 0 };
	struct ctl_want want[CTL_MAX] = { };
	struct ruxc_controls w;
	struct ruxc_query q;
	u8 p[18];
	int i, n, out;

	ctl_wheel(test, &w, ctl_wheel_config, ctl_wheel_state);
	ctl_expect_keys(test, &w, keys, 9);
	KUNIT_EXPECT_EQ(test, w.n_axes, 8);
	ctl_expect_axis(test, &w, 2, ABS_WHEEL, -32768, 32767);
	ctl_expect_axis(test, &w, 3, ABS_GAS, 0, 1023);
	ctl_expect_axis(test, &w, 4, ABS_BRAKE, 0, 1023);
	ctl_expect_axis(test, &w, 5, 0x0b, 0, 255);
	ctl_expect_axis(test, &w, 6, 0x0c, 0, 255);
	ctl_expect_axis(test, &w, 7, 0x0d, -1, 6);
	ctl_expect_short(test, &w, 17);

	ctl_expect(test, &w, ctl_wheel_state, 17, want, "wheel at rest");
	for (i = 0; i < ARRAY_SIZE(b); i++) {
		want[0] = (struct ctl_want){ b[i].code, 1 };
		memcpy(p, ctl_wheel_state, sizeof(p));
		p[b[i].byte] |= BIT(b[i].bit);
		ctl_expect(test, &w, p, 17, want, "wheel button");
	}
	for (i = 0; i < ARRAY_SIZE(r); i++) {
		want[0] = (struct ctl_want){ r[i].code, r[i].value };
		memcpy(p, ctl_wheel_state, sizeof(p));
		put_unaligned_le16(r[i].reading, p + r[i].at);
		ctl_expect(test, &w, p, 17, want, "wheel turned");
	}
	for (i = 0; i < ARRAY_SIZE(g); i++) {
		want[0] = (struct ctl_want){ 0x0d, g[i].gear };
		memcpy(p, ctl_wheel_state, sizeof(p));
		p[12] = g[i].byte;
		ctl_expect(test, &w, p, 17, want, "wheel gear");
	}

	/* Pedals and handbrake, then each unplugged while pressed: released. */
	memcpy(p, ctl_wheel_state, sizeof(p));
	memcpy(p + 4, ((const u8[]){ 1, 2, 3, 1, 5, 0, 6 }), 7);
	ctl_expect(test, &w, p, 17, pressed, "pedals");
	for (out = 0; out < 4; out++) {
		p[16] = 0xf0 & ~(0x80 >> out);
		memset(want, 0, sizeof(want));
		for (i = 0, n = 0; i < 4; i++)
			if (i != out)
				want[n++] = pressed[i];
		ctl_expect(test, &w, p, 17, want, "pedal unplugged");
	}

	/* No clutch, handbrake or shifter; nonsense precision. */
	memcpy(p, ctl_wheel_state, sizeof(p));
	p[11] = 0;
	ctl_wheel(test, &w, odd, p);
	KUNIT_EXPECT_EQ(test, w.n_axes, 5);
	ctl_expect_axis(test, &w, 2, ABS_WHEEL, -32768, 32767);
	ctl_expect_axis(test, &w, 3, ABS_GAS, 0, 65535);
	ctl_expect_axis(test, &w, 4, ABS_BRAKE, 0, 1023);
	/* A narrow one that sends more than it said. */
	ctl_wheel(test, &w, narrow, p);
	KUNIT_EXPECT_EQ(test, w.n_axes, 6);
	ctl_expect_axis(test, &w, 2, ABS_WHEEL, -512, 511);
	ctl_expect_axis(test, &w, 5, 0x0c, 0, 255);
	memset(p, 0xff, sizeof(p));
	p[0] = 0;
	p[1] = 0;
	memset(want, 0, sizeof(want));
	want[0] = (struct ctl_want){ ABS_WHEEL, 511 };
	want[1] = (struct ctl_want){ ABS_GAS, 255 };
	want[2] = (struct ctl_want){ ABS_BRAKE, 255 };
	want[3] = (struct ctl_want){ 0x0c, 255 };
	ctl_expect(test, &w, p, 17, want, "narrow wheel");

	/* T128X: stick buttons, and a handbrake without its connection bit. */
	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_WHEEL, 0x044f, 0xb69c);
	ruxc_query_config(&q, ctl_wheel_config, 11, &w);
	KUNIT_ASSERT_EQ(test, ruxc_query_report(&q, ctl_wheel_state, 17, &w),
			RUXC_QUERY_READY);
	ctl_expect_keys(test, &w, keys, 11);
	for (i = 0; i < 2; i++) {
		memset(want, 0, sizeof(want));
		want[0] = (struct ctl_want){ keys[9 + i], 1 };
		memcpy(p, ctl_wheel_state, sizeof(p));
		p[1] = 0x40 << i;
		ctl_expect(test, &w, p, 17, want, "T128X stick button");
	}
	want[0] = (struct ctl_want){ 0x0c, 9 };
	memcpy(p, ctl_wheel_state, sizeof(p));
	p[10] = 9;
	p[16] = 0;
	ctl_expect(test, &w, p, 17, want, "T128X handbrake");

	/* TrueForce: stick buttons in one more byte. */
	ctl_wheel_asked(test, &q, RUXC_GP_CLASS_TRUEFORCE, 0, 0);
	ruxc_query_config(&q, ctl_wheel_config, 11, &w);
	for (i = 0; i < 4; i++)
		n = ruxc_query_report(&q, ctl_wheel_state, 18, &w);
	KUNIT_ASSERT_EQ(test, n, RUXC_QUERY_READY);
	ctl_expect_keys(test, &w, keys, 11);
	ctl_expect_short(test, &w, 18);
	for (i = 0; i < 2; i++) {
		want[0] = (struct ctl_want){ keys[9 + i], 1 };
		memcpy(p, ctl_wheel_state, sizeof(p));
		p[17] = BIT(i);
		ctl_expect(test, &w, p, 18, want, "TrueForce stick button");
	}
}

static struct kunit_case ruxc_controls_cases[] = {
	KUNIT_CASE(ruxc_controls_names),
	KUNIT_CASE(ruxc_driver_table),
	KUNIT_CASE(ruxc_driver_input),
	KUNIT_CASE(ruxc_controls_guitars),
	KUNIT_CASE(ruxc_controls_drums),
	KUNIT_CASE(ruxc_controls_sticks),
	KUNIT_CASE(ruxc_controls_wheel_setup),
	KUNIT_CASE(ruxc_controls_wheels),
	{ }
};

static struct kunit_suite ruxc_controls_suite = {
	.name = "ruxc_controls",
	.test_cases = ruxc_controls_cases,
};
