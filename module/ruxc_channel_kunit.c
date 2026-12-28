// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * KUnit tests for ruxc_channel.c, included by ruxc_kunit.c: the channel
 * policy against a receiver with a clock, whose sends, writes and reads can
 * fail. They follow the unit tests of ruxone's module/channel.rs.
 */
#include "ruxc_channel.c"

#define RIG_LOG		64
/* Start of the receiver clock: its low word wraps during the tests. */
#define RIG_START_US	0xffff0000ULL

/* A channel as a set bit: table indexes, 165 is the last. */
#define CH36		3
#define CH161		10
#define CH165		11

struct rig {
	struct ruxc_dev xd;
	struct ruxc_channel_context context;
	u64 us;			/* the clock; a register read takes read_us */
	u64 read_us;
	u32 busy_us;		/* of 100000 */
	u64 fail_us;		/* what a failed MCU command takes */
	int fail_mcu_after;	/* MCU commands that still work, or -1 */
	bool fail_read;		/* register reads */
	int fail_tell;		/* this notice fails (index in told), or -1 */
	u16 elsewhere;
	u16 late;		/* taken by another receiver after a look */
	int ntaken, nbeacons, ntold, ntunes, ntimed, nmoved;
	u16 taken[RIG_LOG];
	struct {
		u8 channel;
		bool pair, switching;
		u8 alt[3];
	} beacons[RIG_LOG];
	struct {
		u8 wcid, cmd;
		u8 data[RUXC_CLIENT_SWITCH_LEN];
	} told[RIG_LOG];
	int tunes[RIG_LOG];
	int timed_to;
	u32 timed_low, timed_delay;
};

static struct rig *rig_of(struct ruxc_dev *xd)
{
	return container_of(xd, struct rig, xd);
}

/* ---- the driver as the policy sees it ---- */

u64 ruxc_now_ms(struct ruxc_dev *xd)
{
	return div_u64(rig_of(xd)->us, 1000);
}

int ruxc_read_load(struct ruxc_dev *xd, u32 *idle, u32 *busy, u32 *cca)
{
	struct rig *r = rig_of(xd);

	r->us += 3 * r->read_us;
	if (r->fail_read)
		return -EIO;
	*idle = 100000 - r->busy_us;
	*busy = r->busy_us;
	*cca = 0;
	return 0;
}

int ruxc_read_tsf(struct ruxc_dev *xd, u64 *tsf)
{
	struct rig *r = rig_of(xd);

	r->us += 3 * r->read_us;
	if (r->fail_read)
		return -EIO;
	*tsf = r->us;
	return 0;
}

static int rig_mcu(struct rig *r)
{
	if (!r->fail_mcu_after) {
		r->us += r->fail_us;
		return -ETIMEDOUT;
	}
	if (r->fail_mcu_after > 0)
		r->fail_mcu_after--;
	return 0;
}

int ruxc_update_beacon(struct ruxc_dev *xd, bool pair, bool switching,
		       const u8 *alt)
{
	struct rig *r = rig_of(xd);
	int i = r->nbeacons, err = rig_mcu(r);

	if (err || i >= RIG_LOG)
		return err;
	r->beacons[i].channel = number(xd->radio.cur);
	r->beacons[i].pair = pair;
	r->beacons[i].switching = switching;
	memcpy(r->beacons[i].alt, alt, 3);
	r->nbeacons++;
	return 0;
}

int ruxc_tune(struct ruxc_dev *xd, int index)
{
	struct rig *r = rig_of(xd);
	int err = rig_mcu(r);

	if (!err && r->ntunes < RIG_LOG)
		r->tunes[r->ntunes++] = index;
	return err;
}

int ruxc_schedule_switch(struct ruxc_dev *xd, int index, u32 tsf_low,
			 u32 delay_us)
{
	struct rig *r = rig_of(xd);

	r->ntimed++;
	r->timed_to = index;
	r->timed_low = tsf_low;
	r->timed_delay = delay_us;
	return rig_mcu(r);
}

int ruxc_tell_client(struct ruxc_dev *xd, u8 wcid, u8 cmd, const u8 *data,
		     size_t len)
{
	struct rig *r = rig_of(xd);
	int i = r->ntold;

	if (r->fail_tell == i) {
		r->fail_tell = -1;
		return -EIO;
	}
	if (i >= RIG_LOG)
		return 0;
	r->told[i].wcid = wcid;
	r->told[i].cmd = cmd;
	memcpy(r->told[i].data, data, len);
	r->ntold++;
	return 0;
}

u16 ruxc_channels_elsewhere(struct ruxc_dev *xd)
{
	return rig_of(xd)->elsewhere;
}

bool ruxc_take_channels(struct ruxc_dev *xd, u16 channels, u16 seen)
{
	struct rig *r = rig_of(xd);

	r->elsewhere |= r->late;
	r->late = 0;
	if (r->elsewhere & ~seen & channels)
		return false;
	if (r->ntaken < RIG_LOG)
		r->taken[r->ntaken++] = channels;
	return true;
}

void ruxc_moved(struct ruxc_dev *xd)
{
	rig_of(xd)->nmoved++;
}

/* ---- rig ---- */

/* On 165, every channel quiet at the start, @pads controllers linked. */
static struct rig *rig_new(struct kunit *test, int pads)
{
	struct rig *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);
	static const u8 alt[] = { 161, 157, 6 };

	KUNIT_ASSERT_NOT_NULL(test, r);
	r->us = RIG_START_US;
	r->read_us = 500;
	r->busy_us = 50000;
	r->fail_mcu_after = -1;
	r->fail_tell = -1;
	r->xd.radio.cur = CH165;
	r->xd.radio.surveyed = true;
	memcpy(r->xd.radio.alt, alt, sizeof(alt));
	r->context.clients = BIT(pads) - 1;
	r->context.linked = r->context.clients;
	r->context.allowed = true;
	ruxc_channel_init(&r->xd, NULL, 0);
	return r;
}

static u64 rig_step(struct rig *r)
{
	return ruxc_channel_step(&r->xd, &r->context);
}

/* Pass @ms and step. */
static u64 rig_after(struct rig *r, u64 ms)
{
	r->us += ms * 1000;
	return rig_step(r);
}

/* Forget what was sent so far. */
static void rig_clear(struct rig *r)
{
	r->ntaken = 0;
	r->nbeacons = 0;
	r->ntold = 0;
	r->ntunes = 0;
	r->ntimed = 0;
}

/* Two busy samples, the survey of 161 answered as empty. */
static void rig_ready_to_move(struct kunit *test, struct rig *r)
{
	KUNIT_EXPECT_GT(test, rig_step(r) + 5, (u64)SAMPLE_MS);
	rig_after(r, SAMPLE_MS);
	KUNIT_ASSERT_EQ(test, r->ntold, 1);
	KUNIT_EXPECT_EQ(test, r->told[0].cmd, RUXC_CLIENT_SURVEY);
	KUNIT_EXPECT_EQ(test, r->told[0].wcid, 1);
	KUNIT_EXPECT_EQ(test, r->told[0].data[0], 161);
	ruxc_channel_surveyed(&r->xd, 1, 161, 0);
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_FALSE(test, r->xd.s.channel.move.on);
	rig_clear(r);
}

static void expect_alt(struct kunit *test, const u8 *alt, u8 a, u8 b, u8 c)
{
	KUNIT_EXPECT_EQ(test, alt[0], a);
	KUNIT_EXPECT_EQ(test, alt[1], b);
	KUNIT_EXPECT_EQ(test, alt[2], c);
}

/* ---- cases ---- */

static void ruxc_ch_move(struct kunit *test)
{
	struct rig *r = rig_new(test, 2);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 wait, target, sent[2];
	int i;

	rig_ready_to_move(test, r);
	wait = rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_GE(test, wait, 200);
	KUNIT_EXPECT_LE(test, wait, 226);

	/* The switch flag on the old channel, with the new alternates. */
	KUNIT_ASSERT_EQ(test, r->nbeacons, 1);
	KUNIT_EXPECT_TRUE(test, r->beacons[0].switching);
	KUNIT_EXPECT_EQ(test, r->beacons[0].channel, 165);
	expect_alt(test, r->beacons[0].alt, 149, 153, 157);

	/* Both got the same channel and time, each with its own "now". */
	KUNIT_ASSERT_EQ(test, r->ntold, 2);
	target = get_unaligned_le64(r->told[0].data + 9);
	KUNIT_EXPECT_GT(test, target, 1ULL << 32);
	for (i = 0; i < 2; i++) {
		KUNIT_EXPECT_EQ(test, r->told[i].wcid, i + 1);
		KUNIT_EXPECT_EQ(test, r->told[i].cmd, RUXC_CLIENT_SWITCH);
		KUNIT_EXPECT_EQ(test, r->told[i].data[8], 161);
		KUNIT_EXPECT_EQ(test, r->told[i].data[17], 0);
		KUNIT_EXPECT_EQ(test, get_unaligned_le64(r->told[i].data + 9),
				target);
		sent[i] = get_unaligned_le64(r->told[i].data);
	}
	KUNIT_EXPECT_LT(test, sent[0], sent[1]);
	KUNIT_EXPECT_GE(test, target - sent[1], (u64)MIN_LEAD_US);

	/* One timed command for that time. */
	KUNIT_EXPECT_EQ(test, r->ntimed, 1);
	KUNIT_EXPECT_EQ(test, r->timed_to, CH161);
	KUNIT_EXPECT_EQ(test, (u32)(r->timed_low + r->timed_delay), (u32)target);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH165);
	KUNIT_EXPECT_EQ(test, r->taken[0], BIT(CH165) | BIT(CH161));

	/* Nothing is sent around the switch; before it nothing happens. */
	KUNIT_EXPECT_EQ(test, ruxc_channel_hold(&r->xd), 0);
	r->us += (wait - 60) * 1000;
	KUNIT_EXPECT_EQ(test, ruxc_channel_hold(&r->xd), 0);
	r->us += 10000;
	KUNIT_EXPECT_GT(test, ruxc_channel_hold(&r->xd), 0);
	KUNIT_EXPECT_GT(test, rig_after(r, 49), 0);
	KUNIT_EXPECT_EQ(test, ruxc_channel_hold(&r->xd), 1);
	KUNIT_EXPECT_EQ(test, r->ntunes, 0);
	rig_after(r, 1);
	KUNIT_EXPECT_EQ(test, ruxc_channel_hold(&r->xd), 0);
	KUNIT_ASSERT_EQ(test, r->ntunes, 1);
	KUNIT_EXPECT_EQ(test, r->tunes[0], CH161);
	KUNIT_ASSERT_EQ(test, r->nbeacons, 2);
	KUNIT_EXPECT_FALSE(test, r->beacons[1].switching);
	KUNIT_EXPECT_EQ(test, r->beacons[1].channel, 161);
	expect_alt(test, r->beacons[1].alt, 149, 153, 157);
	expect_alt(test, r->xd.radio.alt, 149, 153, 157);
	KUNIT_EXPECT_EQ(test, r->taken[1], BIT(CH161));
	KUNIT_EXPECT_EQ(test, r->nmoved, 1);

	/* One is heard; the other stays silent, which is said once. */
	rig_after(r, 40);
	ruxc_channel_heard(&r->xd, 1);
	KUNIT_EXPECT_EQ(test, p->followed, 1);
	r->busy_us = 0;
	rig_after(r, HEARD_MS);
	KUNIT_EXPECT_TRUE(test, p->watch.said);
	KUNIT_EXPECT_EQ(test, p->watch.silent, BIT(1));
	ruxc_channel_heard(&r->xd, 2);
	ruxc_channel_heard(&r->xd, 2);
	KUNIT_EXPECT_EQ(test, p->followed, 2);
	KUNIT_EXPECT_FALSE(test, p->watch.on);
	KUNIT_EXPECT_EQ(test, p->moves, 1);
	KUNIT_EXPECT_EQ(test, p->lost, 0);
}

/* Step to the next survey and answer it; returns the channel asked about. */
static u8 rig_answer(struct kunit *test, struct rig *r, u8 full1, u8 full2)
{
	struct ruxc_policy *p = &r->xd.s.channel;
	u8 channel;
	int i;

	for (i = 0; i < 4; i++) {
		rig_after(r, SAMPLE_MS);
		if (!p->survey.on)
			continue;
		channel = number(p->survey.channel);
		ruxc_channel_surveyed(&r->xd, p->survey.wcid, channel,
				      channel == full1 || channel == full2 ?
				      3 : 0);
		rig_step(r);
		return channel;
	}
	KUNIT_FAIL(test, "no survey");
	return 0;
}

static void ruxc_ch_refresh(struct kunit *test)
{
	struct rig *r = rig_new(test, 2);
	u16 seen = 0;
	u64 begin;
	int i, written;
	u8 alt[3];

	r->busy_us = 0;
	/* 157 was busy at the start: never asked about nor advertised. */
	r->xd.radio.loads[9] = 50000;
	r->xd.radio.alt[1] = 153;
	rig_step(r);
	begin = ruxc_now_ms(&r->xd);
	/* Networks on 161 and 153: both go, unknown channels come in. */
	KUNIT_EXPECT_EQ(test, rig_answer(test, r, 161, 153), 161);
	KUNIT_ASSERT_EQ(test, r->nbeacons, 1);
	KUNIT_EXPECT_FALSE(test, r->beacons[0].switching);
	KUNIT_EXPECT_FALSE(test, r->beacons[0].pair);
	KUNIT_EXPECT_EQ(test, r->beacons[0].channel, 165);
	expect_alt(test, r->beacons[0].alt, 149, 153, 36);
	KUNIT_EXPECT_EQ(test, rig_answer(test, r, 161, 153), 149);
	written = r->nbeacons;
	KUNIT_EXPECT_EQ(test, rig_answer(test, r, 161, 153), 153);
	expect_alt(test, r->xd.radio.alt, 149, 36, 40);
	KUNIT_EXPECT_EQ(test, r->nbeacons, written + 1);
	/* Every quiet channel in turn, 10 s apart, 2.4 GHz too. */
	for (i = 0; i < 7; i++)
		seen |= BIT(ruxc_channel_find(rig_answer(test, r, 161, 153)));
	KUNIT_EXPECT_EQ(test, seen, 0x7f);
	KUNIT_EXPECT_GE(test, ruxc_now_ms(&r->xd) - begin, 95000);
	KUNIT_EXPECT_LT(test, ruxc_now_ms(&r->xd) - begin, 96000);
	/* The same answers again: nothing to write, also after 2 minutes. */
	memcpy(alt, r->xd.radio.alt, sizeof(alt));
	written = r->nbeacons;
	for (i = 0; i < 20; i++)
		rig_answer(test, r, 161, 153);
	KUNIT_EXPECT_MEMEQ(test, r->xd.radio.alt, alt, sizeof(alt));
	KUNIT_EXPECT_EQ(test, r->nbeacons, written);
	KUNIT_EXPECT_EQ(test, r->xd.s.channel.moves, 0);
}

static void ruxc_ch_taken_meanwhile(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;
	int i, to;

	rig_ready_to_move(test, r);
	/* 161 goes to another receiver at this moment. */
	r->late = BIT(CH161);
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_FALSE(test, p->move.on);
	KUNIT_EXPECT_EQ(test, r->ntaken, 0);
	KUNIT_EXPECT_EQ(test, r->nbeacons, 0);
	/* Then it is no longer advertised, asked about or moved to. */
	rig_step(r);
	expect_alt(test, r->xd.radio.alt, 149, 153, 157);
	for (i = 0; i < 40 && !p->move.on; i++) {
		rig_after(r, SAMPLE_MS);
		if (!p->survey.on)
			continue;
		KUNIT_EXPECT_NE(test, p->survey.channel, CH161);
		ruxc_channel_surveyed(&r->xd, p->survey.wcid,
				      number(p->survey.channel), 0);
	}
	KUNIT_ASSERT_TRUE(test, p->move.on);
	to = p->move.to;
	KUNIT_EXPECT_GE(test, to, 7);
	KUNIT_EXPECT_LE(test, to, 9);
	KUNIT_ASSERT_EQ(test, r->ntaken, 1);
	KUNIT_EXPECT_EQ(test, r->taken[0], BIT(CH165) | BIT(to));
	rig_after(r, 300);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, to);
	KUNIT_ASSERT_EQ(test, r->ntaken, 2);
	KUNIT_EXPECT_EQ(test, r->taken[1], BIT(to));
}

/* Other receivers' channels: never a destination, advertised last. */
static void ruxc_ch_others(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	int i;

	/*
	 * 161 was just found empty; then everything but 36 is taken, so
	 * that 161 stays advertised.
	 */
	rig_ready_to_move(test, r);
	r->elsewhere = 0xfff & ~(BIT(CH165) | BIT(CH36));
	for (i = 0; i < 20; i++) {
		rig_after(r, SAMPLE_MS);
		KUNIT_EXPECT_FALSE(test, r->xd.s.channel.move.on);
	}
	KUNIT_EXPECT_EQ(test, r->ntaken, 0);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH165);
	KUNIT_EXPECT_EQ(test, r->xd.radio.alt[0], 36);

	/* Without controllers too, and back when the other one leaves. */
	r = rig_new(test, 0);
	r->elsewhere = BIT(CH161);
	KUNIT_EXPECT_EQ(test, rig_step(r), 0);
	expect_alt(test, r->xd.radio.alt, 149, 153, 157);
	r->elsewhere = 0;
	rig_step(r);
	expect_alt(test, r->xd.radio.alt, 149, 153, 157);
	r->elsewhere = BIT(7);
	rig_step(r);
	expect_alt(test, r->xd.radio.alt, 153, 157, 161);
}

static void ruxc_ch_given_up(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 wait;

	/* No notice goes out: stays, flag and channel taken back. */
	rig_ready_to_move(test, r);
	r->fail_tell = 0;
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_FALSE(test, p->move.on);
	KUNIT_ASSERT_EQ(test, r->nbeacons, 2);
	KUNIT_EXPECT_FALSE(test, r->beacons[1].switching);
	expect_alt(test, r->beacons[1].alt, 161, 149, 153);
	KUNIT_ASSERT_EQ(test, r->ntaken, 2);
	KUNIT_EXPECT_EQ(test, r->taken[1], BIT(CH165));
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH165);
	KUNIT_EXPECT_EQ(test, r->ntimed, 0);
	KUNIT_EXPECT_FALSE(test, p->unsure);

	/* Register reads too slow for any notice. */
	r = rig_new(test, 1);
	rig_ready_to_move(test, r);
	r->read_us = 60000;
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_FALSE(test, r->xd.s.channel.move.on);
	KUNIT_EXPECT_EQ(test, r->ntimed, 0);

	/* The second of two fails: the move goes on, its loss is no loss. */
	r = rig_new(test, 2);
	rig_ready_to_move(test, r);
	r->fail_tell = 1;
	wait = rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, r->xd.s.channel.move.told, BIT(0));
	rig_after(r, wait);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH161);
	ruxc_channel_gone(&r->xd, 2);
	KUNIT_EXPECT_EQ(test, r->xd.s.channel.lost, 0);
}

/* A switch flag that could not be taken back is taken back later. */
static void ruxc_ch_flag_left(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 wait;

	rig_ready_to_move(test, r);
	r->fail_tell = 0;
	r->fail_mcu_after = 1;
	rig_after(r, SAMPLE_MS);
	KUNIT_ASSERT_EQ(test, r->nbeacons, 1);
	KUNIT_EXPECT_TRUE(test, r->beacons[0].switching);
	KUNIT_EXPECT_FALSE(test, p->move.on);
	KUNIT_EXPECT_TRUE(test, p->unsure);
	/* Busy and the gap over, but no move from an unknown list. */
	p->next_move = 0;
	p->busy_samples = BUSY_SAMPLES;
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_FALSE(test, p->move.on);
	KUNIT_EXPECT_EQ(test, r->nbeacons, 1);
	/* Also once the controller has left, without another event. */
	r->context.clients = 0;
	r->context.linked = 0;
	r->fail_mcu_after = -1;
	wait = rig_step(r);
	KUNIT_EXPECT_GT(test, wait, 0);
	KUNIT_EXPECT_LE(test, wait, REWRITE_MS - SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, rig_after(r, wait), 0);
	KUNIT_ASSERT_EQ(test, r->nbeacons, 2);
	KUNIT_EXPECT_FALSE(test, r->beacons[1].switching);
	KUNIT_EXPECT_FALSE(test, p->unsure);
}

static void ruxc_ch_failed_refresh(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 begin;
	int i;

	r->busy_us = 0;
	rig_step(r);
	rig_after(r, SAMPLE_MS);
	/* An unanswered command takes 3 s; the gap starts after it. */
	r->fail_mcu_after = 0;
	r->fail_us = 3000000;
	ruxc_channel_surveyed(&r->xd, 1, 161, 3);
	begin = ruxc_now_ms(&r->xd);
	rig_step(r);
	KUNIT_EXPECT_EQ(test, ruxc_now_ms(&r->xd) - begin, 3000);
	for (i = 0; i < 9; i++)
		rig_after(r, 1000);
	KUNIT_EXPECT_LT(test, ruxc_now_ms(&r->xd) - begin, 12100);
	rig_after(r, 1000);
	KUNIT_EXPECT_GE(test, ruxc_now_ms(&r->xd) - begin, 16000);
	expect_alt(test, r->xd.radio.alt, 161, 157, 6);
	/* Not in a pairing window, whose beacon has its own flag. */
	r->fail_mcu_after = -1;
	r->xd.s.pairing = true;
	rig_after(r, REWRITE_MS);
	KUNIT_EXPECT_EQ(test, r->nbeacons, 0);
	r->xd.s.pairing = false;
	rig_after(r, RETRY_MS);
	KUNIT_EXPECT_EQ(test, r->nbeacons, 1);
	expect_alt(test, r->xd.radio.alt, 149, 153, 157);
	/* A failed write may have arrived: even the old list is written. */
	p->unsure = true;
	rig_after(r, RETRY_MS);
	KUNIT_EXPECT_EQ(test, r->nbeacons, 2);
}

static void ruxc_ch_stays(struct kunit *test)
{
	static const u8 want[][2] = {
		{ 1, 161 }, { 2, 157 }, { 1, 161 }, { 2, 157 },
	};
	struct rig *r = rig_new(test, 2);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 now;
	int i;

	/* All but 157 and 161 busy; 2.4 GHz is no place to go. */
	for (i = RUXC_FIRST_5GHZ; i < RUXC_CHANNELS; i++)
		r->xd.radio.loads[i] = i == 9 || i == 10 ? 0 : 50000;
	rig_step(r);
	for (i = 0; i < ARRAY_SIZE(want); i++) {
		rig_after(r, SAMPLE_MS);
		KUNIT_EXPECT_EQ(test, r->told[i].wcid, want[i][0]);
		KUNIT_EXPECT_EQ(test, r->told[i].data[0], want[i][1]);
		/* Another slot's or channel's reply, and a network found. */
		ruxc_channel_surveyed(&r->xd, 3 - want[i][0], want[i][1], 0);
		ruxc_channel_surveyed(&r->xd, want[i][0], 153, 0);
		ruxc_channel_surveyed(&r->xd, want[i][0], want[i][1], 1);
	}
	KUNIT_EXPECT_FALSE(test, p->move.on);
	KUNIT_EXPECT_GT(test, p->next_staying, 0);
	/* A late reply does not count either. */
	rig_after(r, SAMPLE_MS);
	r->us += (SURVEY_WAIT_MS + 1) * 1000;
	ruxc_channel_surveyed(&r->xd, 1, 161, 0);
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_FALSE(test, p->move.on);
	/* An empty 2.4 GHz channel is advertised, but no destination. */
	r->xd.radio.alt[2] = 6;
	p->networks[1].known = true;
	p->networks[1].count = 0;
	p->networks[1].at = ruxc_now_ms(&r->xd) + SURVEY_VALID_MS;
	for (i = 0; i < 4; i++)
		rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_GE(test, p->busy_samples, BUSY_SAMPLES);
	KUNIT_EXPECT_FALSE(test, p->move.on);
	/* Nor one that is too old. */
	rig_after(r, SAMPLE_MS);
	KUNIT_ASSERT_TRUE(test, p->survey.on);
	i = p->survey.channel;
	ruxc_channel_surveyed(&r->xd, p->survey.wcid, number(i), 0);
	now = ruxc_now_ms(&r->xd);
	KUNIT_EXPECT_EQ(test, destination(&r->xd, now + SURVEY_VALID_MS - 10), i);
	KUNIT_EXPECT_EQ(test, destination(&r->xd, now + SURVEY_VALID_MS + 10), -1);
}

static void ruxc_ch_starts_over(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;

	rig_ready_to_move(test, r);
	/* A quiet sample in between. */
	r->busy_us = 34000;
	rig_after(r, SAMPLE_MS);
	r->busy_us = 50000;
	rig_after(r, SAMPLE_MS);
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, p->busy_samples, 2);
	/* A controller still joining: no samples at all. */
	r->context.linked = 0;
	KUNIT_EXPECT_EQ(test, rig_after(r, SAMPLE_MS), 0);
	r->context.linked = 1;
	KUNIT_EXPECT_GT(test, rig_step(r) + 5, (u64)SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, p->busy_samples, 0);
	/* A reading that fails. */
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, p->busy_samples, 1);
	r->fail_read = true;
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, p->busy_samples, 0);
	r->fail_read = false;
	/* A shutdown, pairing or a fixed channel: the same. */
	r->context.allowed = false;
	KUNIT_EXPECT_EQ(test, rig_after(r, SAMPLE_MS), 0);
	r->context.allowed = true;
	r->xd.s.pairing = true;
	KUNIT_EXPECT_EQ(test, rig_after(r, SAMPLE_MS), 0);
	r->xd.s.pairing = false;
	KUNIT_EXPECT_GT(test, rig_after(r, SAMPLE_MS), 0);
	r->xd.radio.surveyed = false;
	KUNIT_EXPECT_EQ(test, rig_after(r, SAMPLE_MS), 0);
}

/* Once a controller was told, the receiver follows until it works. */
static void ruxc_ch_follows(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 wait;

	rig_ready_to_move(test, r);
	wait = rig_after(r, SAMPLE_MS);
	/* A shutdown begins and the MCU does not answer. */
	r->context.allowed = false;
	r->fail_mcu_after = 0;
	KUNIT_EXPECT_EQ(test, rig_after(r, wait), RETRY_MS);
	KUNIT_EXPECT_EQ(test, ruxc_channel_hold(&r->xd), 0);
	/* Also shortly before the next try. */
	r->us += (RETRY_MS - 5) * 1000;
	KUNIT_EXPECT_EQ(test, ruxc_channel_hold(&r->xd), 0);
	KUNIT_EXPECT_EQ(test, rig_after(r, 5), RETRY_MS);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH165);
	/* Only the old and the new channel together are free to others. */
	KUNIT_EXPECT_EQ(test, r->ntaken, 1);
	/* A pairing window opened meanwhile stays in the beacon. */
	r->fail_mcu_after = -1;
	r->xd.s.pairing = true;
	rig_after(r, RETRY_MS);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH161);
	KUNIT_EXPECT_TRUE(test, r->beacons[r->nbeacons - 1].pair);
	KUNIT_EXPECT_EQ(test, r->beacons[r->nbeacons - 1].channel, 161);
	KUNIT_EXPECT_EQ(test, p->moves, 1);
}

static void ruxc_ch_losses(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;
	u64 wait, moved, gap;
	int i, early;

	/* The new channel is as busy: on to the next once the gap is over. */
	rig_ready_to_move(test, r);
	wait = rig_after(r, SAMPLE_MS);
	rig_after(r, wait);
	moved = ruxc_now_ms(&r->xd);
	ruxc_channel_heard(&r->xd, 1);
	for (i = 0; i < 30 && !p->move.on; i++) {
		rig_after(r, rig_step(r));
		if (p->survey.on)
			ruxc_channel_surveyed(&r->xd, 1,
					      number(p->survey.channel), 0);
	}
	KUNIT_ASSERT_TRUE(test, p->move.on);
	gap = ruxc_now_ms(&r->xd) - moved;
	KUNIT_EXPECT_GE(test, gap, MOVE_GAP_MS - 300);
	KUNIT_EXPECT_LT(test, gap, MOVE_GAP_MS + SAMPLE_MS);
	KUNIT_EXPECT_LT(test, p->move.to, CH161);
	/* Lost after the switch: the next move waits longer. */
	rig_after(r, 300);
	ruxc_channel_gone(&r->xd, 1);
	KUNIT_EXPECT_EQ(test, p->lost, 1);
	KUNIT_EXPECT_EQ(test, p->next_move,
			ruxc_now_ms(&r->xd) + FAILED_GAP_MS);
	ruxc_channel_gone(&r->xd, 1);
	KUNIT_EXPECT_EQ(test, p->lost, 1);

	/* A loss counts from the switch itself on. */
	for (early = 0; early <= 5; early += 5) {
		r = rig_new(test, 1);
		p = &r->xd.s.channel;
		rig_ready_to_move(test, r);
		wait = rig_after(r, SAMPLE_MS);
		rig_after(r, wait - SETTLE_MS - early);
		KUNIT_EXPECT_FALSE(test, p->move.tuned);
		ruxc_channel_gone(&r->xd, 1);
		KUNIT_EXPECT_EQ(test, p->lost, early ? 0 : 1);
	}

	/* Two told; before the switch a loss has another reason. */
	r = rig_new(test, 2);
	p = &r->xd.s.channel;
	rig_ready_to_move(test, r);
	wait = rig_after(r, SAMPLE_MS);
	gap = p->next_move;
	ruxc_channel_gone(&r->xd, 2);
	KUNIT_EXPECT_EQ(test, p->lost, 0);
	KUNIT_EXPECT_EQ(test, p->next_move, gap);
	/* While setting the channel fails, the controller is elsewhere. */
	r->fail_mcu_after = 0;
	rig_after(r, wait);
	r->us += 100000;
	ruxc_channel_gone(&r->xd, 1);
	KUNIT_EXPECT_EQ(test, p->lost, 1);
	r->fail_mcu_after = -1;
	rig_after(r, RETRY_MS);
	KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH161);
	KUNIT_EXPECT_FALSE(test, p->watch.on);
	KUNIT_EXPECT_EQ(test, p->lost, 1);

	/* One told to switch off, during or after the move, is no loss. */
	for (i = 0; i < 2; i++) {
		r = rig_new(test, 1);
		p = &r->xd.s.channel;
		rig_ready_to_move(test, r);
		wait = rig_after(r, SAMPLE_MS);
		if (!i)
			ruxc_channel_leaving(&r->xd, 1);
		rig_after(r, wait);
		KUNIT_EXPECT_EQ(test, p->watch.on, i == 1);
		ruxc_channel_leaving(&r->xd, 1);
		KUNIT_EXPECT_FALSE(test, p->watch.on);
		ruxc_channel_gone(&r->xd, 1);
		KUNIT_EXPECT_EQ(test, p->lost, 0);
		KUNIT_EXPECT_EQ(test, r->xd.radio.cur, CH161);
	}
}

/* A survey's own times, and one whose controller leaves. */
static void ruxc_ch_survey_times(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	struct ruxc_policy *p = &r->xd.s.channel;

	r->busy_us = 0;
	rig_step(r);
	rig_after(r, SAMPLE_MS);
	ruxc_channel_surveyed(&r->xd, 1, 161, 3);
	r->fail_mcu_after = 0;
	r->fail_us = 3000000;
	/* The write (3 s), a reading and a survey are due at once. */
	rig_after(r, ASK_MS);
	KUNIT_ASSERT_TRUE(test, p->survey.on);
	KUNIT_EXPECT_GT(test, p->survey.until + 10,
			ruxc_now_ms(&r->xd) + SURVEY_WAIT_MS);

	/* Another client in the slot does not answer for the one asked. */
	ruxc_channel_gone(&r->xd, 1);
	KUNIT_EXPECT_FALSE(test, p->survey.on);
}

static void ruxc_ch_pretend(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);

	r->busy_us = 0;
	ruxc_channel_init(&r->xd, NULL, 60000);
	rig_step(r);
	rig_after(r, SAMPLE_MS);
	KUNIT_EXPECT_EQ(test, r->xd.s.channel.busy_samples, 1);
	KUNIT_EXPECT_EQ(test, r->xd.radio.loads[CH165], 60000);
}

/* A receiver that started on a 2.4 GHz channel stays there. */
static void ruxc_ch_from_2ghz(struct kunit *test)
{
	struct rig *r = rig_new(test, 1);
	int i;

	r->xd.radio.cur = 0;
	for (i = 0; i < 12; i++) {
		rig_after(r, SAMPLE_MS);
		if (r->xd.s.channel.survey.on)
			ruxc_channel_surveyed(&r->xd, 1,
					      number(r->xd.s.channel.survey.channel),
					      0);
	}
	KUNIT_EXPECT_GE(test, r->xd.s.channel.busy_samples, BUSY_SAMPLES);
	KUNIT_EXPECT_FALSE(test, r->xd.s.channel.move.on);
	KUNIT_EXPECT_EQ(test, r->ntimed, 0);
}

static struct kunit_case ruxc_channel_cases[] = {
	KUNIT_CASE(ruxc_ch_move),
	KUNIT_CASE(ruxc_ch_refresh),
	KUNIT_CASE(ruxc_ch_taken_meanwhile),
	KUNIT_CASE(ruxc_ch_others),
	KUNIT_CASE(ruxc_ch_given_up),
	KUNIT_CASE(ruxc_ch_flag_left),
	KUNIT_CASE(ruxc_ch_failed_refresh),
	KUNIT_CASE(ruxc_ch_stays),
	KUNIT_CASE(ruxc_ch_starts_over),
	KUNIT_CASE(ruxc_ch_follows),
	KUNIT_CASE(ruxc_ch_losses),
	KUNIT_CASE(ruxc_ch_survey_times),
	KUNIT_CASE(ruxc_ch_from_2ghz),
	KUNIT_CASE(ruxc_ch_pretend),
	{ }
};

static struct kunit_suite ruxc_channel_suite = {
	.name = "ruxc_channel",
	.test_cases = ruxc_channel_cases,
};
