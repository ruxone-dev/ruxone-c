// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Moving to another channel while the current one stays busy.
 *
 * Only with the automatic channel choice, and only while every client is an
 * authenticated controller with an encrypted link. Every 5 s the radio's
 * channel counters are read. Every 10 s, and at every reading while the
 * channel is busy, one controller is asked which networks it sees on one of
 * the channels that were quiet when last measured. The answers rank the
 * alternates advertised in the beacon, which is written again when the list
 * changes. After three busy samples in a row the receiver moves to an
 * advertised alternate on which a controller found no network. Otherwise it
 * stays.
 *
 * Channels that the driver's other receivers use are never a destination
 * and are advertised last. A receiver takes the new channel before it tells
 * anyone, so that two of them cannot move to the same one.
 *
 * The move follows Windows (USB capture): the beacon's switch flag, a notice
 * with one common receiver time to every controller, and a timed switch
 * command. Once a controller was told, the receiver goes to the new channel
 * whatever fails in between, since that is where the controller will be. A
 * controller that does not follow is left to the firmware, which reports it
 * lost; it then joins again like after any loss, and the next move waits
 * longer. Ported from the Rust module ruxone (module/channel.rs), which has
 * it from ruxone-us; see NOTICE.md. Covered by ruxc_channel_kunit.c.
 */
#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/minmax.h>
#include <linux/string.h>

#include "ruxc.h"

/* Time between two readings of the channel counters. */
#define SAMPLE_MS	5000
/* Busy share from which a sample counts, and such samples before a move. */
#define BUSY_LOAD	35000
#define BUSY_SAMPLES	3
/*
 * Time between two surveys while the channel is not busy; then every
 * channel's result is replaced before it is too old.
 */
#define ASK_MS		10000
/*
 * From a failed write of the alternates to the next try. One that the MCU
 * does not answer takes seconds.
 */
#define REWRITE_MS	10000
/* How long a survey reply is awaited, and how long it counts. */
#define SURVEY_WAIT_MS	1000
#define SURVEY_VALID_MS	120000
/* From the first notice to the switch, in receiver time. */
#define LEAD_US		200000
/* Least time before the switch for a notice or the timed command. */
#define MIN_LEAD_US	25000
/* From the planned switch until the channel is set once more. */
#define SETTLE_MS	26
/* Nothing is sent to the controllers from this long before the switch. */
#define QUIET_MS	30
/* Gap between two tries of a failed step after the switch. */
#define RETRY_MS	1000
/* When to say that a controller was not heard on the new channel. */
#define HEARD_MS	3000
/* Least time between two moves, and after one a controller did not follow. */
#define MOVE_GAP_MS	30000
#define FAILED_GAP_MS	600000

static u16 slot(u8 wcid)
{
	return wcid >= 1 && wcid <= RUXC_MAX_CLIENTS ? BIT(wcid - 1) : 0;
}

static u8 number(int index)
{
	return ruxc_channels[index].index;
}

/* The sooner of two waits; 0 is none. */
static u64 sooner(u64 a, u64 b)
{
	return a && b ? min(a, b) : a ?: b;
}

/* From @now until @at, at least 1 ms. */
static u64 until(u64 now, u64 at)
{
	return at > now ? at - now : 1;
}

/**
 * ruxc_channel_init() - nothing measured, nothing under way
 * @xd: device
 * @dev: for the log
 * @pretend: test only, a load (thousandths of a percent) to take for the
 *	current channel instead of the measured one; 0 to measure
 */
void ruxc_channel_init(struct ruxc_dev *xd, struct device *dev, u32 pretend)
{
	struct ruxc_policy *p = &xd->s.channel;

	memset(p, 0, sizeof(*p));
	p->dev = dev;
	p->pretend = pretend;
}

/**
 * ruxc_channel_hold() - is this the time around a switch?
 * @xd: device
 *
 * Around the switch nothing should go to the controllers.
 *
 * Return: how long still to wait in ms, or 0.
 */
u64 ruxc_channel_hold(struct ruxc_dev *xd)
{
	const struct ruxc_move *m = &xd->s.channel.move;
	u64 now;

	if (!m->on || m->tuned || m->failed)
		return 0;
	now = ruxc_now_ms(xd);
	if (now + QUIET_MS + SETTLE_MS < m->at)
		return 0;
	return until(now, m->at);
}

/* A survey reply of the controller in slot @wcid. */
void ruxc_channel_surveyed(struct ruxc_dev *xd, u8 wcid, u8 channel,
			   u8 networks)
{
	struct ruxc_policy *p = &xd->s.channel;
	u64 now = ruxc_now_ms(xd);
	int i = p->survey.channel;

	if (!p->survey.on || p->survey.wcid != wcid || number(i) != channel ||
	    now > p->survey.until)
		return;
	p->survey.on = false;
	p->networks[i].known = true;
	p->networks[i].at = now;
	p->networks[i].count = networks;
	p->refresh = true;
	dev_dbg(p->dev, "client %u: sees %u networks on channel %u\n", wcid,
		networks, channel);
}

/*
 * The answer to the switch notice. It changes nothing: the notice is out,
 * and the frames on the new channel tell who followed.
 */
void ruxc_channel_answered(struct ruxc_dev *xd, u8 wcid, u8 status,
			   u8 channel, u32 tsf_low)
{
	struct ruxc_policy *p = &xd->s.channel;

	if (p->move.on && number(p->move.to) == channel &&
	    (u32)p->move.target == tsf_low)
		dev_info_ratelimited(p->dev, "client %u: answered the channel move, status %u\n",
				     wcid, status);
}

/* An encrypted frame from slot @wcid, received after the last move. */
void ruxc_channel_heard(struct ruxc_dev *xd, u8 wcid)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_watch *w = &p->watch;

	if (!w->on || !(w->silent & slot(wcid)))
		return;
	w->silent &= ~slot(wcid);
	w->on = w->silent;
	p->followed++;
	dev_info(p->dev, "client %u: followed to channel %u (heard after %llu ms)\n",
		 wcid, w->channel, ruxc_now_ms(xd) - w->since);
}

static void did_not_follow(struct ruxc_policy *p, u8 wcid, u8 channel,
			   u64 now)
{
	p->lost++;
	p->next_move = now + FAILED_GAP_MS;
	dev_warn(p->dev, "client %u: did not follow to channel %u; no move for 10 minutes\n",
		 wcid, channel);
}

/* The client in slot @wcid is gone or starts over. */
void ruxc_channel_gone(struct ruxc_dev *xd, u8 wcid)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_move *m = &p->move;
	struct ruxc_watch *w = &p->watch;
	u64 now = ruxc_now_ms(xd);

	if (m->on) {
		/* Before the switch a loss has another reason. */
		if ((m->failed || m->tuned || now + SETTLE_MS >= m->at) &&
		    (m->told & slot(wcid)))
			did_not_follow(p, wcid, number(m->to), now);
		m->told &= ~slot(wcid);
	}
	if (p->survey.wcid == wcid)
		p->survey.on = false;
	if (w->on && (w->silent & slot(wcid))) {
		did_not_follow(p, wcid, w->channel, now);
		w->silent &= ~slot(wcid);
		w->on = w->silent;
	}
}

/*
 * The client in slot @wcid is told to switch off: from now on its silence
 * or loss is no sign that it did not follow a move.
 */
void ruxc_channel_leaving(struct ruxc_dev *xd, u8 wcid)
{
	struct ruxc_policy *p = &xd->s.channel;

	p->move.told &= ~slot(wcid);
	p->watch.silent &= ~slot(wcid);
	if (!p->watch.silent)
		p->watch.on = false;
}

/* Clear the counters (reading does) and sample from now on. */
static void start_sampling(struct ruxc_dev *xd, u64 now)
{
	struct ruxc_policy *p = &xd->s.channel;
	u32 idle, busy, cca;

	/* If this fails the first sample only covers more time. */
	ruxc_read_load(xd, &idle, &busy, &cca);
	p->busy_samples = 0;
	p->sampling = true;
	p->next_sample = now + SAMPLE_MS;
}

static void sample(struct ruxc_dev *xd, u64 now)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_radio *r = &xd->radio;
	u32 idle, busy, cca, load;
	int err;

	if (p->survey.on && now > p->survey.until)
		p->survey.on = false;
	err = ruxc_read_load(xd, &idle, &busy, &cca);
	if (err) {
		p->busy_samples = 0;
		dev_dbg(p->dev, "channel load not read (%d)\n", err);
		return;
	}
	if (p->pretend) {
		load = p->pretend;
	} else if (ruxc_busy_load(idle, busy, &load)) {
		p->busy_samples = 0;
		return;
	}
	r->loads[r->cur] = load;
	if (load < BUSY_LOAD) {
		p->busy_samples = 0;
		return;
	}
	if (p->busy_samples < U8_MAX)
		p->busy_samples++;
	dev_dbg(p->dev, "channel %u busy %u.%03u %%\n", number(r->cur),
		load / 1000, load % 1000);
}

/* Networks found on a channel if a controller looked lately, else -1. */
static int recent_networks(const struct ruxc_policy *p, int index, u64 now)
{
	if (!p->networks[index].known ||
	    now > p->networks[index].at + SURVEY_VALID_MS)
		return -1;
	return p->networks[index].count;
}

/* The alternates to advertise on @channel, by what is known now. */
static void rank_alternates(struct ruxc_dev *xd, int channel, u64 now, u8 *alt)
{
	const struct ruxc_policy *p = &xd->s.channel;
	u32 loads[RUXC_CHANNELS];
	u8 networks[RUXC_CHANNELS];
	int i, n;

	ruxc_count_elsewhere(xd->radio.loads, p->elsewhere, loads);
	for (i = 0; i < RUXC_CHANNELS; i++) {
		n = recent_networks(p, i, now);
		networks[i] = n < 0 ? RUXC_NETWORKS_UNKNOWN : n;
	}
	ruxc_alternates(loads, networks, p->elsewhere, channel, alt);
}

/*
 * Rank the alternates again and write the beacon if they changed. Only
 * outside a move and a pairing window, so both beacon flags are clear.
 */
static void advertise(struct ruxc_dev *xd)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_radio *r = &xd->radio;
	u8 alt[3];
	int err;

	rank_alternates(xd, r->cur, ruxc_now_ms(xd), alt);
	if (p->unsure || memcmp(alt, r->alt, sizeof(alt))) {
		err = ruxc_update_beacon(xd, false, false, alt);
		if (err) {
			/* From now on: the failed write took its time. */
			p->next_refresh = ruxc_now_ms(xd) + REWRITE_MS;
			if (!p->unsure && err != -ENODEV)
				dev_warn(p->dev, "advertising new alternates failed (%d), trying again\n",
					 err);
			p->unsure = true;
			return;
		}
		p->unsure = false;
		memcpy(r->alt, alt, sizeof(alt));
		p->refreshed++;
		dev_dbg(p->dev, "alternates now %u %u %u\n", alt[0], alt[1],
			alt[2]);
	}
	p->refresh = false;
}

/*
 * Not the operating channel nor another receiver's, and quiet when last
 * measured.
 */
static bool quiet(struct ruxc_dev *xd, int index)
{
	return index != xd->radio.cur &&
	       !(xd->s.channel.elsewhere & BIT(index)) &&
	       xd->radio.loads[index] <= RUXC_LOAD_PREFER_MAX;
}

/*
 * The first advertised quiet 5 GHz alternate on which a controller lately
 * found no network, or -1.
 */
static int destination(struct ruxc_dev *xd, u64 now)
{
	int i, n;

	if (xd->radio.cur < RUXC_FIRST_5GHZ)
		return -1;
	for (n = 0; n < 3; n++) {
		i = ruxc_channel_find(xd->radio.alt[n]);
		if (i >= RUXC_FIRST_5GHZ && quiet(xd, i) &&
		    !recent_networks(&xd->s.channel, i, now))
			return i;
	}
	return -1;
}

static int advertised(const struct ruxc_radio *r, int index)
{
	int n;

	for (n = 0; n < 3 && r->alt[n] != number(index); n++)
		;
	return n;
}

/*
 * Ask the next controller about the quiet channel asked about longest ago,
 * the advertised ones first; while the channel is busy only about 5 GHz
 * channels, where the receiver could go.
 */
static void ask(struct ruxc_dev *xd, u16 linked, u64 now)
{
	struct ruxc_policy *p = &xd->s.channel;
	u8 data[RUXC_CLIENT_SURVEY_LEN] = { };
	int i, err, best = -1;
	u8 wcid = p->last_wcid;

	for (i = p->busy_samples ? RUXC_FIRST_5GHZ : 0; i < RUXC_CHANNELS; i++)
		if (quiet(xd, i) &&
		    (best < 0 || p->asked[i] < p->asked[best] ||
		     (p->asked[i] == p->asked[best] &&
		      advertised(&xd->radio, i) < advertised(&xd->radio, best))))
			best = i;
	if (best < 0 || !linked)
		return;
	do {
		wcid = wcid % RUXC_MAX_CLIENTS + 1;
	} while (!(linked & slot(wcid)));

	p->last_wcid = wcid;
	p->asked[best] = now;
	p->next_ask = now + ASK_MS;
	data[0] = number(best);
	/* Before the send: a simulated controller answers at once. */
	p->survey.on = true;
	p->survey.wcid = wcid;
	p->survey.channel = best;
	p->survey.until = now + SURVEY_WAIT_MS;
	err = ruxc_tell_client(xd, wcid, RUXC_CLIENT_SURVEY, data,
			       sizeof(data));
	if (err) {
		p->survey.on = false;
		dev_dbg(p->dev, "client %u: survey not asked (%d)\n", wcid, err);
		return;
	}
	dev_dbg(p->dev, "client %u: asked to survey channel %u\n", wcid,
		data[0]);
}

/* Tell one controller to be on channel @to from @target on. */
static int tell_switch(struct ruxc_dev *xd, u8 wcid, int to, u64 target)
{
	u8 data[RUXC_CLIENT_SWITCH_LEN];
	u64 tsf;
	int err;

	err = ruxc_read_tsf(xd, &tsf);
	if (err)
		return err;
	if (tsf + MIN_LEAD_US > target)
		return -ETIME;
	ruxc_switch_notice(number(to), tsf, target, data);
	return ruxc_tell_client(xd, wcid, RUXC_CLIENT_SWITCH, data,
				sizeof(data));
}

/* Have the firmware switch at @target. */
static int schedule_at(struct ruxc_dev *xd, int to, u64 target)
{
	u64 tsf;
	int err;

	err = ruxc_read_tsf(xd, &tsf);
	if (err)
		return err;
	if (tsf + MIN_LEAD_US > target || tsf + LEAD_US < target)
		return -ETIME;
	/* The clock's low word and at most LEAD_US. */
	return ruxc_schedule_switch(xd, to, (u32)tsf, target - tsf);
}

/* Announce the move to every controller and schedule the switch. */
static void start_move(struct ruxc_dev *xd, u16 linked, int to)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_radio *r = &xd->radio;
	struct ruxc_move *m = &p->move;
	u16 here = BIT(r->cur), told = 0;
	u64 tsf, at, target = 0;
	int err, restored;
	u8 alt[3], wcid;

	/* Another receiver just took it: look again at the next sample. */
	if (!ruxc_take_channels(xd, here | BIT(to), p->elsewhere))
		return;
	rank_alternates(xd, to, ruxc_now_ms(xd), alt);
	p->next_move = ruxc_now_ms(xd) + MOVE_GAP_MS;
	p->busy_samples = 0;
	p->survey.on = false;

	err = ruxc_update_beacon(xd, false, true, alt);
	if (!err)
		err = ruxc_read_tsf(xd, &tsf);
	/* Not before the receiver time just read. */
	at = ruxc_now_ms(xd) + LEAD_US / 1000 + SETTLE_MS;
	if (!err) {
		int sent;

		target = tsf + LEAD_US;
		for (wcid = 1; wcid <= RUXC_MAX_CLIENTS; wcid++) {
			if (!(linked & slot(wcid)))
				continue;
			sent = tell_switch(xd, wcid, to, target);
			if (sent) {
				dev_warn(p->dev, "client %u: not told of the channel move (%d)\n",
					 wcid, sent);
				continue;
			}
			told |= slot(wcid);
			dev_info(p->dev, "client %u: told to move to channel %u\n",
				 wcid, number(to));
		}
	}
	if (!told) {
		/* Nobody leaves: stay, and take the flag back. */
		ruxc_take_channels(xd, here, U16_MAX);
		restored = ruxc_update_beacon(xd, false, false, r->alt);
		/* Otherwise advertise() takes the flag back later. */
		p->unsure = restored;
		p->next_refresh = ruxc_now_ms(xd) + REWRITE_MS;
		dev_warn(p->dev, "move to channel %u given up (%d)\n",
			 number(to), err ?: restored);
		return;
	}

	err = schedule_at(xd, to, target);
	/* Without it finish_move() switches, a little later. */
	if (err)
		dev_warn(p->dev, "channel %u stays busy: move to channel %u not scheduled (%d), switching late\n",
			 number(r->cur), number(to), err);
	else
		dev_info(p->dev, "channel %u stays busy: move to channel %u scheduled\n",
			 number(r->cur), number(to));
	memset(m, 0, sizeof(*m));
	m->on = true;
	m->from = r->cur;
	m->to = to;
	m->target = target;
	m->at = at;
	m->told = told;
	memcpy(m->alt, alt, sizeof(alt));
}

/*
 * The switch time has passed: set the channel with an ordinary command (the
 * answer to the timed one only says that it was scheduled) and write the
 * settled beacon. A failed step is tried again.
 */
static void finish_move(struct ruxc_dev *xd)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_radio *r = &xd->radio;
	struct ruxc_move *m = &p->move;
	int err = 0;
	u64 now;

	if (!m->tuned) {
		err = ruxc_tune(xd, m->to);
		if (!err) {
			m->tuned = true;
			ruxc_take_channels(xd, BIT(m->to), U16_MAX);
			r->cur = m->to;
			memcpy(r->alt, m->alt, sizeof(r->alt));
		}
	}
	/* A pairing window may have opened since the notices. */
	if (!err)
		err = ruxc_update_beacon(xd, xd->s.pairing, false, m->alt);
	now = ruxc_now_ms(xd);
	if (err) {
		if (!m->failed)
			dev_warn(p->dev, "setting channel %u failed (%d), trying again\n",
				 number(m->to), err);
		m->failed = true;
		m->at = now + RETRY_MS;
		return;
	}
	m->on = false;
	p->unsure = false;
	p->moves++;
	p->watch.on = m->told;
	p->watch.channel = number(m->to);
	p->watch.since = now;
	p->watch.silent = m->told;
	p->watch.said = false;
	dev_info(p->dev, "moved from channel %u to %u, alternates %u %u %u\n",
		 number(m->from), number(m->to), m->alt[0], m->alt[1],
		 m->alt[2]);
	ruxc_moved(xd);
	start_sampling(xd, now);
}

/*
 * Say once which controllers were not heard, and stop waiting before the
 * next move may come. Returns when to look again, or 0.
 */
static u64 report(struct ruxc_dev *xd)
{
	struct ruxc_policy *p = &xd->s.channel;
	struct ruxc_watch *w = &p->watch;
	u64 passed;
	u8 wcid;

	if (!w->on)
		return 0;
	passed = ruxc_now_ms(xd) - w->since;
	if (passed < HEARD_MS)
		return HEARD_MS - passed;
	if (!w->said) {
		w->said = true;
		for (wcid = 1; wcid <= RUXC_MAX_CLIENTS; wcid++)
			if (w->silent & slot(wcid))
				dev_info(p->dev, "client %u: not heard on channel %u yet\n",
					 wcid, w->channel);
	}
	if (passed >= MOVE_GAP_MS) {
		w->on = false;
		return 0;
	}
	return MOVE_GAP_MS - passed;
}

/* A reading is due: sample, then move, or ask a controller. */
static void look(struct ruxc_dev *xd, u16 linked, u64 now)
{
	struct ruxc_policy *p = &xd->s.channel;
	int to;

	p->next_sample = now + SAMPLE_MS;
	sample(xd, now);
	/* Not while the list on air is not known. */
	if (p->busy_samples >= BUSY_SAMPLES && now >= p->next_move &&
	    !p->unsure) {
		to = destination(xd, now);
		if (to >= 0) {
			start_move(xd, linked, to);
			if (p->move.on)
				return;
		} else if (now >= p->next_staying) {
			p->next_staying = now + MOVE_GAP_MS;
			dev_info(p->dev, "channel %u stays busy, no quiet alternate to move to\n",
				 number(xd->radio.cur));
		}
	}
	if (p->busy_samples || now >= p->next_ask)
		ask(xd, linked, now);
}

/**
 * ruxc_channel_step() - do what is due
 * @xd: device, under the session lock
 * @context: the session's clients
 *
 * Return: when to call again if without an event, in ms, or 0.
 */
u64 ruxc_channel_step(struct ruxc_dev *xd,
		      const struct ruxc_channel_context *context)
{
	struct ruxc_policy *p = &xd->s.channel;
	bool settled = context->allowed && xd->radio.surveyed && !xd->s.pairing;
	u16 elsewhere;
	u64 now, wait;

	if (p->move.on) {
		now = ruxc_now_ms(xd);
		if (now < p->move.at)
			return p->move.at - now;
		finish_move(xd);
		if (p->move.on)
			return until(ruxc_now_ms(xd), p->move.at);
	}
	wait = report(xd);
	elsewhere = ruxc_channels_elsewhere(xd);
	if (elsewhere != p->elsewhere) {
		p->elsewhere = elsewhere;
		p->refresh = true;
	}
	if (settled) {
		/*
		 * Also without controllers: a given-up move may have left
		 * the switch flag on air.
		 */
		if ((p->refresh || p->unsure) &&
		    ruxc_now_ms(xd) >= p->next_refresh)
			advertise(xd);
		if (p->unsure)
			wait = sooner(wait, until(ruxc_now_ms(xd),
						  p->next_refresh));
	}
	if (!settled || !context->clients ||
	    context->linked != context->clients) {
		p->sampling = false;
		p->busy_samples = 0;
		p->survey.on = false;
		return wait;
	}
	now = ruxc_now_ms(xd);
	if (!p->sampling) {
		start_sampling(xd, now);
	} else if (now >= p->next_sample) {
		look(xd, context->linked, now);
		if (p->move.on)
			return until(ruxc_now_ms(xd), p->move.at);
	}
	return sooner(wait, until(ruxc_now_ms(xd), p->next_sample));
}
