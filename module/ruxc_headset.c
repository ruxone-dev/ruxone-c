// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Headset audio without receiver, GIP packet or ALSA code, as in xone's
 * driver/headset.c and bus/protocol.c:
 *
 * POWER sleep and a suggested format; the headset confirms it or names
 * another, which is then suggested; POWER on every 500 ms until it reports
 * its volume or sends samples; then samples both ways.
 *
 * The volume message is the one of Microsoft's MS-GIPUSB, 3.2.5.1.1. Unlike
 * in xone, a headset that reports its volume keeps it.
 */
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_gip.h"

/* AUDIO_CONTROL sub-commands. */
#define HS_VOLUME_CHAT	0
#define HS_FORMAT_CHAT	1
#define HS_FORMAT	2
#define HS_VOLUME	3

/* The one format code the chat headset is sent (xone). */
#define HS_CHAT_FORMAT	4
#define HS_CHAT_VENDOR	0x045e
#define HS_CHAT_PRODUCT	0x0111

#define HS_POWER_ON	0x00
#define HS_POWER_SLEEP	0x01

/* xone GIP_HS_MAX_RETRIES and GIP_HS_START_DELAY. */
#define HS_START_TRIES	7
#define HS_START_MS	500
#define HS_FORMATS_REFUSED	4
/* A suggestion without an answer is repeated (xone waits for good). */
#define HS_FORMAT_MS	1000
#define HS_FORMAT_TRIES	4
#define HS_KEY_MS	30000	/* for an encrypted link, from POWER on */
#define HS_VOLUME_MS	500
#define HS_VOLUME_TRIES	2
/* Times a microphone is turned off that does not say it is. */
#define HS_MUTE_TRIES	3

#define HS_IDENTIFY_HEADER	16	/* before the offset table */
#define HS_IDENTIFY_FORMATS	4	/* offset in the table */

/* What xone sets for a headset on the jack. */
static const struct ruxc_hs_volume hs_preset = {
	.flags = RUXC_HS_DETECTED,
	.speaker = 100,
	.balance = 50,
	.mic = 100,
};

/*
 * Headsets that play nothing without authentication (xone
 * GIP_HS_CHECK_AUTH_IDS).
 */
static const struct {
	u16 vendor, product;
} hs_needs_key[] = {
	{ 0x1532, 0x0a16 },	/* Razer Thresher */
	{ 0x1532, 0x0a25 },	/* Razer Kaira Pro */
	{ 0x1532, 0x0a27 },	/* Razer Kaira Pro */
	{ 0x2f12, 0x0023 },	/* LucidSound LS35X */
};

/* Samples per second and channel; 0 for an unknown code. */
unsigned int ruxc_hs_rate(u8 format)
{
	static const u16 rates[] = {
		8000, 12000, 16000, 20000, 24000, 32000, 40000, 48000,
	};

	return ruxc_hs_format_ok(format) ? rates[(format - 1) / 2] : 0;
}

/* The format pairs in an identify reply (xone gip_parse_audio_formats). */
static void ruxc_hs_list(struct ruxc_headset *h, const u8 *identify,
			 size_t len)
{
	const u8 *table = identify + HS_IDENTIFY_HEADER;
	size_t off, i;

	if (len < HS_IDENTIFY_HEADER + 16)
		return;
	len -= HS_IDENTIFY_HEADER;
	off = get_unaligned_le16(table + HS_IDENTIFY_FORMATS);
	if (!off || off >= len || table[off] * 2 > len - off - 1)
		return;
	for (i = 0; i < table[off] && h->n_formats < RUXC_HS_FORMATS; i++) {
		struct ruxc_hs_formats f = {
			.in = table[off + 1 + 2 * i],
			.out = table[off + 2 + 2 * i],
		};

		if (ruxc_hs_format_ok(f.in) && ruxc_hs_format_ok(f.out))
			h->list[h->n_formats++] = f;
	}
}

/**
 * ruxc_hs_init() - a headset identified itself
 * @h: its state, zeroed here
 * @id: its GIP client id, 0 for one paired with the receiver itself
 * @vendor: USB vendor id in its announce
 * @product: product id
 * @identify: its identify reply
 * @len: its length
 */
void ruxc_hs_init(struct ruxc_headset *h, u8 id, u16 vendor, u16 product,
		  const u8 *identify, size_t len)
{
	int i;

	memset(h, 0, sizeof(*h));
	h->id = id;
	h->chat = vendor == HS_CHAT_VENDOR && product == HS_CHAT_PRODUCT;
	for (i = 0; i < ARRAY_SIZE(hs_needs_key); i++)
		if (hs_needs_key[i].vendor == vendor &&
		    hs_needs_key[i].product == product)
			h->needs_key = true;
	h->mute = true;
	h->state = RUXC_HS_WAITING;
	ruxc_hs_list(h, identify, len);
}

/* It announced itself again: from the start, with the same formats. */
void ruxc_hs_restart(struct ruxc_headset *h)
{
	struct ruxc_headset old = *h;

	memset(h, 0, sizeof(*h));
	h->id = old.id;
	h->chat = old.chat;
	h->needs_key = old.needs_key;
	h->mute = true;
	h->n_formats = old.n_formats;
	memcpy(h->list, old.list, sizeof(h->list));
	h->state = RUXC_HS_WAITING;
}

/* ---- volume ---- */

/* @want, and what @newer changes. */
void ruxc_hs_want_add(struct ruxc_hs_want *want,
		      const struct ruxc_hs_want *newer)
{
	want->set |= newer->set;
	if (newer->set & RUXC_HS_SET_SPEAKER)
		want->speaker = newer->speaker;
	if (newer->set & RUXC_HS_SET_MIC)
		want->mic = newer->mic;
	if (newer->set & RUXC_HS_SET_SPEAKER_MUTED)
		want->speaker_muted = newer->speaker_muted;
	if (newer->set & RUXC_HS_SET_MIC_MUTED)
		want->mic_muted = newer->mic_muted;
}

static void ruxc_hs_mute(u8 *flags, u8 bit, bool muted)
{
	if (muted)
		*flags |= bit;
	else
		*flags &= ~bit;
}

/* Apply @want to the fields of @v that the host may change. */
void ruxc_hs_volume_apply(struct ruxc_hs_volume *v,
			  const struct ruxc_hs_want *want)
{
	if (v->flags & RUXC_HS_WRITABLE) {
		if (want->set & RUXC_HS_SET_SPEAKER_MUTED)
			ruxc_hs_mute(&v->flags, RUXC_HS_SPEAKER_MUTED,
				     want->speaker_muted);
		if (want->set & RUXC_HS_SET_MIC_MUTED)
			ruxc_hs_mute(&v->flags, RUXC_HS_MIC_MUTED,
				     want->mic_muted);
	}
	if (v->speaker & RUXC_HS_WRITABLE && want->set & RUXC_HS_SET_SPEAKER)
		v->speaker = RUXC_HS_WRITABLE | min(want->speaker, 100);
	if (v->mic & RUXC_HS_WRITABLE && want->set & RUXC_HS_SET_MIC)
		v->mic = RUXC_HS_WRITABLE | min(want->mic, 100);
}

static void ruxc_hs_read_only(struct ruxc_hs_volume *v)
{
	v->flags &= ~RUXC_HS_WRITABLE;
	v->speaker &= ~RUXC_HS_WRITABLE;
	v->balance &= ~RUXC_HS_WRITABLE;
	v->mic &= ~RUXC_HS_WRITABLE;
	v->sidetone &= ~RUXC_HS_WRITABLE;
}

/* The microphone muted and turned down, for good. */
static void ruxc_hs_no_microphone(struct ruxc_hs_volume *v)
{
	v->flags |= RUXC_HS_MIC_MUTED;
	v->mic = 0;
}

static void ruxc_hs_reported(struct ruxc_headset *h,
			     const struct ruxc_hs_volume *v)
{
	if (v->flags & RUXC_HS_MIC_MUTED)
		h->mutes = 0;
	else
		h->mute = true;
	h->volume = *v;
	if (h->state == RUXC_HS_RUNNING && !h->microphone)
		ruxc_hs_no_microphone(&h->volume);
	/* It ignored our requests before: its own report changes nothing. */
	if (h->unanswered >= HS_VOLUME_TRIES)
		ruxc_hs_read_only(&h->volume);
	else
		h->unanswered = 0;
	h->reported = true;
	h->asking = false;
	h->changed = true;
}

/*
 * The volume request to send now, if any. One at a time: the headset answers
 * each with a report. One that does not is left alone from then on.
 */
static bool ruxc_hs_volume_due(struct ruxc_headset *h, u64 now_ms,
			       u64 *wait_ms)
{
	struct ruxc_hs_volume next = h->volume;

	if (!h->microphone)
		h->want.set &= ~(RUXC_HS_SET_MIC | RUXC_HS_SET_MIC_MUTED);
	if (h->asking) {
		if (now_ms < h->asked_until) {
			*wait_ms = h->asked_until - now_ms;
			return false;
		}
		h->asking = false;
		if (++h->unanswered >= HS_VOLUME_TRIES) {
			h->want.set = 0;
			ruxc_hs_read_only(&h->volume);
			h->changed = true;
			return false;
		}
		next = h->asked;
	} else if (!h->reported || !h->want.set) {
		return false;
	}
	ruxc_hs_volume_apply(&next, &h->want);
	h->want.set = 0;
	if (!memcmp(&next, &h->volume, sizeof(next))) {
		h->changed = true;	/* what the program set was refused */
		return false;
	}
	h->asking = true;
	h->asked = next;
	h->asked_until = now_ms + HS_VOLUME_MS;
	*wait_ms = HS_VOLUME_MS;
	return true;
}

/* ---- messages ---- */

static void ruxc_hs_agreed(struct ruxc_headset *h)
{
	h->state = RUXC_HS_STARTING;
	h->tries = 0;
	h->timed = false;
}

/* Its answer to a suggested format: the same, or the one it wants. */
static void ruxc_hs_answered(struct ruxc_headset *h,
			     const struct ruxc_hs_formats *f)
{
	/* Many may come before the step that gives up. */
	if (h->refused > HS_FORMATS_REFUSED)
		return;
	if (f->in == h->formats.in && f->out == h->formats.out) {
		ruxc_hs_agreed(h);
		return;
	}
	if (++h->refused > HS_FORMATS_REFUSED) {
		h->tries = HS_FORMAT_TRIES;	/* the next step gives up */
	} else {
		h->formats = *f;
		h->tries = 0;
	}
	h->timed = false;
}

/**
 * ruxc_hs_control() - an AUDIO_CONTROL message from the headset
 * @h: its state; call ruxc_hs_step() afterwards
 * @d: payload; unknown, short and unexpected ones are ignored
 * @len: its length
 */
void ruxc_hs_control(struct ruxc_headset *h, const u8 *d, size_t len)
{
	if (len == 8 && d[0] == HS_VOLUME) {
		const struct ruxc_hs_volume v = {
			.flags = d[1],
			.speaker = d[2],
			.balance = d[3],
			.mic = d[4],
			.sidetone = d[5],
		};

		ruxc_hs_reported(h, &v);
	} else if (len == 5 && d[0] == HS_VOLUME_CHAT) {
		/* The chat headset has its own controls. */
		const struct ruxc_hs_volume v = {
			.flags = d[1] & ~RUXC_HS_WRITABLE,
			.speaker = ruxc_hs_level(d[3]),
			.balance = 50,
			.mic = ruxc_hs_level(d[4]),
		};

		ruxc_hs_reported(h, &v);
	} else if (h->state != RUXC_HS_AGREEING) {
		/* Once agreed, a format stays. */
		return;
	} else if (len == 2 && d[0] == HS_FORMAT_CHAT &&
		   d[1] == HS_CHAT_FORMAT) {
		if (h->chat)
			ruxc_hs_agreed(h);
	} else if (len == 3 && d[0] == HS_FORMAT && !h->chat &&
		   ruxc_hs_format_ok(d[1]) && ruxc_hs_format_ok(d[2])) {
		const struct ruxc_hs_formats f = { .in = d[1], .out = d[2] };

		ruxc_hs_answered(h, &f);
	}
}

static void ruxc_hs_msg_power(struct ruxc_hs_msg *m, u8 mode)
{
	m->cmd = RUXC_GIP_POWER;
	m->len = 1;
	m->data[0] = mode;
}

static void ruxc_hs_msg_format(struct ruxc_hs_msg *m,
			       const struct ruxc_headset *h)
{
	m->cmd = RUXC_GIP_AUDIO_CONTROL;
	if (h->chat) {
		m->len = 2;
		m->data[0] = HS_FORMAT_CHAT;
		m->data[1] = HS_CHAT_FORMAT;
		return;
	}
	m->len = 3;
	m->data[0] = HS_FORMAT;
	m->data[1] = h->formats.in;
	m->data[2] = h->formats.out;
}

static void ruxc_hs_msg_volume(struct ruxc_hs_msg *m,
			       const struct ruxc_hs_volume *v)
{
	m->cmd = RUXC_GIP_AUDIO_CONTROL;
	m->len = 8;
	m->data[0] = HS_VOLUME;
	m->data[1] = v->flags & ~RUXC_HS_WRITABLE;
	m->data[2] = ruxc_hs_level(v->speaker);
	m->data[3] = ruxc_hs_level(v->balance);
	m->data[4] = ruxc_hs_level(v->mic);
	m->data[5] = ruxc_hs_level(v->sidetone);
	m->data[6] = 0;
	m->data[7] = 0;
}

/* What to send so that its microphone goes off, if that is due. */
static bool ruxc_hs_mute_due(struct ruxc_headset *h, struct ruxc_hs_msg *m)
{
	struct ruxc_hs_volume v = h->reported ? h->volume : hs_preset;

	if (h->microphone || !h->mute || h->mutes >= HS_MUTE_TRIES)
		return false;
	h->mute = false;
	h->mutes++;
	ruxc_hs_no_microphone(&v);
	ruxc_hs_msg_volume(m, &v);
	return true;
}

/* ---- steps ---- */

static bool ruxc_hs_fits(const struct ruxc_hs_formats *f,
			 const struct ruxc_hs_allowed *allowed)
{
	return ruxc_hs_channels(f->out) == 2 ? allowed->stereo :
						allowed->mono;
}

/* True if the next timed step is not due; @wait_ms is set then. */
static bool ruxc_hs_early(const struct ruxc_headset *h, u64 now_ms,
			  u64 *wait_ms)
{
	if (!h->timed || now_ms >= h->next_ms)
		return false;
	*wait_ms = h->next_ms - now_ms;
	return true;
}

static void ruxc_hs_later(struct ruxc_headset *h, u64 now_ms, u64 ms)
{
	h->timed = true;
	h->next_ms = now_ms + ms;
}

static enum ruxc_hs_do ruxc_hs_fail(struct ruxc_headset *h)
{
	h->state = RUXC_HS_FAILED;
	return RUXC_HS_GIVE_UP;
}

/**
 * ruxc_hs_step() - the next step of a headset
 * @h: its state
 * @allowed: what the link and the receiver allow now
 * @now_ms: current time
 * @msg: for RUXC_HS_SEND, the message to send; if it cannot be sent, a later
 *	step repeats it
 * @wait_ms: for RUXC_HS_WAIT, when to call again, or 0: only after a message
 *	from the headset, a volume request or a change of @allowed
 *
 * Return: what to do.
 */
enum ruxc_hs_do ruxc_hs_step(struct ruxc_headset *h,
			     const struct ruxc_hs_allowed *allowed,
			     u64 now_ms, struct ruxc_hs_msg *msg,
			     u64 *wait_ms)
{
	int i;

	*wait_ms = 0;
	switch (h->state) {
	case RUXC_HS_WAITING:
		if (!h->n_formats)
			return ruxc_hs_fail(h);
		if (!allowed->start)
			return RUXC_HS_WAIT;
		for (i = 0; i < h->n_formats; i++)
			if (ruxc_hs_fits(&h->list[i], allowed))
				break;
		if (i == h->n_formats)
			return RUXC_HS_WAIT;
		h->formats = h->list[i];
		h->state = RUXC_HS_AGREEING;
		ruxc_hs_msg_power(msg, HS_POWER_SLEEP);
		return RUXC_HS_SEND;

	case RUXC_HS_AGREEING:
		if (ruxc_hs_early(h, now_ms, wait_ms))
			return RUXC_HS_WAIT;
		/* It may have named one that takes more room. */
		if (h->tries >= HS_FORMAT_TRIES ||
		    !ruxc_hs_fits(&h->formats, allowed))
			return ruxc_hs_fail(h);
		h->tries++;
		ruxc_hs_later(h, now_ms, HS_FORMAT_MS);
		ruxc_hs_msg_format(msg, h);
		return RUXC_HS_SEND;

	case RUXC_HS_STARTING:
		if (!h->tries)
			h->began_ms = now_ms;
		if (ruxc_hs_early(h, now_ms, wait_ms))
			return RUXC_HS_WAIT;
		/* At least one POWER on, and its delay, come first. */
		if (!h->tries || (!h->heard && !h->reported &&
				  h->tries < HS_START_TRIES)) {
			h->tries++;
			ruxc_hs_later(h, now_ms, HS_START_MS);
			ruxc_hs_msg_power(msg, HS_POWER_ON);
			return RUXC_HS_SEND;
		}
		if (!allowed->sound) {
			/* Another headset may be waiting for its place. */
			if (now_ms >= h->began_ms + HS_KEY_MS) {
				h->keyless = true;
				return ruxc_hs_fail(h);
			}
			*wait_ms = h->began_ms + HS_KEY_MS - now_ms;
			return RUXC_HS_WAIT;
		}
		h->state = RUXC_HS_RUNNING;
		h->microphone = allowed->microphone;
		if (h->reported && !h->microphone)
			ruxc_hs_no_microphone(&h->volume);
		/* One that reported its volume keeps that. */
		h->preset = h->id && !h->chat && !h->reported;
		return RUXC_HS_ON;

	case RUXC_HS_RUNNING:
		if (h->preset) {
			h->preset = false;
			ruxc_hs_msg_volume(msg, &hs_preset);
			return RUXC_HS_SEND;
		}
		if (ruxc_hs_mute_due(h, msg))
			return RUXC_HS_SEND;
		if (!ruxc_hs_volume_due(h, now_ms, wait_ms))
			return RUXC_HS_WAIT;
		ruxc_hs_msg_volume(msg, &h->asked);
		return RUXC_HS_SEND;

	default:
		return RUXC_HS_WAIT;
	}
}
