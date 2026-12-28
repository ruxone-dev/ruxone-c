/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Moving to another channel while the current one stays busy, and keeping
 * the advertised alternates current. See ruxc_channel.c.
 */
#ifndef RUXC_CHANNEL_H
#define RUXC_CHANNEL_H

#include <linux/types.h>

#include "ruxc_wlan.h"

struct ruxc_dev;
struct device;

/* A move whose notices are out. */
struct ruxc_move {
	bool on;
	int from, to;		/* channel table indexes */
	u64 target;		/* receiver time of the switch */
	u64 at;			/* when to set the channel (again), ms */
	bool tuned;
	bool failed;
	u16 told;		/* slots told and still there */
	u8 alt[3];		/* alternates on the new channel */
};

/* After a move: the controllers not heard yet. */
struct ruxc_watch {
	bool on;
	u8 channel;
	u64 since;
	u16 silent;
	bool said;
};

/* Used under the session lock only; times in ms, slots as BIT(wcid - 1). */
struct ruxc_policy {
	struct device *dev;	/* for the log */
	bool sampling;
	u64 next_sample;
	u8 busy_samples;
	struct {
		bool on;
		u8 wcid;
		int channel;
		u64 until;
	} survey;		/* asked for, not answered yet */
	u8 last_wcid;
	u64 next_ask;
	u16 elsewhere;		/* others' channels when last looked at */
	bool refresh;		/* the alternates need ranking again */
	bool unsure;		/* a write failed: what is on air is unknown */
	u64 next_refresh;
	u64 asked[RUXC_CHANNELS];	/* last asked about; 0: never */
	struct {
		bool known;
		u64 at;
		u8 count;
	} networks[RUXC_CHANNELS];	/* last survey result */
	struct ruxc_move move;
	struct ruxc_watch watch;
	u64 next_move;
	u64 next_staying;
	u32 pretend;		/* test_busy: load of the current channel */
	unsigned int refreshed, moves, followed, lost;
};

/* What ruxc_channel_step() is told about the session. */
struct ruxc_channel_context {
	u16 clients;	/* slots in use */
	u16 linked;	/* of these: authenticated, encrypted, not going */
	bool allowed;	/* false: finish a move, start nothing */
};

void ruxc_channel_init(struct ruxc_dev *xd, struct device *dev, u32 pretend);
u64 ruxc_channel_step(struct ruxc_dev *xd,
		      const struct ruxc_channel_context *context);
u64 ruxc_channel_hold(struct ruxc_dev *xd);
void ruxc_channel_surveyed(struct ruxc_dev *xd, u8 wcid, u8 channel,
			   u8 networks);
void ruxc_channel_answered(struct ruxc_dev *xd, u8 wcid, u8 status,
			   u8 channel, u32 tsf_low);
void ruxc_channel_heard(struct ruxc_dev *xd, u8 wcid);
void ruxc_channel_gone(struct ruxc_dev *xd, u8 wcid);
void ruxc_channel_leaving(struct ruxc_dev *xd, u8 wcid);

/*
 * What the policy needs from the driver; ruxc_channel_kunit.c has its own.
 * ruxc_radio.c:
 */
int ruxc_read_load(struct ruxc_dev *xd, u32 *idle, u32 *busy, u32 *cca);
int ruxc_read_tsf(struct ruxc_dev *xd, u64 *tsf);
int ruxc_update_beacon(struct ruxc_dev *xd, bool pair, bool switching,
		       const u8 *alt);
int ruxc_tune(struct ruxc_dev *xd, int index);
int ruxc_schedule_switch(struct ruxc_dev *xd, int index, u32 tsf_low,
			 u32 delay_us);
/* ruxc_main.c */
u16 ruxc_channels_elsewhere(struct ruxc_dev *xd);
bool ruxc_take_channels(struct ruxc_dev *xd, u16 channels, u16 seen);
/* ruxc_client.c */
u64 ruxc_now_ms(struct ruxc_dev *xd);
int ruxc_tell_client(struct ruxc_dev *xd, u8 wcid, u8 cmd, const u8 *data,
		     size_t len);
void ruxc_moved(struct ruxc_dev *xd);

#endif /* RUXC_CHANNEL_H */
