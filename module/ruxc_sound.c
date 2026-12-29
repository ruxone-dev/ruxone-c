// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Headset sound: an ALSA card per running headset, as xone's driver/headset.c,
 * with one playback and one capture stream in the headset's own formats and
 * its volume as mixer controls. One whose link is not protected has no capture
 * stream: anybody nearby could listen to it.
 *
 * A timer sends one packet of samples every 8 ms while a program plays and for
 * a second after it stopped, then leaves the radio alone. The packets have
 * their own URBs, so sound waits for nobody and nobody for sound; a packet
 * without a free URB is dropped. Microphone samples come straight from the
 * receive completion; a program that records gets silence while the headset
 * sends none, or it would see an error.
 *
 * The card is added and removed under the session lock (or after
 * ruxc_session_stop()). Programs may keep its files open longer: from then on
 * nothing here touches the receiver, and the last close frees the rest.
 */
#include <linux/hrtimer.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/usb.h>
#include <sound/control.h>
#include <sound/core.h>
#include <sound/initval.h>
#include <sound/pcm.h>

#include "ruxc.h"

#define SOUND_URBS	8		/* 64 ms */
#define SOUND_TAIL	125		/* packets of silence after a stop */
#define SOUND_CATCH_UP	2		/* packets sent at once after a delay */
#define SOUND_QUIET	12		/* intervals until silence is recorded */
#define SOUND_HEADER	6		/* of a GIP packet with samples */
#define SOUND_FRAME	(RUXC_GIP_FRAME_HDR + SOUND_HEADER + \
			 RUXC_HS_INTERVAL_MAX)
#define SOUND_TRIES	5		/* to make the card */
#define SOUND_RETRY_MS	2000
#define SOUND_INTERVAL	ms_to_ktime(RUXC_HS_INTERVAL_MS)

/* Mixer controls: private_value is the field, as RUXC_HS_SET_*. */
#define SOUND_CONTROLS	4

struct ruxc_sound_stream {
	struct snd_pcm_substream *sub;	/* while it runs */
	unsigned int pos, period;	/* bytes: in the buffer, in the period */
};

struct ruxc_sound {
	struct snd_card *card;
	struct ruxc_hs_formats formats;
	u8 id;				/* GIP client id */
	u8 wcid;
	bool protected_tx;
	bool microphone;		/* else the card only plays */
	bool off_air;			/* test_gip */
	bool sim;
	u8 addr[RUXC_ADDR_LEN];
	u8 receiver[RUXC_ADDR_LEN];
	struct hrtimer timer;
	struct usb_anchor anchor;	/* in flight */

	spinlock_t lock;		/* everything below */
	struct ruxc_dev *xd;		/* NULL once it is removed */
	struct ruxc_sound_stream play, record;
	bool timer_on;
	unsigned int tail;		/* packets of silence still to send */
	unsigned int quiet;		/* intervals since the last recorded */
	u8 seq;
	struct urb *urbs[SOUND_URBS];
	unsigned long urbs_free;	/* BIT(index) */
	u8 gip[SOUND_HEADER + RUXC_HS_INTERVAL_MAX];
	u8 frame[SOUND_FRAME];
	u8 samples[RUXC_HS_INTERVAL_MAX];
	unsigned int sent, dropped, failed, recorded;
	struct ruxc_hs_volume volume;	/* as the programs see it */
	struct ruxc_hs_want want;	/* for the sound work */
	bool used;			/* a stream ran since it was asked */

	struct snd_kcontrol *controls[SOUND_CONTROLS];
};

static struct device *ruxc_dev_of(struct ruxc_dev *xd)
{
	return &xd->intf->dev;
}

/* ---- samples ---- */

/* Advance a stream by @len bytes; true if a period is over. */
static bool ruxc_sound_advance(struct ruxc_sound_stream *st, size_t len)
{
	struct snd_pcm_runtime *rt = st->sub->runtime;
	size_t period = frames_to_bytes(rt, rt->period_size);

	st->pos = (st->pos + len) % frames_to_bytes(rt, rt->buffer_size);
	st->period += len;
	if (st->period < period)
		return false;
	st->period %= period;
	return true;
}

/*
 * Frames that the program wrote and that are not played yet. ALSA's own count
 * (hw_ptr) stands still within a period, st->pos does not.
 */
static snd_pcm_sframes_t
ruxc_sound_ready(const struct ruxc_sound_stream *st)
{
	struct snd_pcm_runtime *rt = st->sub->runtime;
	snd_pcm_uframes_t hw = READ_ONCE(rt->status->hw_ptr);
	snd_pcm_sframes_t half = rt->boundary / 2;
	snd_pcm_sframes_t ready = READ_ONCE(rt->control->appl_ptr) - hw;
	snd_pcm_uframes_t ahead = bytes_to_frames(rt, st->pos) +
				  rt->buffer_size - hw % rt->buffer_size;

	/* One of the two wrapped. */
	if (ready < -half)
		ready += rt->boundary;
	else if (ready > half)
		ready -= rt->boundary;
	return ready - (snd_pcm_sframes_t)(ahead % rt->buffer_size);
}

/*
 * The mixer says that the speakers are off. A headset on the jack may report
 * itself muted and go on playing what it is sent, so it is sent silence. Not if
 * the switch is read-only: nobody could turn the sound on again.
 */
static bool ruxc_sound_muted(const struct ruxc_sound *s)
{
	u8 flags = s->volume.flags;

	lockdep_assert_held(&s->lock);
	return flags & RUXC_HS_WRITABLE && flags & RUXC_HS_SPEAKER_MUTED;
}

/*
 * The next interval for the speakers: what the program wrote, the rest
 * silence; only silence while muted, but the stream goes on. Returns the stream
 * if a period of it is over.
 */
static struct snd_pcm_substream *ruxc_sound_take(struct ruxc_sound *s,
						 size_t len)
{
	struct ruxc_sound_stream *st = &s->play;
	struct snd_pcm_runtime *rt;
	snd_pcm_sframes_t ready;
	size_t n, first;

	lockdep_assert_held(&s->lock);
	memset(s->samples, 0, len);
	if (!st->sub)
		return NULL;
	rt = st->sub->runtime;
	ready = ruxc_sound_ready(st);
	n = ready > 0 && !ruxc_sound_muted(s) ?
	    min_t(size_t, len, frames_to_bytes(rt, ready)) : 0;
	first = min_t(size_t, n,
		      frames_to_bytes(rt, rt->buffer_size) - st->pos);
	memcpy(s->samples, rt->dma_area + st->pos, first);
	memcpy(s->samples + first, rt->dma_area, n - first);
	return ruxc_sound_advance(st, len) ? st->sub : NULL;
}

/*
 * Put @len bytes into the buffer of the program that records, silence if
 * @data is NULL. Returns the stream if a period of it is over.
 */
static struct snd_pcm_substream *ruxc_sound_record(struct ruxc_sound *s,
						   const u8 *data, size_t len)
{
	struct ruxc_sound_stream *st = &s->record;
	struct snd_pcm_runtime *rt;
	size_t size, first;

	lockdep_assert_held(&s->lock);
	if (!st->sub || !len)
		return NULL;
	rt = st->sub->runtime;
	size = frames_to_bytes(rt, rt->buffer_size);
	/* More than any headset sends at once. */
	if (len > size)
		return NULL;
	first = min_t(size_t, len, size - st->pos);
	if (data) {
		memcpy(rt->dma_area + st->pos, data, first);
		memcpy(rt->dma_area, data + first, len - first);
	} else {
		memset(rt->dma_area + st->pos, 0, first);
		memset(rt->dma_area, 0, len - first);
	}
	return ruxc_sound_advance(st, len) ? st->sub : NULL;
}

static void ruxc_sound_sent(struct urb *urb)
{
	struct ruxc_sound *s = urb->context;
	unsigned long flags;
	int i;

	spin_lock_irqsave(&s->lock, flags);
	if (urb->status)
		s->failed++;
	for (i = 0; i < SOUND_URBS; i++)
		if (s->urbs[i] == urb)
			s->urbs_free |= BIT(i);
	spin_unlock_irqrestore(&s->lock, flags);
}

/* Send the samples to the headset; returns the length of s->gip. */
static int ruxc_sound_send(struct ruxc_sound *s, size_t len)
{
	struct urb *urb;
	int n, frame, i, msg;

	lockdep_assert_held(&s->lock);
	/* The samples have a sequence of their own, never 0. */
	s->seq = s->seq == 0xff ? 1 : s->seq + 1;
	n = ruxc_gip_encode(s->gip, sizeof(s->gip), RUXC_GIP_AUDIO,
			    RUXC_GIP_OPT_INTERNAL | s->id, s->seq, -1,
			    s->samples, len);
	if (n < 0 || s->off_air)
		return n;
	if (!s->urbs_free) {
		s->dropped++;
		return n;
	}
	i = __ffs(s->urbs_free);
	urb = s->urbs[i];
	frame = ruxc_audio_frame(s->receiver, s->wcid, s->addr,
				 s->protected_tx, s->gip, n, s->frame,
				 sizeof(s->frame));
	msg = frame < 0 ? frame :
	      ruxc_mcu_encode(urb->transfer_buffer,
			      ruxc_mcu_msg_len(SOUND_FRAME), 0, 0, s->frame,
			      frame);
	if (msg < 0)
		return msg;
	urb->transfer_buffer_length = msg;
	s->urbs_free &= ~BIT(i);
	usb_anchor_urb(urb, &s->anchor);
	if (usb_submit_urb(urb, GFP_ATOMIC)) {
		usb_unanchor_urb(urb);
		s->urbs_free |= BIT(i);
		s->failed++;
	} else {
		s->sent++;
	}
	return n;
}

/* One interval, both ways. False if there is nothing to do. */
static bool ruxc_sound_interval(struct ruxc_sound *s)
{
	size_t len = ruxc_hs_bytes(s->formats.out);
	struct snd_pcm_substream *over = NULL, *silent = NULL;
	struct ruxc_dev *xd;
	u8 heard[RUXC_TEST_BODY_MAX];
	int n = 0;

	scoped_guard(spinlock_irqsave, &s->lock) {
		xd = s->xd;
		if (!xd || (!s->play.sub && !s->tail && !s->record.sub)) {
			s->timer_on = false;
			return false;
		}
		if (s->record.sub && ++s->quiet > SOUND_QUIET)
			silent = ruxc_sound_record(s, NULL,
						   ruxc_hs_bytes(s->formats.in));
		if (s->play.sub)
			s->tail = SOUND_TAIL;
		else if (s->tail)
			s->tail--;
		else
			break;
		over = ruxc_sound_take(s, len);
		n = ruxc_sound_send(s, len);
		/* test_gip: its microphone hears that. */
		if (s->sim && n > 0)
			n = ruxc_gip_sim_microphone(&s->formats, s->id, s->gip,
						    n, heard, sizeof(heard));
	}
	/* These take other locks. */
	if (silent)
		snd_pcm_period_elapsed(silent);
	if (over)
		snd_pcm_period_elapsed(over);
	if (s->sim && n > 0)
		ruxc_test_sound(xd, s->wcid, s->addr, heard, n);
	return true;
}

/*
 * The streams and the receiver stay as long as this runs: whoever takes them
 * away waits for it.
 */
static enum hrtimer_restart ruxc_sound_tick(struct hrtimer *timer)
{
	struct ruxc_sound *s = container_of(timer, struct ruxc_sound, timer);
	u64 n = hrtimer_forward_now(timer, SOUND_INTERVAL);

	guard(rcu)();
	for (n = min(n, SOUND_CATCH_UP); n; n--)
		if (!ruxc_sound_interval(s))
			return HRTIMER_NORESTART;
	return HRTIMER_RESTART;
}

/**
 * ruxc_sound_samples() - samples from a headset's microphone
 * @s: its sound
 * @data: samples; a part of a frame at the end is dropped, and so is all of a
 *	microphone that is to stay off
 * @len: their length in bytes
 *
 * In any context, under rcu_read_lock() or the session lock.
 */
static void ruxc_sound_samples(struct ruxc_sound *s, const u8 *data,
			       size_t len)
{
	struct snd_pcm_substream *over;

	if (!s->microphone)
		return;
	guard(rcu)();
	len -= len % (2 * ruxc_hs_channels(s->formats.in));
	scoped_guard(spinlock_irqsave, &s->lock) {
		s->recorded++;
		s->quiet = 0;
		over = ruxc_sound_record(s, data, len);
	}
	if (over)
		snd_pcm_period_elapsed(over);
}

/**
 * ruxc_sound_receive() - take a frame that has nothing but samples
 * @xd: device
 * @wcid: client slot
 * @protected: the frame was protected on air. Only such a one counts, or one in
 *	the clear from a headset whose microphone is off: it is dropped here
 * @body: frame body
 * @len: its length
 *
 * In completion context, so that sound neither waits for the session lock nor
 * fills the event queue.
 *
 * Return: false if the frame is anything else, or no headset runs there.
 */
bool ruxc_sound_receive(struct ruxc_dev *xd, u8 wcid, bool protected,
			const u8 *body, size_t len)
{
	struct ruxc_gip_hdr h;
	struct ruxc_sound *s;
	const u8 *p, *samples;
	int n;

	guard(rcu)();
	s = rcu_dereference(xd->s.sound[wcid - 1]);
	if (!s || protected != s->microphone ||
	    !ruxc_gip_only_samples(body, len, s->id))
		return false;
	while (len) {
		n = ruxc_gip_parse(body, len, &h, &p);
		if (n < 0)
			break;
		body += n;
		len -= n;
		n = ruxc_gip_samples(p, h.len, &samples);
		if (n > 0)
			ruxc_sound_samples(s, samples, n);
	}
	return true;
}

/* ---- PCM ---- */

static struct ruxc_sound_stream *
ruxc_sound_stream(struct ruxc_sound *s, const struct snd_pcm_substream *sub)
{
	return sub->stream == SNDRV_PCM_STREAM_PLAYBACK ? &s->play : &s->record;
}

static int ruxc_sound_open(struct snd_pcm_substream *sub)
{
	struct ruxc_sound *s = snd_pcm_substream_chip(sub);
	u8 format = sub->stream == SNDRV_PCM_STREAM_PLAYBACK ? s->formats.out :
							       s->formats.in;
	struct snd_pcm_hardware *hw = &sub->runtime->hw;
	unsigned int bytes = ruxc_hs_bytes(format);

	hw->info = SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID |
		   SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		   SNDRV_PCM_INFO_BATCH;
	hw->formats = SNDRV_PCM_FMTBIT_S16_LE;
	hw->rates = SNDRV_PCM_RATE_KNOT;
	hw->rate_min = ruxc_hs_rate(format);
	hw->rate_max = hw->rate_min;
	hw->channels_min = ruxc_hs_channels(format);
	hw->channels_max = hw->channels_min;
	hw->period_bytes_min = bytes;
	hw->period_bytes_max = 32 * bytes;
	hw->periods_min = 2;
	hw->periods_max = 64;
	hw->buffer_bytes_max = 64 * bytes;
	return 0;
}

static int ruxc_sound_close(struct snd_pcm_substream *sub)
{
	return 0;
}

static int ruxc_sound_prepare(struct snd_pcm_substream *sub)
{
	struct ruxc_sound *s = snd_pcm_substream_chip(sub);
	struct ruxc_sound_stream *st = ruxc_sound_stream(s, sub);

	guard(spinlock_irqsave)(&s->lock);
	st->pos = 0;
	st->period = 0;
	return 0;
}

static int ruxc_sound_trigger(struct snd_pcm_substream *sub, int cmd)
{
	struct ruxc_sound *s = snd_pcm_substream_chip(sub);
	struct ruxc_sound_stream *st = ruxc_sound_stream(s, sub);

	guard(spinlock_irqsave)(&s->lock);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		if (!s->xd)
			return -ENODEV;
		st->sub = sub;
		s->used = true;
		if (!s->timer_on) {
			s->timer_on = true;
			hrtimer_start(&s->timer, 0, HRTIMER_MODE_REL_SOFT);
		}
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		/* It ran until now. */
		if (st->sub)
			s->used = true;
		st->sub = NULL;
		return 0;
	default:
		return -EINVAL;
	}
}

/* After a stop: wait for a timer or a completion that still reports periods. */
static int ruxc_sound_sync_stop(struct snd_pcm_substream *sub)
{
	synchronize_rcu();
	return 0;
}

static snd_pcm_uframes_t ruxc_sound_pointer(struct snd_pcm_substream *sub)
{
	struct ruxc_sound *s = snd_pcm_substream_chip(sub);

	guard(spinlock_irqsave)(&s->lock);
	return bytes_to_frames(sub->runtime, ruxc_sound_stream(s, sub)->pos);
}

static const struct snd_pcm_ops ruxc_sound_ops = {
	.open = ruxc_sound_open,
	.close = ruxc_sound_close,
	.prepare = ruxc_sound_prepare,
	.trigger = ruxc_sound_trigger,
	.sync_stop = ruxc_sound_sync_stop,
	.pointer = ruxc_sound_pointer,
};

/* ---- mixer ---- */

/* Names that sound servers know from USB headsets. */
static const struct {
	const char *name;
	u8 set;
} ruxc_sound_mixer[SOUND_CONTROLS] = {
	{ "PCM Playback Volume", RUXC_HS_SET_SPEAKER },
	{ "PCM Playback Switch", RUXC_HS_SET_SPEAKER_MUTED },
	{ "Mic Capture Volume", RUXC_HS_SET_MIC },
	{ "Mic Capture Switch", RUXC_HS_SET_MIC_MUTED },
};

static bool ruxc_sound_is_switch(unsigned long set)
{
	return set & (RUXC_HS_SET_SPEAKER_MUTED | RUXC_HS_SET_MIC_MUTED);
}

/* The control's value in @v; a switch is on while not muted. */
static u8 ruxc_sound_field(const struct ruxc_hs_volume *v, unsigned long set)
{
	switch (set) {
	case RUXC_HS_SET_SPEAKER:
		return ruxc_hs_level(v->speaker);
	case RUXC_HS_SET_MIC:
		return ruxc_hs_level(v->mic);
	case RUXC_HS_SET_SPEAKER_MUTED:
		return !(v->flags & RUXC_HS_SPEAKER_MUTED);
	default:
		return !(v->flags & RUXC_HS_MIC_MUTED);
	}
}

static bool ruxc_sound_writable(const struct ruxc_hs_volume *v,
				unsigned long set)
{
	u8 field = set == RUXC_HS_SET_SPEAKER ? v->speaker :
		   set == RUXC_HS_SET_MIC ? v->mic : v->flags;

	return field & RUXC_HS_WRITABLE;
}

static int ruxc_sound_info(struct snd_kcontrol *k,
			   struct snd_ctl_elem_info *info)
{
	bool sw = ruxc_sound_is_switch(k->private_value);

	info->type = sw ? SNDRV_CTL_ELEM_TYPE_BOOLEAN :
			  SNDRV_CTL_ELEM_TYPE_INTEGER;
	info->count = 1;
	info->value.integer.min = 0;
	info->value.integer.max = sw ? 1 : 100;
	return 0;
}

static int ruxc_sound_get(struct snd_kcontrol *k,
			  struct snd_ctl_elem_value *value)
{
	struct ruxc_sound *s = snd_kcontrol_chip(k);

	guard(spinlock_irqsave)(&s->lock);
	value->value.integer.value[0] = ruxc_sound_field(&s->volume,
							 k->private_value);
	return 0;
}

/* The sound work passes it on; the headset's answer may correct it. */
static int ruxc_sound_put(struct snd_kcontrol *k,
			  struct snd_ctl_elem_value *value)
{
	struct ruxc_sound *s = snd_kcontrol_chip(k);
	long v = value->value.integer.value[0];
	struct ruxc_hs_want want = { .set = k->private_value };

	if (v < 0 || v > (ruxc_sound_is_switch(want.set) ? 1 : 100))
		return -EINVAL;
	want.speaker = v;
	want.mic = v;
	want.speaker_muted = !v;
	want.mic_muted = !v;

	guard(spinlock_irqsave)(&s->lock);
	if (!s->xd)
		return -ENODEV;
	if (!ruxc_sound_writable(&s->volume, want.set))
		return -EPERM;
	if (ruxc_sound_field(&s->volume, want.set) == v)
		return 0;
	ruxc_hs_volume_apply(&s->volume, &want);
	ruxc_hs_want_add(&s->want, &want);
	ruxc_sound_kick(s->xd);
	return 1;
}

/*
 * A headset that never reports its volume gets none of them, and one whose
 * microphone stays off only those of the speakers.
 */
static void ruxc_sound_add_controls(struct ruxc_sound *s)
{
	int count = s->microphone ? SOUND_CONTROLS : 2;
	struct snd_kcontrol *k;
	int i;

	for (i = 0; i < count; i++) {
		struct snd_kcontrol_new new = {
			.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
			.name = ruxc_sound_mixer[i].name,
			.access = SNDRV_CTL_ELEM_ACCESS_READ,
			.info = ruxc_sound_info,
			.get = ruxc_sound_get,
			.private_value = ruxc_sound_mixer[i].set,
		};

		if (ruxc_sound_writable(&s->volume, new.private_value)) {
			new.access = SNDRV_CTL_ELEM_ACCESS_READWRITE;
			new.put = ruxc_sound_put;
		}
		k = snd_ctl_new1(&new, s);
		if (k && !snd_ctl_add(s->card, k))
			s->controls[i] = k;
	}
}

/**
 * ruxc_sound_volume() - the headset reported its volume
 * @c: client
 * @v: the volume
 */
void ruxc_sound_volume(struct ruxc_client *c, const struct ruxc_hs_volume *v)
{
	struct ruxc_sound *s = c->sound;
	struct ruxc_hs_volume old;
	int i;

	if (!s)
		return;
	scoped_guard(spinlock_irqsave, &s->lock) {
		old = s->volume;
		s->volume = *v;
		/* Not yet passed on: still what the programs see. */
		ruxc_hs_volume_apply(&s->volume, &s->want);
	}
	if (!s->controls[0]) {
		ruxc_sound_add_controls(s);
		return;
	}
	for (i = 0; i < SOUND_CONTROLS; i++)
		if (s->controls[i] &&
		    ruxc_sound_field(&old, ruxc_sound_mixer[i].set) !=
		    ruxc_sound_field(v, ruxc_sound_mixer[i].set))
			snd_ctl_notify(s->card, SNDRV_CTL_EVENT_MASK_VALUE,
				       &s->controls[i]->id);
}

/* ---- the card ---- */

static void ruxc_sound_free(struct snd_card *card)
{
	struct ruxc_sound *s = card->private_data;
	int i;

	for (i = 0; i < SOUND_URBS; i++)
		usb_free_urb(s->urbs[i]);	/* with its buffer */
	kfree(s);
}

/* From now on nothing here touches the receiver. */
static void ruxc_sound_halt(struct ruxc_sound *s)
{
	scoped_guard(spinlock_irqsave, &s->lock)
		s->xd = NULL;
	/* No timer starts any more, and none submits. */
	hrtimer_cancel(&s->timer);
	synchronize_rcu();
	usb_kill_anchored_urbs(&s->anchor);
}

static int ruxc_sound_new_urbs(struct ruxc_sound *s)
{
	struct ruxc_dev *xd = s->xd;
	struct urb *urb;
	u8 *buf;
	int i;

	for (i = 0; i < SOUND_URBS; i++) {
		urb = usb_alloc_urb(0, GFP_KERNEL);
		if (!urb)
			return -ENOMEM;
		s->urbs[i] = urb;
		buf = kmalloc(ruxc_mcu_msg_len(SOUND_FRAME), GFP_KERNEL);
		if (!buf)
			return -ENOMEM;
		usb_fill_bulk_urb(urb, xd->udev,
				  usb_sndbulkpipe(xd->udev, RUXC_EP_OUT), buf,
				  0, ruxc_sound_sent, s);
		urb->transfer_flags |= URB_FREE_BUFFER;
		s->urbs_free |= BIT(i);
	}
	return 0;
}

static int ruxc_sound_new_pcm(struct ruxc_sound *s)
{
	struct snd_pcm *pcm;
	int err;

	err = snd_pcm_new(s->card, "Xbox Headset", 0, 1, s->microphone,
			  &pcm);
	if (err)
		return err;
	pcm->private_data = s;
	strscpy(pcm->name, "Xbox Headset", sizeof(pcm->name));
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &ruxc_sound_ops);
	if (s->microphone)
		snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_CAPTURE,
				&ruxc_sound_ops);
	return snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_VMALLOC, NULL,
					      0, 0);
}

/**
 * ruxc_sound_add() - a headset runs: its sound card
 * @c: client; without an encrypted link the microphone stays off
 * @h: the headset
 */
void ruxc_sound_add(struct ruxc_client *c, const struct ruxc_headset *h)
{
	struct ruxc_dev *xd = c->xd;
	struct ruxc_sound *s;
	struct snd_card *card;
	char path[40] = "";
	int err;

	ruxc_sound_remove(c);
	err = snd_card_new(ruxc_controller_parent(c), -1, "Headset",
			   THIS_MODULE, 0, &card);
	if (err)
		goto fail;
	s = kzalloc_obj(*s, GFP_KERNEL);
	if (!s) {
		err = -ENOMEM;
		goto fail_card;
	}
	s->card = card;
	card->private_data = s;
	card->private_free = ruxc_sound_free;
	spin_lock_init(&s->lock);
	init_usb_anchor(&s->anchor);
	hrtimer_setup(&s->timer, ruxc_sound_tick, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL_SOFT);
	s->xd = xd;
	s->id = h->id;
	s->formats = h->formats;
	s->wcid = c->wcid;
	s->protected_tx = c->protected_tx;
	s->off_air = c->off_air;
	s->microphone = h->microphone;
	s->sim = c->sim && s->microphone;
	memcpy(s->addr, c->addr, RUXC_ADDR_LEN);
	memcpy(s->receiver, xd->radio.addr, RUXC_ADDR_LEN);

	err = ruxc_sound_new_urbs(s);
	if (!err)
		err = ruxc_sound_new_pcm(s);
	if (err)
		goto fail_card;
	usb_make_path(xd->udev, path, sizeof(path));
	strscpy(card->driver, "ruxone_c", sizeof(card->driver));
	strscpy(card->shortname, "Xbox Headset", sizeof(card->shortname));
	snprintf(card->longname, sizeof(card->longname),
		 "Xbox Headset at %s, controller %u", path, c->wcid);
	if (h->reported) {
		s->volume = h->volume;
		ruxc_sound_add_controls(s);
	}
	err = snd_card_register(card);
	if (err) {
		/* A program may have found it already. */
		ruxc_sound_halt(s);
		goto fail_card;
	}

	c->sound = s;
	rcu_assign_pointer(xd->s.sound[c->wcid - 1], s);
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: headset sound on: card %d, plays %u Hz x%u, records %u Hz x%u\n",
			     c->wcid, card->number, ruxc_hs_rate(s->formats.out),
			     ruxc_hs_channels(s->formats.out),
			     s->microphone ? ruxc_hs_rate(s->formats.in) : 0,
			     s->microphone ? ruxc_hs_channels(s->formats.in) : 0);
	return;

fail_card:
	snd_card_free(card);
fail:
	c->sound_tries++;
	c->sound_again_ms = ruxc_now_ms(xd) + SOUND_RETRY_MS;
	dev_err_ratelimited(ruxc_dev_of(xd), "client %d: no sound card for the headset (%d)%s\n",
			    c->wcid, err,
			    c->sound_tries < SOUND_TRIES ? ", trying again" : "");
}

/**
 * ruxc_sound_again() - make a sound card that could not be made
 * @c: client with a running headset, under the session lock
 * @h: the headset
 * @now_ms: current time
 *
 * Return: in how many ms to call it again, or 0.
 */
u64 ruxc_sound_again(struct ruxc_client *c, const struct ruxc_headset *h,
		     u64 now_ms)
{
	if (c->sound || c->sound_tries >= SOUND_TRIES)
		return 0;
	if (now_ms < c->sound_again_ms)
		return c->sound_again_ms - now_ms;
	ruxc_sound_add(c, h);
	return c->sound || c->sound_tries >= SOUND_TRIES ? 0 : SOUND_RETRY_MS;
}

/**
 * ruxc_sound_remove() - remove the sound card of a client's headset, if any
 * @c: client
 *
 * Programs that use it get errors from then on.
 */
void ruxc_sound_remove(struct ruxc_client *c)
{
	struct ruxc_dev *xd = c->xd;
	struct ruxc_sound *s = c->sound;

	if (!s)
		return;
	c->sound = NULL;
	rcu_assign_pointer(xd->s.sound[c->wcid - 1], NULL);
	ruxc_sound_halt(s);
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: headset sound off (%u packets sent, %u dropped, %u failed, %u received)\n",
			     c->wcid, s->sent, s->dropped, s->failed, s->recorded);
	snd_card_free_when_closed(s->card);
}

/* What the headset's microphone recorded, in a frame with other packets. */
void ruxc_sound_microphone(struct ruxc_client *c, const u8 *data, size_t len)
{
	if (c->sound)
		ruxc_sound_samples(c->sound, data, len);
}

/* What programs want changed since the last time. */
void ruxc_sound_take_want(struct ruxc_client *c, struct ruxc_hs_want *want)
{
	memset(want, 0, sizeof(*want));
	if (!c->sound)
		return;
	guard(spinlock_irqsave)(&c->sound->lock);
	*want = c->sound->want;
	c->sound->want.set = 0;
}

/**
 * ruxc_sound_used() - whether a program plays or records
 * @c: client, under the session lock
 *
 * Return: true if one does, or did since the last call.
 */
bool ruxc_sound_used(struct ruxc_client *c)
{
	struct ruxc_sound *s = c->sound;
	bool used;

	if (!s)
		return false;
	guard(spinlock_irqsave)(&s->lock);
	used = s->used || s->play.sub || s->record.sub;
	s->used = false;
	return used;
}
