/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Headset audio without receiver, GIP packet or ALSA code: sample formats,
 * the AUDIO_CONTROL messages, and the steps that start a headset and set its
 * volume. ruxc_gip.c sends the messages; covered by ruxc_kunit.c.
 */
#ifndef RUXC_HEADSET_H
#define RUXC_HEADSET_H

#include <linux/types.h>

#define RUXC_HS_INTERVAL_MS	8	/* between audio packets (xone) */
#define RUXC_HS_INTERVAL_MAX	1536	/* bytes: 48 kHz stereo */
#define RUXC_HS_FORMATS	16	/* format pairs kept of one headset */

/* Headsets one receiver carries at a time (Microsoft's documentation). */
#define RUXC_HS_MAX		4
#define RUXC_HS_MAX_STEREO	2

/*
 * A direction's sample format is a GIP code from 1 to 16: even ones are
 * stereo, odd ones mono. Samples are signed 16-bit little-endian.
 */
unsigned int ruxc_hs_rate(u8 format);

static inline bool ruxc_hs_format_ok(u8 format)
{
	return format >= 1 && format <= 16;
}

static inline unsigned int ruxc_hs_channels(u8 format)
{
	return format & 1 ? 1 : 2;
}

/* Bytes of one interval. */
static inline unsigned int ruxc_hs_bytes(u8 format)
{
	return ruxc_hs_rate(format) / 1000 * RUXC_HS_INTERVAL_MS *
	       ruxc_hs_channels(format) * 2;
}

/* What a headset uses: @in is its microphone, @out its speakers. */
struct ruxc_hs_formats {
	u8 in, out;
};

/* Bits of ruxc_hs_volume.flags. */
#define RUXC_HS_MIC_MUTED	0x01
#define RUXC_HS_SPEAKER_MUTED	0x02
#define RUXC_HS_DETECTED	0x04
/* In the flags and in each level: the host may change it. */
#define RUXC_HS_WRITABLE	0x80

/* A volume report; levels are percentages. */
struct ruxc_hs_volume {
	u8 flags, speaker, balance, mic, sidetone;
};

static inline u8 ruxc_hs_level(u8 field)
{
	field &= ~RUXC_HS_WRITABLE;
	return field > 100 ? 100 : field;
}

/* What a program wants changed. */
#define RUXC_HS_SET_SPEAKER		0x01
#define RUXC_HS_SET_MIC		0x02
#define RUXC_HS_SET_SPEAKER_MUTED	0x04
#define RUXC_HS_SET_MIC_MUTED		0x08

struct ruxc_hs_want {
	u8 set;				/* RUXC_HS_SET_*, 0: nothing */
	u8 speaker, mic;
	bool speaker_muted, mic_muted;
};

void ruxc_hs_want_add(struct ruxc_hs_want *want,
		      const struct ruxc_hs_want *newer);
void ruxc_hs_volume_apply(struct ruxc_hs_volume *volume,
			  const struct ruxc_hs_want *want);

enum ruxc_hs_state {
	RUXC_HS_NONE,			/* no headset */
	RUXC_HS_WAITING,		/* until it may be started */
	RUXC_HS_AGREEING,		/* on a format */
	RUXC_HS_STARTING,		/* powered on, until it says so */
	RUXC_HS_RUNNING,
	RUXC_HS_FAILED,
};

struct ruxc_headset {
	enum ruxc_hs_state state;
	u8 id;				/* GIP client, 0: paired itself */
	bool chat;			/* Microsoft's chat headset */
	bool needs_key;			/* silent without authentication */
	u8 n_formats;
	struct ruxc_hs_formats list[RUXC_HS_FORMATS];	/* best first */
	struct ruxc_hs_formats formats;	/* in use or suggested */

	u8 tries;			/* of the current state */
	u8 refused;			/* formats it did not take */
	bool timed;			/* @next_ms counts */
	u64 next_ms;			/* not before that */
	u64 began_ms;			/* first step in RUXC_HS_STARTING */
	bool keyless;			/* failed: no encrypted link */
	bool heard;			/* it sent samples */
	bool reported;			/* it sent its volume */
	bool preset;			/* xone's volume still to be sent */

	struct ruxc_hs_volume volume;	/* last report */
	bool changed;			/* the driver has not been told */
	struct ruxc_hs_want want;
	bool asking;
	struct ruxc_hs_volume asked;
	u64 asked_until;
	u8 unanswered;			/* requests in a row */

	bool microphone;		/* may be used; from RUNNING on */
	bool mute;			/* if not: turn it off now */
	u8 mutes;			/* times that was sent in a row */
};

/* What ruxc_hs_step() tells its caller to do. */
enum ruxc_hs_do {
	RUXC_HS_WAIT,			/* nothing until @wait or a message */
	RUXC_HS_SEND,			/* @msg, then call again */
	RUXC_HS_ON,			/* it runs now; call again */
	RUXC_HS_GIVE_UP,		/* it failed */
};

struct ruxc_hs_msg {
	u8 cmd, len;
	u8 data[8];
};

/* What the rest of the driver allows now. */
struct ruxc_hs_allowed {
	bool start;			/* POWER and formats may be sent */
	/*
	 * It may play: the link is authenticated and protected, or never will
	 * be (ruxc_hs_plays_without_key()).
	 */
	bool sound;
	/*
	 * Its microphone may be used too: only on a protected link, as anybody
	 * nearby could listen to it on another.
	 */
	bool microphone;
	bool mono, stereo;		/* the receiver has room for another */
};

void ruxc_hs_init(struct ruxc_headset *h, u8 id, u16 vendor, u16 product,
		  const u8 *identify, size_t len);
void ruxc_hs_restart(struct ruxc_headset *h);
void ruxc_hs_control(struct ruxc_headset *h, const u8 *data, size_t len);
enum ruxc_hs_do ruxc_hs_step(struct ruxc_headset *h,
			     const struct ruxc_hs_allowed *allowed,
			     u64 now_ms, struct ruxc_hs_msg *msg,
			     u64 *wait_ms);

/* It takes part of the receiver's room. */
static inline bool ruxc_hs_busy(const struct ruxc_headset *h)
{
	return h->state >= RUXC_HS_AGREEING && h->state <= RUXC_HS_RUNNING;
}

/* It may be used if its authentication fails, with its microphone off. */
static inline bool ruxc_hs_plays_without_key(const struct ruxc_headset *h)
{
	return h->state >= RUXC_HS_WAITING && h->state <= RUXC_HS_RUNNING &&
	       !h->needs_key;
}

#endif /* RUXC_HEADSET_H */
