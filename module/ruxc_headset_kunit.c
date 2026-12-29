// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * KUnit tests for ruxc_headset.c, included by ruxc_kunit.c: the steps of a
 * headset alone. They follow the unit tests of ruxone's module/headset.rs.
 */

/* 045e:0001 at GIP client 1 with the format pairs in @pairs. */
static void hs_test_new(struct ruxc_headset *h, const u8 *pairs, u8 count)
{
	u8 d[16 + 16 + 1 + 40] = { };

	d[16 + 4] = 16;
	d[32] = count;
	memcpy(d + 33, pairs, 2 * count);
	ruxc_hs_init(h, 1, 0x045e, 1, d, 33 + 2 * count);
}

static const struct ruxc_hs_allowed hs_test_all = {
	.start = true, .sound = true, .microphone = true,
	.mono = true, .stereo = true,
};

/* One step: what it does, then the message as hex or the wait. */
static const char *hs_test_step(struct kunit *test, struct ruxc_headset *h,
				const struct ruxc_hs_allowed *allowed, u64 now)
{
	char *s = kunit_kzalloc(test, 32, GFP_KERNEL);
	struct ruxc_hs_msg m = { };
	u64 wait = 0;

	KUNIT_ASSERT_NOT_NULL(test, s);
	switch (ruxc_hs_step(h, allowed, now, &m, &wait)) {
	case RUXC_HS_SEND:
		snprintf(s, 32, "%02x:%*phN", m.cmd, m.len, m.data);
		break;
	case RUXC_HS_WAIT:
		snprintf(s, 32, "wait %llu", wait);
		break;
	case RUXC_HS_ON:
		strscpy(s, "on", 32);
		break;
	case RUXC_HS_GIVE_UP:
		strscpy(s, "give up", 32);
		break;
	}
	return s;
}

#define HS_STEP(h, now, what) \
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, h, &hs_test_all, now), what)

#define HS_TELL(h, ...)							\
do {									\
	static const u8 tell_[] = { __VA_ARGS__ };			\
									\
	ruxc_hs_control(h, tell_, sizeof(tell_));			\
} while (0)

static void ruxc_hs_formats_table(struct kunit *test)
{
	static const u8 pairs[] = {
		0x09, 0x10, 0, 5, 5, 17, 0x09, 0x09,
	};
	static const struct {
		u8 format;
		unsigned int rate, channels, bytes;
	} k[] = {
		{ 1, 8000, 1, 128 }, { 2, 8000, 2, 256 }, { 4, 12000, 2, 384 },
		{ 9, 24000, 1, 384 }, { 16, 48000, 2, RUXC_HS_INTERVAL_MAX },
	};
	static const u8 lists[] = { 0, 24, 22, 16 };
	struct ruxc_headset h;
	u8 d[40] = { };
	int i;

	for (i = 0; i < ARRAY_SIZE(k); i++) {
		KUNIT_EXPECT_EQ(test, ruxc_hs_rate(k[i].format), k[i].rate);
		KUNIT_EXPECT_EQ(test, ruxc_hs_channels(k[i].format),
				k[i].channels);
		KUNIT_EXPECT_EQ(test, ruxc_hs_bytes(k[i].format), k[i].bytes);
	}
	KUNIT_EXPECT_EQ(test, ruxc_hs_rate(0), 0);
	KUNIT_EXPECT_EQ(test, ruxc_hs_rate(17), 0);

	/* Unknown codes are left out. */
	hs_test_new(&h, pairs, 4);
	KUNIT_ASSERT_EQ(test, h.n_formats, 2);
	KUNIT_EXPECT_EQ(test, h.list[0].out, 0x10);
	KUNIT_EXPECT_EQ(test, h.list[1].out, 0x09);

	/* No list, one past the end, one cut off, a short reply. */
	for (i = 0; i < 4; i++) {
		d[16 + 4] = lists[i];
		d[16 + 22] = 1;
		d[16 + 16] = 1;
		ruxc_hs_init(&h, 1, 0, 0, d, i == 3 ? 31 : 40);
		KUNIT_EXPECT_EQ(test, h.n_formats, 0);
		HS_STEP(&h, 0, "give up");
		HS_STEP(&h, 0, "wait 0");
	}
}

/* One without an encrypted link gives its place to another in the end. */
static void ruxc_hs_never_allowed(struct kunit *test)
{
	static const u8 pairs[] = { 0x09, 0x10 };
	struct ruxc_hs_allowed allowed = hs_test_all;
	struct ruxc_headset h;

	allowed.sound = false;
	hs_test_new(&h, pairs, 1);
	HS_STEP(&h, 10, "05:01");
	HS_STEP(&h, 10, "08:020910");
	HS_TELL(&h, 2, 0x09, 0x10);
	HS_STEP(&h, 40, "05:00");
	HS_TELL(&h, 3, 0x84, 0xe4, 0xb2, 0xe4, 0x80, 0, 0);
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 30039),
			   "wait 1");
	KUNIT_EXPECT_TRUE(test, ruxc_hs_busy(&h));
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 30040),
			   "give up");
	KUNIT_EXPECT_FALSE(test, ruxc_hs_busy(&h));
	KUNIT_EXPECT_TRUE(test, h.keyless);
}

/* The steps of one that answers everything, then its volume. */
static void ruxc_hs_starts(struct kunit *test)
{
	static const u8 pairs[] = { 0x09, 0x10, 0x09, 0x09 };
	struct ruxc_hs_allowed allowed = hs_test_all;
	struct ruxc_headset h;

	hs_test_new(&h, pairs, 2);
	allowed.start = false;
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 5), "wait 0");
	KUNIT_EXPECT_FALSE(test, ruxc_hs_busy(&h));
	HS_STEP(&h, 10, "05:01");
	KUNIT_EXPECT_TRUE(test, ruxc_hs_busy(&h));
	HS_STEP(&h, 10, "08:020910");
	HS_STEP(&h, 20, "wait 990");
	/* Short, unknown, the chat headset's: no answer. */
	HS_TELL(&h, 2, 9);
	HS_TELL(&h, 2, 9, 17);
	HS_TELL(&h, 1, 4);
	HS_STEP(&h, 30, "wait 980");
	HS_TELL(&h, 2, 0x09, 0x10);
	HS_STEP(&h, 40, "05:00");
	HS_TELL(&h, 3, 0x84, 0xe4, 0xb2, 0xe4, 0x80, 0, 0);
	/* The format stays now, and the delay is kept. */
	HS_TELL(&h, 2, 0x09, 0x09);
	HS_STEP(&h, 50, "wait 490");
	allowed = hs_test_all;
	allowed.sound = false;
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 540),
			   "wait 29500");
	HS_STEP(&h, 600, "on");
	KUNIT_EXPECT_EQ(test, h.formats.out, 0x10);
	KUNIT_EXPECT_EQ(test, h.volume.speaker, 0xe4);
	/* It keeps the volume it reported. */
	HS_STEP(&h, 600, "wait 0");

	ruxc_hs_restart(&h);
	KUNIT_EXPECT_FALSE(test, ruxc_hs_busy(&h));
	KUNIT_EXPECT_FALSE(test, h.reported);
	HS_STEP(&h, 700, "05:01");
	HS_STEP(&h, 700, "08:020910");
}

/* One that says nothing once powered on gets xone's volume in the end. */
static void ruxc_hs_silent_start(struct kunit *test)
{
	static const u8 pairs[] = { 0x09, 0x10 };
	struct ruxc_headset h;
	u64 now = 0;
	int i;

	hs_test_new(&h, pairs, 1);
	HS_STEP(&h, now, "05:01");
	HS_STEP(&h, now, "08:020910");
	HS_TELL(&h, 2, 0x09, 0x10);
	for (i = 0; i < 7; i++, now += 500) {
		HS_STEP(&h, now, "05:00");
		HS_STEP(&h, now, "wait 500");
	}
	HS_STEP(&h, now, "on");
	HS_STEP(&h, now, "08:0304643264000000");
	HS_STEP(&h, now, "wait 0");

	/* Samples are a sign of life too, but not before the delay. */
	ruxc_hs_restart(&h);
	HS_STEP(&h, 0, "05:01");
	HS_STEP(&h, 0, "08:020910");
	HS_TELL(&h, 2, 0x09, 0x10);
	HS_STEP(&h, 0, "05:00");
	h.heard = true;
	HS_STEP(&h, 499, "wait 1");
	HS_STEP(&h, 500, "on");
}

static void ruxc_hs_other_format(struct kunit *test)
{
	static const u8 pairs[] = { 0x09, 0x10, 0x09, 0x09 };
	struct ruxc_hs_allowed allowed = hs_test_all;
	struct ruxc_headset h;
	int i;

	/* It names another one, which is suggested at once. */
	hs_test_new(&h, pairs, 2);
	HS_STEP(&h, 0, "05:01");
	HS_STEP(&h, 0, "08:020910");
	HS_TELL(&h, 2, 5, 6);
	HS_STEP(&h, 1, "08:020506");
	HS_TELL(&h, 2, 5, 6);
	HS_STEP(&h, 2, "05:00");

	/* It cannot make up its mind. */
	hs_test_new(&h, pairs, 2);
	HS_STEP(&h, 0, "05:01");
	HS_STEP(&h, 0, "08:020910");
	for (i = 0; i < 2; i++) {
		HS_TELL(&h, 2, 5, 6);
		HS_STEP(&h, 1, "08:020506");
		HS_TELL(&h, 2, 5, 5);
		HS_STEP(&h, 1, "08:020505");
	}
	/* Any number of them before the next step. */
	for (i = 0; i < 300; i++) {
		HS_TELL(&h, 2, 5, 6);
		HS_TELL(&h, 2, 5, 7);
	}
	HS_STEP(&h, 1, "give up");
	KUNIT_EXPECT_FALSE(test, ruxc_hs_busy(&h));

	/* No answer at all. */
	hs_test_new(&h, pairs, 2);
	HS_STEP(&h, 0, "05:01");
	for (i = 0; i < 4; i++)
		HS_STEP(&h, 1000 * i, "08:020910");
	HS_STEP(&h, 3999, "wait 1");
	HS_STEP(&h, 4000, "give up");

	/* Room for mono only, then for none; then it wants stereo. */
	hs_test_new(&h, pairs, 2);
	allowed.stereo = false;
	allowed.mono = false;
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 0), "wait 0");
	allowed.mono = true;
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 0), "05:01");
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 0),
			   "08:020909");
	HS_TELL(&h, 2, 9, 0x10);
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, &h, &allowed, 0),
			   "give up");
}

/* The chat headset has messages of its own and keeps its volume. */
static void ruxc_hs_chat(struct kunit *test)
{
	u8 d[16 + 16 + 3] = { };
	struct ruxc_headset h;

	d[16 + 4] = 16;
	d[32] = 1;
	d[33] = 9;
	d[34] = 9;
	ruxc_hs_init(&h, 1, 0x045e, 0x0111, d, sizeof(d));
	HS_STEP(&h, 0, "05:01");
	HS_STEP(&h, 0, "08:0104");
	HS_TELL(&h, 2, 9, 9);
	HS_STEP(&h, 0, "wait 1000");
	HS_TELL(&h, 1, 4);
	HS_STEP(&h, 0, "05:00");
	h.heard = true;
	HS_STEP(&h, 500, "on");
	HS_STEP(&h, 500, "wait 0");
	HS_TELL(&h, 0, 0x81, 9, 120, 60);
	KUNIT_EXPECT_EQ(test, h.volume.flags, RUXC_HS_MIC_MUTED);
	KUNIT_EXPECT_EQ(test, h.volume.speaker, 100);
	KUNIT_EXPECT_EQ(test, h.volume.mic, 60);
	/* Nothing in it can be changed. */
	h.want = (struct ruxc_hs_want){ .set = 0xf, .speaker = 5 };
	HS_STEP(&h, 500, "wait 0");
}

static void hs_test_want(struct ruxc_headset *h, u8 set, u8 speaker, u8 mic,
			 bool muted)
{
	const struct ruxc_hs_want w = {
		.set = set,
		.speaker = speaker,
		.mic = mic,
		.speaker_muted = muted,
		.mic_muted = muted,
	};

	ruxc_hs_want_add(&h->want, &w);
}

static void ruxc_hs_volume_requests(struct kunit *test)
{
	struct ruxc_headset h = {
		.state = RUXC_HS_RUNNING, .id = 1, .microphone = true,
	};

	/* Unknown yet: there is nothing to change. */
	hs_test_want(&h, RUXC_HS_SET_SPEAKER, 10, 0, false);
	HS_STEP(&h, 0, "wait 0");
	h.want.set = 0;
	HS_TELL(&h, 3, 0x84, 0xe4, 0xb2, 0xe4, 0x80, 0, 0);

	/* One at a time; what comes meanwhile is merged. */
	hs_test_want(&h, RUXC_HS_SET_SPEAKER, 10, 0, false);
	HS_STEP(&h, 0, "08:03040a3264000000");
	hs_test_want(&h, RUXC_HS_SET_SPEAKER, 20, 0, false);
	hs_test_want(&h, RUXC_HS_SET_MIC, 0, 30, false);
	hs_test_want(&h, RUXC_HS_SET_MIC_MUTED, 0, 0, true);
	HS_STEP(&h, 100, "wait 400");
	HS_TELL(&h, 3, 0x84, 0x8a, 0xb2, 0xe4, 0x80, 0, 0);
	HS_STEP(&h, 100, "08:030514321e000000");
	/* Lost: repeated once with what is wanted by then. */
	hs_test_want(&h, RUXC_HS_SET_SPEAKER_MUTED, 0, 0, true);
	HS_STEP(&h, 600, "08:030714321e000000");
	HS_TELL(&h, 3, 0x87, 0x94, 0xb2, 0x9e, 0x80, 0, 0);
	KUNIT_EXPECT_EQ(test, h.unanswered, 0);
	HS_STEP(&h, 600, "wait 0");
	/* As it is already. */
	hs_test_want(&h, RUXC_HS_SET_SPEAKER, 20, 0, false);
	HS_STEP(&h, 600, "wait 0");
	hs_test_want(&h, RUXC_HS_SET_SPEAKER_MUTED, 0, 0, false);
	HS_STEP(&h, 600, "08:030514321e000000");

	/* It answers no more: left alone, whatever it reports later. */
	HS_STEP(&h, 1100, "08:030514321e000000");
	h.changed = false;
	HS_STEP(&h, 1600, "wait 0");
	KUNIT_EXPECT_TRUE(test, h.changed);
	KUNIT_EXPECT_EQ(test, h.volume.speaker, 20);
	HS_TELL(&h, 3, 0x84, 0xe4, 0xb2, 0xe4, 0x80, 0, 0);
	KUNIT_EXPECT_EQ(test, h.volume.speaker, 100);
	hs_test_want(&h, RUXC_HS_SET_SPEAKER, 5, 0, false);
	HS_STEP(&h, 1700, "wait 0");
}

/* A headset of its own that may only play, up to its start. */
static void hs_test_new_keyless(struct kunit *test, struct ruxc_headset *h,
				const struct ruxc_hs_allowed *allowed,
				bool reports)
{
	u8 d[16 + 16 + 3] = { };

	d[16 + 4] = 16;
	d[32] = 1;
	d[33] = 9;
	d[34] = 9;
	ruxc_hs_init(h, 0, 0x045e, 1, d, sizeof(d));
	KUNIT_EXPECT_TRUE(test, ruxc_hs_plays_without_key(h));
	hs_test_step(test, h, allowed, 0);
	hs_test_step(test, h, allowed, 0);
	HS_TELL(h, 2, 9, 9);
	hs_test_step(test, h, allowed, 0);
	if (reports)
		HS_TELL(h, 3, 0x84, 0xb2, 0xb2, 0xe4, 0x80, 0, 0);
	else
		h->heard = true;
	KUNIT_EXPECT_STREQ(test, hs_test_step(test, h, allowed, 500), "on");
	KUNIT_EXPECT_FALSE(test, h->microphone);
}

/*
 * Without a protected link it plays, but its microphone is turned off and stays
 * off.
 */
static void ruxc_hs_microphone_off(struct kunit *test)
{
	struct ruxc_hs_allowed allowed = hs_test_all;
	struct ruxc_headset h;
	int i;

	allowed.microphone = false;
	hs_test_new_keyless(test, &h, &allowed, true);
	/* Its speaker (50) stays. */
	HS_STEP(&h, 500, "08:0305323200000000");
	HS_STEP(&h, 500, "wait 0");
	KUNIT_EXPECT_EQ(test, h.volume.flags, 0x85);
	KUNIT_EXPECT_EQ(test, h.volume.speaker, 0xb2);
	KUNIT_EXPECT_EQ(test, h.volume.mic, 0);
	HS_TELL(&h, 3, 0x85, 0xb2, 0xb2, 0x80, 0x80, 0, 0);
	HS_STEP(&h, 500, "wait 0");

	/* A program: louder, and the microphone on. */
	hs_test_want(&h, 0xf, 60, 100, false);
	HS_STEP(&h, 500, "08:03053c3200000000");
	HS_TELL(&h, 3, 0x85, 0xbc, 0xb2, 0x80, 0x80, 0, 0);
	hs_test_want(&h, RUXC_HS_SET_MIC | RUXC_HS_SET_MIC_MUTED, 0, 100,
		     false);
	HS_STEP(&h, 500, "wait 0");

	/* One that turns it on again is told a few times, not for ever. */
	for (i = 0; i < 10; i++) {
		HS_TELL(&h, 3, 0x84, 0xb2, 0xb2, 0xe4, 0x80, 0, 0);
		HS_STEP(&h, 500, i < 3 ? "08:0305323200000000" : "wait 0");
	}

	/* No report at all: xone's levels. */
	hs_test_new_keyless(test, &h, &allowed, false);
	HS_STEP(&h, 500, "08:0305643200000000");
	HS_STEP(&h, 500, "wait 0");

	/* Those that play nothing without authentication. */
	ruxc_hs_init(&h, 0, 0x1532, 0x0a16, NULL, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_hs_plays_without_key(&h));
	ruxc_hs_restart(&h);
	KUNIT_EXPECT_FALSE(test, ruxc_hs_plays_without_key(&h));
	ruxc_hs_init(&h, 0, 0x2f12, 0x0023, NULL, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_hs_plays_without_key(&h));
}
