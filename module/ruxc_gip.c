// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * GIP layer: packet framing, chunked transfers and the host side of one
 * controller.
 *
 * Packet header, chunking and acknowledgments follow xone's bus/protocol.c
 * (GPL-2.0-or-later); the host steps follow the order seen from Windows'
 * driver in a USB capture: announce, IDENTIFY request, chunked identify
 * reply with an acknowledgment per chunk, POWER on and LED on, STATUS,
 * then the AUTH exchange with its own sequence counter, the control
 * message "complete" and the link key. Unlike xone, received packets are
 * not limited to the 58-byte send fragment (controllers send 122-byte
 * chunks), a frame is read for at most five packets, and a stalled or
 * failed exchange is restarted at the controller's keep-alive or after 3 s
 * without one, at most three times per controller session. See NOTICE.md.
 */
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/limits.h>
#include <linux/minmax.h>
#include <linux/slab.h>
#include <linux/stddef.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_driver.h"
#include "ruxc_gip.h"

#define OPT_CHUNK_MASK	(RUXC_GIP_OPT_START | RUXC_GIP_OPT_ACK)

/* ---- packets ---- */

/* Little-endian base-128 value of at most four bytes. */
static int ruxc_gip_varint(const u8 *in, size_t len, u32 *val)
{
	u32 v = 0;
	int i;

	for (i = 0; i < 4; i++) {
		if (i >= len)
			return -EBADMSG;
		v |= (u32)(in[i] & 0x7f) << (7 * i);
		if (!(in[i] & 0x80)) {
			*val = v;
			return i + 1;
		}
	}
	return -EOVERFLOW;
}

static int ruxc_gip_put_varint(u8 *out, u32 val)
{
	int n = 0;

	do {
		out[n] = val & 0x7f;
		val >>= 7;
		if (val)
			out[n] |= 0x80;
		n++;
	} while (val);
	return n;
}

/**
 * ruxc_gip_parse() - one GIP packet from a received frame
 * @in: bytes left in the frame
 * @len: their number
 * @h: the header
 * @payload: its payload, inside @in
 *
 * Bounded: a payload over RUXC_GIP_RX_MAX (RUXC_GIP_AUDIO_MAX for audio)
 * or a chunk offset over 0xffff is refused, and so is a packet longer than
 * what is left.
 *
 * Return: bytes used, or -EBADMSG (truncated), -EOVERFLOW (length field
 * too long) or -EMSGSIZE (oversized).
 */
int ruxc_gip_parse(const u8 *in, size_t len, struct ruxc_gip_hdr *h,
		   const u8 **payload)
{
	size_t used;
	u32 plen, off = 0;
	int n;

	if (len < 4)
		return -EBADMSG;
	n = ruxc_gip_varint(in + 3, len - 3, &plen);
	if (n < 0)
		return n;
	if (plen > (in[0] == RUXC_GIP_AUDIO ? RUXC_GIP_AUDIO_MAX :
		    RUXC_GIP_RX_MAX))
		return -EMSGSIZE;
	used = 3 + n;
	if (in[1] & RUXC_GIP_OPT_CHUNK) {
		n = ruxc_gip_varint(in + used, len - used, &off);
		if (n < 0)
			return n;
		if (off > 0xffff)
			return -EMSGSIZE;
		used += n;
	}
	if (len - used < plen)
		return -EBADMSG;

	h->cmd = in[0];
	h->opt = in[1];
	h->seq = in[2];
	h->len = plen;
	h->offset = off;
	*payload = in + used;
	return used + plen;
}

/**
 * ruxc_gip_encode() - build one GIP packet
 * @out: output
 * @size: its size
 * @cmd: command
 * @opt: options and client id
 * @seq: sequence
 * @offset: chunk offset, or -1 for none
 * @payload: payload
 * @len: its length, below 16384
 *
 * An odd header length is padded as xone does: the length gets a
 * continuation bit and a zero byte.
 *
 * Return: the packet length, or -EINVAL / -ENOSPC.
 */
int ruxc_gip_encode(u8 *out, size_t size, u8 cmd, u8 opt, u8 seq,
		    int offset, const u8 *payload, size_t len)
{
	int lb = len < 128 ? 1 : 2;
	int ob = offset < 0 ? 0 : offset < 128 ? 1 : offset < 16384 ? 2 : 3;
	int actual = 3 + lb + ob;
	size_t hl = actual + (actual & 1);
	size_t pos;

	if (len >= 16384 || offset > 0xffff)
		return -EINVAL;
	if (size < hl + len)
		return -ENOSPC;

	out[0] = cmd;
	out[1] = opt;
	out[2] = seq;
	pos = 3 + ruxc_gip_put_varint(out + 3, len);
	if (actual & 1) {
		out[pos - 1] |= 0x80;
		out[pos++] = 0;
	}
	if (offset >= 0)
		pos += ruxc_gip_put_varint(out + pos, offset);
	if (len)
		memcpy(out + pos, payload, len);
	return hl + len;
}

/* The nine-byte acknowledgment (xone gip_acknowledge_pkt). */
int ruxc_gip_ack_encode(u8 *out, size_t size, const struct ruxc_gip_ack *a)
{
	u8 opt = (a->client & RUXC_GIP_OPT_CLIENT) | RUXC_GIP_OPT_INTERNAL;
	u8 p[9] = { 0, a->cmd, opt };

	put_unaligned_le16(a->length, p + 3);
	put_unaligned_le16(a->remaining, p + 7);
	return ruxc_gip_encode(out, size, RUXC_GIP_ACK, opt, a->seq, -1, p,
			       sizeof(p));
}

int ruxc_gip_ack_parse(const struct ruxc_gip_hdr *h, const u8 *p,
		       struct ruxc_gip_ack *a)
{
	u8 client = h->opt & RUXC_GIP_OPT_CLIENT;

	if (h->cmd != RUXC_GIP_ACK || h->len != 9 ||
	    (h->opt & 0xf0) != RUXC_GIP_OPT_INTERNAL ||
	    p[2] != (client | RUXC_GIP_OPT_INTERNAL))
		return -EINVAL;
	a->cmd = p[1];
	a->client = client;
	a->seq = h->seq;
	a->length = get_unaligned_le16(p + 3);
	a->remaining = get_unaligned_le16(p + 7);
	return 0;
}

/* ---- receiving a chunked transfer ---- */

/* Whether @p is what was received at @pos; by length only without memory. */
static bool ruxc_gip_rx_same(const struct ruxc_gip_rx *rx, size_t pos,
			     const u8 *p, size_t len)
{
	return len && pos + len <= rx->received &&
	       (!rx->buf || !memcmp(rx->buf + pos, p, len));
}

void ruxc_gip_rx_init(struct ruxc_gip_rx *rx, u8 client, u8 *buf, u16 cap)
{
	memset(rx, 0, sizeof(*rx));
	rx->buf = buf;
	rx->cap = cap;
	rx->client = client;
}

void ruxc_gip_rx_clear(struct ruxc_gip_rx *rx)
{
	if (rx->buf)
		memset(rx->buf, 0, rx->received);
	rx->active = false;
	rx->len = 0;
	rx->received = 0;
	rx->asked = false;
	rx->repeats = 0;
}

/* Tell the device how far it got; it goes on from there. */
static int ruxc_gip_rx_ack(struct ruxc_gip_rx *rx, struct ruxc_gip_ack *ack)
{
	ack->cmd = rx->cmd;
	ack->client = rx->client;
	ack->seq = rx->seq;
	ack->length = rx->received;
	ack->remaining = rx->len - rx->received;
	rx->said = jiffies;
	return RUXC_GIP_RX_ACK;
}

/*
 * A chunk is missing before this one. The device sends everything after the
 * acknowledged part again (xone), so this one is not kept. Those that were on
 * their way already bring no further acknowledgment, or it would start over
 * for each; ruxc_gip_rx_again() repeats a lost one.
 */
static int ruxc_gip_rx_gap(struct ruxc_gip_rx *rx, struct ruxc_gip_ack *ack)
{
	if (rx->asked)
		return RUXC_GIP_RX_PENDING;
	rx->asked = true;
	return ruxc_gip_rx_ack(rx, ack);
}

static int ruxc_gip_rx_step(struct ruxc_gip_rx *rx,
			    const struct ruxc_gip_hdr *h, const u8 *p,
			    struct ruxc_gip_ack *ack)
{
	bool start = h->opt & RUXC_GIP_OPT_START;
	u8 opt = h->opt & ~OPT_CHUNK_MASK;
	size_t pos;

	if (!(h->opt & RUXC_GIP_OPT_CHUNK) ||
	    (h->opt & RUXC_GIP_OPT_CLIENT) != rx->client)
		return -EINVAL;

	if (start) {
		if (rx->active) {
			/* Our acknowledgment of the first chunk was lost. */
			if (h->offset == rx->len && h->cmd == rx->cmd &&
			    h->seq == rx->seq && opt == rx->opt &&
			    ruxc_gip_rx_same(rx, 0, p, h->len))
				return rx->asked ? RUXC_GIP_RX_PENDING :
						   ruxc_gip_rx_ack(rx, ack);
			/* Any other: it replaces the unfinished one, as in xone. */
		}
		ruxc_gip_rx_clear(rx);
		if (!h->offset || h->offset > rx->cap || h->len > h->offset)
			return -EMSGSIZE;
		rx->active = true;
		rx->len = h->offset;
		rx->cmd = h->cmd;
		rx->opt = opt;
		rx->seq = h->seq;
		pos = 0;
	} else {
		if (!rx->active)
			return -ENODATA;
		if (h->cmd != rx->cmd || h->seq != rx->seq || opt != rx->opt)
			return -EEXIST;
		pos = h->offset;
	}

	if (!h->len) {
		if (start)
			return -EMSGSIZE;
		/* Not by its offset: some devices send a wrong one (xone). */
		if (rx->received != rx->len)
			return ruxc_gip_rx_gap(rx, ack);
		rx->active = false;
		return RUXC_GIP_RX_COMPLETE;
	}
	if (pos + h->len > rx->len)
		return -EMSGSIZE;
	/* A chunk we already have: acknowledge again. */
	if (ruxc_gip_rx_same(rx, pos, p, h->len))
		return rx->asked ? RUXC_GIP_RX_PENDING :
				   ruxc_gip_rx_ack(rx, ack);
	if (pos > rx->received)
		return ruxc_gip_rx_gap(rx, ack);
	if (pos < rx->received)
		return -ERANGE;
	if (rx->buf)
		memcpy(rx->buf + pos, p, h->len);
	rx->received += h->len;
	rx->asked = false;
	rx->repeats = 0;
	rx->said = jiffies;
	if ((h->opt & RUXC_GIP_OPT_ACK) || rx->received == rx->len)
		return ruxc_gip_rx_ack(rx, ack);
	return RUXC_GIP_RX_PENDING;
}

/**
 * ruxc_gip_rx_accept() - one chunk of a transfer
 * @rx: reassembly state
 * @h: the chunk's header
 * @payload: its payload
 * @ack: filled for RUXC_GIP_RX_ACK
 *
 * Any error drops the transfer: -EINVAL (not a chunk for this client),
 * -ENODATA (no start), -EEXIST (conflicts with the running transfer),
 * -ERANGE (other bytes for a part that is there), -EMSGSIZE (bad length). A
 * missing chunk is none: what came before it is acknowledged again.
 *
 * Return: RUXC_GIP_RX_PENDING, _ACK, _COMPLETE or a negative errno.
 */
int ruxc_gip_rx_accept(struct ruxc_gip_rx *rx, const struct ruxc_gip_hdr *h,
		       const u8 *payload, struct ruxc_gip_ack *ack)
{
	int ret = ruxc_gip_rx_step(rx, h, payload, ack);

	if (ret < 0)
		ruxc_gip_rx_clear(rx);
	return ret;
}

/**
 * ruxc_gip_rx_again() - whether a transfer stands still
 * @rx: reassembly state
 * @ack: filled if it returns true
 * @wait_ms: when to ask again, or 0: not before the next chunk
 *
 * A device waits for the acknowledgment of a chunk before it goes on, some
 * after every one, and all of them before the empty chunk that ends a
 * transfer. If the chunk or the acknowledgment was lost, it waits forever
 * (xone).
 *
 * Return: true if @ack has to be sent (again).
 */
bool ruxc_gip_rx_again(struct ruxc_gip_rx *rx, struct ruxc_gip_ack *ack,
		       u64 *wait_ms)
{
	unsigned long due = rx->said + msecs_to_jiffies(RUXC_GIP_CHUNK_MS);
	unsigned long now = jiffies;

	*wait_ms = 0;
	if (!rx->active || rx->repeats >= RUXC_GIP_CHUNK_REPEATS)
		return false;
	if (time_before(now, due)) {
		*wait_ms = max(jiffies_to_msecs(due - now), 1);
		return false;
	}
	if (++rx->repeats < RUXC_GIP_CHUNK_REPEATS)
		*wait_ms = RUXC_GIP_CHUNK_MS;
	ruxc_gip_rx_ack(rx, ack);
	return true;
}

/* ---- sending a chunked transfer ---- */

/**
 * ruxc_gip_tx_init() - start a chunked send
 * @tx: state
 * @cmd: command
 * @opt: client id and RUXC_GIP_OPT_INTERNAL if wanted
 * @seq: sequence, not 0
 * @data: payload, copied
 * @len: its length, more than @chunk and at most RUXC_GIP_TX_MAX
 * @chunk: fragment size (RUXC_GIP_SEND_CHUNK for the host)
 * @ack_every: ask for an acknowledgment of every chunk (as controllers
 *	do); otherwise of the first and of the last in each window of five
 *
 * Return: 0 or -EINVAL.
 */
int ruxc_gip_tx_init(struct ruxc_gip_tx *tx, u8 cmd, u8 opt, u8 seq,
		     const u8 *data, size_t len, u16 chunk, bool ack_every)
{
	ruxc_gip_tx_clear(tx);
	if (!seq || !chunk || len <= chunk || len > RUXC_GIP_TX_MAX)
		return -EINVAL;
	memcpy(tx->data, data, len);
	tx->len = len;
	tx->chunk = chunk;
	tx->allowed = chunk;
	tx->cmd = cmd;
	tx->opt = opt & ~(OPT_CHUNK_MASK | RUXC_GIP_OPT_CHUNK);
	tx->seq = seq;
	tx->ack_every = ack_every;
	tx->active = true;
	return 0;
}

/**
 * ruxc_gip_tx_next() - the next packet of a chunked send
 * @tx: state
 * @out: output
 * @size: its size
 *
 * Return: the packet length; 0 while waiting for an acknowledgment or
 * when the transfer is over (completion sent, tx->active false); or a
 * negative errno from ruxc_gip_encode().
 */
int ruxc_gip_tx_next(struct ruxc_gip_tx *tx, u8 *out, size_t size)
{
	u8 opt = tx->opt | RUXC_GIP_OPT_CHUNK;
	u16 end;
	int n;

	if (!tx->active || tx->waiting)
		return 0;
	if (tx->sent == tx->len) {
		n = ruxc_gip_encode(out, size, tx->cmd, opt, tx->seq, tx->len,
				    NULL, 0);
		if (n > 0)
			ruxc_gip_tx_clear(tx);
		return n;
	}

	end = min3(tx->len, (u16)(tx->sent + tx->chunk), tx->allowed);
	if (!tx->sent)
		opt |= RUXC_GIP_OPT_START | RUXC_GIP_OPT_ACK;
	if (tx->ack_every || end == tx->len || end == tx->allowed)
		opt |= RUXC_GIP_OPT_ACK;
	n = ruxc_gip_encode(out, size, tx->cmd, opt, tx->seq,
			    tx->sent ? tx->sent : tx->len, tx->data + tx->sent,
			    end - tx->sent);
	if (n < 0)
		return n;
	tx->sent = end;
	tx->waiting = opt & RUXC_GIP_OPT_ACK;
	return n;
}

/**
 * ruxc_gip_tx_ack() - an acknowledgment from the client
 * @tx: state
 * @a: the acknowledgment
 *
 * Sending goes on from the acknowledged byte. An acknowledgment without
 * progress resends from there, at most three times in a row.
 *
 * Return: 0, -EINVAL (not for this transfer) or -ETIMEDOUT (retry limit;
 * the transfer is dropped).
 */
int ruxc_gip_tx_ack(struct ruxc_gip_tx *tx, const struct ruxc_gip_ack *a)
{
	if (!tx->active || !tx->waiting || a->cmd != tx->cmd ||
	    a->client != (tx->opt & RUXC_GIP_OPT_CLIENT) || a->seq != tx->seq ||
	    a->length > tx->sent || a->length < tx->acked ||
	    a->remaining != tx->len - a->length)
		return -EINVAL;

	if (a->length <= tx->acked) {
		if (++tx->retries > 3) {
			ruxc_gip_tx_clear(tx);
			return -ETIMEDOUT;
		}
	} else {
		tx->retries = 0;
	}
	tx->acked = a->length;
	tx->sent = a->length;
	tx->waiting = false;
	tx->allowed = min_t(u32, tx->sent + 5 * tx->chunk, tx->len);
	return 0;
}

void ruxc_gip_tx_clear(struct ruxc_gip_tx *tx)
{
	memzero_explicit(tx->data, tx->len);
	tx->len = 0;
	tx->sent = 0;
	tx->acked = 0;
	tx->retries = 0;
	tx->active = false;
	tx->waiting = false;
}

/* ---- host side of one controller ---- */

/* Status in the answer to a serial number request (xone). */
#define SERIAL_OK		0x00
#define SERIAL_NOT_READY	0x02
#define SERIAL_ATTEMPTS		3	/* per controller session */

#define STATUS_LEN		4
#define STATUS_CONNECTED	0x80	/* xone GIP_STATUS_CONNECTED */

#define POWER_ON		0x00
#define POWER_OFF		0x04	/* xone GIP_PWR_OFF */

#define HEADSET_AUTH_MS		250	/* xone GIP_HS_POWER_ON_DELAY */

static u8 ruxc_gip_next(u8 *seq)
{
	*seq = *seq == 0xff ? 1 : *seq + 1;
	return *seq;
}

static int ruxc_gip_send(struct ruxc_gip_client *c, const u8 *gip,
			 size_t len)
{
	int err = c->link.transport->send(c->link.port, gip, len);

	if (err)
		c->send_failures++;
	return err;
}

/* An internal packet for GIP client @id on the data sequence. */
static int ruxc_gip_send_to(struct ruxc_gip_client *c, u8 id, u8 cmd,
			    const u8 *payload, size_t len)
{
	u8 out[16];
	int n;

	n = ruxc_gip_encode(out, sizeof(out), cmd, RUXC_GIP_OPT_INTERNAL | id,
			    ruxc_gip_next(&c->seq), -1, payload, len);
	return n < 0 ? n : ruxc_gip_send(c, out, n);
}

/* One for the controller itself. */
static int ruxc_gip_send_cmd(struct ruxc_gip_client *c, u8 cmd,
			     const u8 *payload, size_t len)
{
	return ruxc_gip_send_to(c, 0, cmd, payload, len);
}

static void ruxc_gip_ack_packet(struct ruxc_gip_client *c,
				const struct ruxc_gip_hdr *h)
{
	struct ruxc_gip_ack a = {
		.cmd = h->cmd,
		.client = h->opt & RUXC_GIP_OPT_CLIENT,
		.seq = h->seq,
		.length = h->len,
	};
	u8 out[16];
	int n;

	/* A lost acknowledgment makes the controller send again. */
	n = ruxc_gip_ack_encode(out, sizeof(out), &a);
	if (n > 0)
		ruxc_gip_send(c, out, n);
}

static void ruxc_gip_accessory_init(struct ruxc_gip_accessory *a, u8 id)
{
	memset(a, 0, sizeof(*a));
	ruxc_gip_rx_init(&a->rx, id, NULL, U16_MAX);
}

/* Give the memory for its identify reply back. */
static void ruxc_gip_accessory_free(struct ruxc_gip_accessory *a)
{
	kfree(a->rx.buf);
	ruxc_gip_rx_init(&a->rx, a->rx.client, NULL, U16_MAX);
}

/* ---- headset (ruxc_headset.c) ---- */

/* Its sound ends; the driver hears of it only if there was any. */
static void ruxc_gip_headset_silence(struct ruxc_gip_client *c)
{
	if (c->headset.state == RUXC_HS_RUNNING)
		c->link.events->headset_off(c->link.ctx);
}

/* The headset with GIP client id @id is gone. */
static void ruxc_gip_headset_drop(struct ruxc_gip_client *c, u8 id)
{
	if (c->headset.state == RUXC_HS_NONE || c->headset.id != id)
		return;
	ruxc_gip_headset_silence(c);
	memset(&c->headset, 0, sizeof(c->headset));
	c->headset_due = true;
}

/* A headset identified itself; only the first one is used. */
static void ruxc_gip_headset_found(struct ruxc_gip_client *c, u8 id,
				   u16 vendor, u16 product, const u8 *identify,
				   size_t len)
{
	if (c->headset.state != RUXC_HS_NONE || !c->link.events->headset_on)
		return;
	ruxc_hs_init(&c->headset, id, vendor, product, identify, len);
	c->headset_due = true;
}

/**
 * ruxc_gip_samples() - the samples in an AUDIO packet from a headset
 * @payload: its payload
 * @len: its length
 * @samples: set to the samples, which follow a 16-bit flow rate
 *
 * Return: their length in bytes, or -EBADMSG.
 */
int ruxc_gip_samples(const u8 *payload, size_t len, const u8 **samples)
{
	if (len < 2)
		return -EBADMSG;
	*samples = payload + 2;
	return len - 2;
}

/**
 * ruxc_gip_only_samples() - whether a frame has nothing but samples
 * @frame: frame body
 * @len: its length
 * @id: GIP client id of the headset
 *
 * Such a frame may go past ruxc_gip_receive(). Safe in atomic context.
 */
bool ruxc_gip_only_samples(const u8 *frame, size_t len, u8 id)
{
	struct ruxc_gip_hdr h;
	const u8 *p;
	int n, i;

	for (i = 0; len; i++) {
		if (i == RUXC_GIP_PACKETS_MAX || frame[0] != RUXC_GIP_AUDIO)
			return false;
		n = ruxc_gip_parse(frame, len, &h, &p);
		if (n < 0 || h.opt != (RUXC_GIP_OPT_INTERNAL | id) ||
		    h.len < 2)
			return false;
		frame += n;
		len -= n;
	}
	return i;
}

/* An internal message of GIP client @id; true if it was the headset's. */
static bool ruxc_gip_headset_message(struct ruxc_gip_client *c, u8 id, u8 cmd,
				     const u8 *data, size_t len)
{
	struct ruxc_headset *h = &c->headset;
	const u8 *samples;
	int n;

	if (h->state == RUXC_HS_NONE || h->id != id)
		return false;
	switch (cmd) {
	case RUXC_GIP_AUDIO_CONTROL:
		ruxc_hs_control(h, data, len);
		c->headset_due = true;
		return true;
	case RUXC_GIP_AUDIO:
		h->heard = true;
		n = ruxc_gip_samples(data, len, &samples);
		/* Without a key its microphone is off, whatever it sends. */
		if (h->state == RUXC_HS_RUNNING && h->microphone && n > 0)
			c->link.events->headset_samples(c->link.ctx, samples, n);
		return true;
	default:
		return false;
	}
}

/**
 * ruxc_gip_headset_want() - change the headset's volume
 * @c: client
 * @want: what to change; call ruxc_gip_headset_step() afterwards
 */
void ruxc_gip_headset_want(struct ruxc_gip_client *c,
			   const struct ruxc_hs_want *want)
{
	if (c->headset.state == RUXC_HS_RUNNING && c->headset.reported)
		ruxc_hs_want_add(&c->headset.want, want);
}

/* Forget it; the driver hears of it only if it was attached. */
static void ruxc_gip_accessory_detach(struct ruxc_gip_client *c,
				      struct ruxc_gip_accessory *a)
{
	bool attached = a->attached;
	u8 id = a->rx.client;

	ruxc_gip_headset_drop(c, id);
	ruxc_gip_accessory_free(a);
	ruxc_gip_accessory_init(a, id);
	if (attached && c->link.events->accessory_gone)
		c->link.events->accessory_gone(c->link.ctx, id);
}

/*
 * Power on the accessories the driver wants. Unlike in xone only on a
 * protected link: a keyboard is one of them.
 */
static void ruxc_gip_start_accessories(struct ruxc_gip_client *c)
{
	static const u8 power[] = { POWER_ON };
	struct ruxc_gip_accessory *a;
	u8 id;

	if (c->stage != RUXC_GIP_AUTHENTICATED || !c->protected)
		return;
	for (a = c->accessories; a < c->accessories + RUXC_GIP_ACCESSORIES; a++) {
		if (a->power != RUXC_GIP_WANTED)
			continue;
		id = a->rx.client;
		switch (c->link.events->accessory_start(c->link.ctx, id)) {
		case RUXC_GIP_START_NOW:
			break;
		case RUXC_GIP_START_LATER:
			continue;
		case RUXC_GIP_START_NEVER:
			a->power = RUXC_GIP_UNWANTED;
			continue;
		}
		if (ruxc_gip_send_to(c, id, RUXC_GIP_POWER, power,
				     sizeof(power)))
			c->link.events->accessory_stopped(c->link.ctx, id);
		else
			a->power = RUXC_GIP_ON;
	}
}

/* The driver may start a Chatpad now that had to wait. */
void ruxc_gip_accessories_allowed(struct ruxc_gip_client *c)
{
	ruxc_gip_start_accessories(c);
}

/*
 * Those that are on may not be any more: nothing they send counts until they
 * are started again. They are not told.
 */
void ruxc_gip_accessories_stop(struct ruxc_gip_client *c)
{
	struct ruxc_gip_accessory *a;

	for (a = c->accessories; a < c->accessories + RUXC_GIP_ACCESSORIES; a++) {
		if (a->power != RUXC_GIP_ON)
			continue;
		a->power = RUXC_GIP_WANTED;
		c->link.events->accessory_stopped(c->link.ctx, a->rx.client);
	}
}

/* All but the accessories. */
static void ruxc_gip_client_start(struct ruxc_gip_client *c,
				  const struct ruxc_gip_link *link)
{
	memset(c, 0, offsetof(struct ruxc_gip_client, accessories));
	c->link = *link;
	c->last_auth_seq = -1;
	ruxc_gip_rx_init(&c->rx, 0, c->rx_buf, sizeof(c->rx_buf));
}

static void ruxc_gip_client_secrets(struct ruxc_gip_client *c)
{
	ruxc_auth_wipe(&c->auth);
	ruxc_gip_tx_clear(&c->tx);
	ruxc_gip_rx_clear(&c->rx);
	memzero_explicit(c->rx_buf, sizeof(c->rx_buf));
}

/**
 * ruxc_gip_client_init() - state for a new client
 * @c: state, zeroed here
 * @link: the transport and the drivers it is between
 */
void ruxc_gip_client_init(struct ruxc_gip_client *c,
			  const struct ruxc_gip_link *link)
{
	int i;

	ruxc_gip_client_start(c, link);
	memset(&c->headset, 0, sizeof(c->headset));
	c->headset_due = false;
	for (i = 0; i < RUXC_GIP_ACCESSORIES; i++)
		ruxc_gip_accessory_init(&c->accessories[i], i + 1);
}

/* Drop secrets, partial transfers and memory (client removed). */
void ruxc_gip_client_wipe(struct ruxc_gip_client *c)
{
	int i;

	ruxc_gip_client_secrets(c);
	for (i = 0; i < RUXC_GIP_ACCESSORIES; i++)
		ruxc_gip_accessory_free(&c->accessories[i]);
}

/* Start over, but keep the sequence and the accessories. */
static void ruxc_gip_reset(struct ruxc_gip_client *c)
{
	struct ruxc_gip_link link = c->link;
	u8 seq = c->seq;

	ruxc_gip_headset_drop(c, 0);
	ruxc_gip_client_secrets(c);
	ruxc_gip_client_start(c, &link);
	c->seq = seq;
}

/* Drop a partial AUTH transfer in either direction. */
static void ruxc_gip_auth_transfers_clear(struct ruxc_gip_client *c)
{
	ruxc_gip_tx_clear(&c->tx);
	if (c->rx.active && c->rx.cmd == RUXC_GIP_AUTH)
		ruxc_gip_rx_clear(&c->rx);
}

/* The last exchange is over: a headset may play without a key now. */
static void ruxc_gip_auth_over(struct ruxc_gip_client *c)
{
	c->auth_late = false;
	c->headset_due = true;
}

static void ruxc_gip_auth_fail(struct ruxc_gip_client *c, int err,
			       const char *what)
{
	ruxc_auth_wipe(&c->auth);
	ruxc_gip_auth_transfers_clear(c);
	ruxc_gip_auth_over(c);
	/* One that is used without stays in use. */
	if (c->stage != RUXC_GIP_KEYLESS)
		c->stage = RUXC_GIP_AUTH_FAILED;
	dev_info_ratelimited(c->link.dev, "client %d: authentication failed: %s (%d)\n",
			     c->link.id, what, err);
}

/* Chunks of the host AUTH message until one waits for an ACK. */
static int ruxc_gip_pump(struct ruxc_gip_client *c)
{
	u8 out[RUXC_GIP_SEND_CHUNK + 8];
	int n, err;

	while ((n = ruxc_gip_tx_next(&c->tx, out, sizeof(out))) > 0) {
		err = ruxc_gip_send(c, out, n);
		if (err)
			return err;
	}
	return n;
}

static int ruxc_gip_send_auth(struct ruxc_gip_client *c,
			      const struct ruxc_auth_msg *m)
{
	u8 opt = RUXC_GIP_OPT_INTERNAL | (m->ack ? RUXC_GIP_OPT_ACK : 0);
	u8 seq = ruxc_gip_next(&c->auth_seq);
	u8 out[RUXC_GIP_SEND_CHUNK + 8];
	int n;

	if (m->len > RUXC_GIP_SEND_CHUNK) {
		n = ruxc_gip_tx_init(&c->tx, RUXC_GIP_AUTH, opt, seq, m->data,
				     m->len, RUXC_GIP_SEND_CHUNK, false);
		return n ? n : ruxc_gip_pump(c);
	}
	n = ruxc_gip_encode(out, sizeof(out), RUXC_GIP_AUTH, opt, seq, -1,
			    m->data, m->len);
	return n < 0 ? n : ruxc_gip_send(c, out, n);
}

/* Something of the exchange arrived or it starts. */
static void ruxc_gip_auth_moves(struct ruxc_gip_client *c)
{
	c->auth_progress++;
	c->auth_moved = jiffies;
}

/* Input can start. */
static void ruxc_gip_ready(struct ruxc_gip_client *c)
{
	struct ruxc_controls k;

	if (c->link.events->ready)
		c->link.events->ready(c->link.ctx);
	if (!c->link.events->controls || !ruxc_is_instrument(c->class))
		return;
	ruxc_controls_instrument(&k, c->class);
	c->link.events->controls(c->link.ctx, &k);
}

/*
 * Stop all motors. xone sends that as soon as a gamepad is ready: some
 * licensed ones need it before they report any input.
 */
static void ruxc_gip_stop_motors(struct ruxc_gip_client *c)
{
	static const struct ruxc_gp_motors off;
	int err = ruxc_gip_send_rumble(c, &off);

	if (err)
		dev_info_ratelimited(c->link.dev, "client %d: motors not stopped (%d)\n",
				     c->link.id, err);
}

/* The device is a headset itself. */
static bool ruxc_gip_is_headset(const struct ruxc_gip_client *c)
{
	return c->headset.state != RUXC_HS_NONE && !c->headset.id;
}

/*
 * The last attempt failed: a gamepad is used all the same (xone does not even
 * wait for the exchange), without a key or a serial number, and so is a headset
 * of its own, without its microphone. Somebody nearby could send button presses
 * over such a link and listen in, so nothing else is: not what is plugged into
 * a gamepad, and nothing whose link was protected before. An exchange still
 * under way is kept until it stops moving (ruxc_gip_auth_step()), as it may
 * end well.
 */
static void ruxc_gip_use_keyless(struct ruxc_gip_client *c)
{
	c->auth_late = c->stage == RUXC_GIP_AUTHENTICATING;
	c->auth_moved = jiffies;
	c->auth_given_up = true;
	c->stage = RUXC_GIP_KEYLESS;
	c->serial = RUXC_GIP_SERIAL_NONE;
	c->headset_due = true;
	/* A headset may still become an ordinary one: see its start. */
	dev_info_ratelimited(c->link.dev, "client %d: authentication given up after %d attempts%s\n",
			     c->link.id, c->auth_attempts, c->gamepad ?
			     "; the gamepad works without, its link is not encrypted" : "");
	ruxc_gip_ready(c);
	if (c->gamepad)
		ruxc_gip_stop_motors(c);
}

static void ruxc_gip_begin_auth(struct ruxc_gip_client *c)
{
	bool keyless = c->gamepad || (ruxc_gip_is_headset(c) &&
				      ruxc_hs_plays_without_key(&c->headset));
	struct ruxc_auth_msg m;
	int err;

	if (c->auth_attempts >= RUXC_GIP_AUTH_ATTEMPTS) {
		if (keyless && !c->protected && !c->auth_given_up) {
			ruxc_gip_use_keyless(c);
			return;
		}
		c->stage = RUXC_GIP_AUTH_FAILED;
		if (!c->auth_given_up)
			dev_info_ratelimited(c->link.dev, "client %d: authentication given up after %d attempts\n",
					     c->link.id, c->auth_attempts);
		c->auth_given_up = true;
		return;
	}

	ruxc_gip_auth_transfers_clear(c);
	c->auth_attempts++;
	c->last_auth_seq = -1;
	c->auth_progress_valid = false;
	c->auth_moved = jiffies;
	c->stage = RUXC_GIP_AUTHENTICATING;
	dev_info_ratelimited(c->link.dev, "client %d: authentication attempt %d\n",
			     c->link.id, c->auth_attempts);
	ruxc_auth_start(&c->auth, &m);
	err = ruxc_gip_send_auth(c, &m);
	memzero_explicit(&m, sizeof(m));
	if (err)
		ruxc_gip_auth_fail(c, err, "send");
}

static void ruxc_gip_auth_message(struct ruxc_gip_client *c, const u8 *data,
				  size_t len)
{
	struct ruxc_auth_msg m;
	u8 key[RUXC_AUTH_KEY_LEN];
	int ret, err;
	bool late;

	ret = c->link.auth_must_fail ? -ECONNREFUSED :
	      ruxc_auth_receive(&c->auth, data, len, &m, key);
	if (ret < 0) {
		ruxc_gip_auth_fail(c, ret, c->link.auth_must_fail ?
				   "test_auth_fail is set" :
				   ruxc_auth_strerror(ret));
		return;
	}
	err = ruxc_gip_send_auth(c, &m);
	memzero_explicit(&m, sizeof(m));
	if (err) {
		if (ret == RUXC_AUTH_COMPLETE)
			memzero_explicit(key, sizeof(key));
		ruxc_gip_auth_fail(c, err, "send");
		return;
	}
	if (ret != RUXC_AUTH_COMPLETE)
		return;

	/* xone order: "complete" first, then the key. */
	err = c->link.transport->install_key(c->link.port, key);
	memzero_explicit(key, sizeof(key));
	if (err) {
		ruxc_gip_auth_fail(c, err, "key install");
		return;
	}
	late = c->stage == RUXC_GIP_KEYLESS;
	c->auth_late = false;
	c->stage = RUXC_GIP_AUTHENTICATED;
	dev_info_ratelimited(c->link.dev, "client %d: authenticated %u ms after the announce, link key installed\n",
			     c->link.id, jiffies_to_msecs(jiffies - c->t_announce));
	if (late)
		/* In use already; it can give its serial number now. */
		c->serial = RUXC_GIP_SERIAL_WAIT;
	else
		ruxc_gip_ready(c);
}

/*
 * An Elite Series 2 from firmware 5.11 sends its paddles only in raw
 * reports, after this vendor command (xone gip_init_extra_data, xpad).
 */
int ruxc_gip_raw_request(struct ruxc_gip_client *c)
{
	static const u8 req[] = { 0x07, 0x00 };
	u8 out[16];
	int n;

	n = ruxc_gip_encode(out, sizeof(out), RUXC_GP_CMD_RAW_REQUEST,
			    RUXC_GIP_OPT_ACK, ruxc_gip_next(&c->seq), -1,
			    req, sizeof(req));
	return n < 0 ? n : ruxc_gip_send(c, out, n);
}

/* Authenticate right after POWER, as xone does with the Jaguar. */
int ruxc_gip_start_security(struct ruxc_gip_client *c)
{
	c->stage = RUXC_GIP_POWERED;
	ruxc_gip_begin_auth(c);
	return 0;
}

/*
 * Tell the device that the authentication is done, without a handshake: it is
 * ready then and has no link key.
 */
int ruxc_gip_skip_security(struct ruxc_gip_client *c)
{
	struct ruxc_auth_msg m;
	int err;

	ruxc_auth_complete(&m);
	err = ruxc_gip_send_auth(c, &m);
	if (err)
		return err;
	c->stage = RUXC_GIP_KEYLESS;
	/* Asked for only on an encrypted link. */
	c->serial = RUXC_GIP_SERIAL_NONE;
	dev_info_ratelimited(c->link.dev, "client %d: ready without authentication\n",
			     c->link.id);
	ruxc_gip_ready(c);
	return 0;
}

/*
 * POWER on, what the device's driver does then, and LED on for a gamepad; a
 * failed send is retried at STATUS or keep-alive.
 */
static void ruxc_gip_setup(struct ruxc_gip_client *c)
{
	static const u8 power[] = { POWER_ON };
	/* As xone and Windows; ruxc_gp_light_init() starts from it. */
	static const u8 led[] = {
		0, RUXC_GP_LIGHT_SOLID, RUXC_GP_LIGHT_DEFAULT,
	};
	int err;

	err = ruxc_gip_send_cmd(c, RUXC_GIP_POWER, power, sizeof(power));
	if (!err && c->driver && c->driver->start)
		err = c->driver->start(c);
	/* Only gamepads have the light (xone, ruxone-us). */
	if (!err && !c->query.class && !ruxc_is_instrument(c->class))
		err = ruxc_gip_send_cmd(c, RUXC_GIP_LED, led, sizeof(led));
	if (err) {
		if (!c->setup_pending)
			dev_info_ratelimited(c->link.dev, "client %d: power on and LED failed (%d), retrying\n",
					     c->link.id, err);
		c->setup_pending = true;
		return;
	}
	c->setup_pending = false;
	/* An instrument is further already. */
	if (c->stage != RUXC_GIP_IDENTIFIED)
		return;
	c->stage = RUXC_GIP_POWERED;
	c->auth_moved = jiffies;
	dev_info_ratelimited(c->link.dev, "client %d: power on%s sent\n", c->link.id,
			     c->query.class ? "" : " and LED");
}

/*
 * Ask for the serial number as Windows does (USB capture): with the ACK
 * option, which xone leaves out. A failed send counts as an attempt. A
 * gamepad's motors are stopped before the first one (as ruxone-us), unless
 * they were already.
 */
static void ruxc_gip_serial_request(struct ruxc_gip_client *c)
{
	static const u8 ask[] = { RUXC_GIP_GET_SERIAL };
	u8 out[16];
	int n, err;

	if (!c->serial_attempts && c->gamepad && !c->auth_given_up)
		ruxc_gip_stop_motors(c);
	c->serial = RUXC_GIP_SERIAL_ASKED;
	c->serial_attempts++;
	c->serial_keepalive = false;
	n = ruxc_gip_encode(out, sizeof(out), RUXC_GIP_EXTENDED,
			    RUXC_GIP_OPT_INTERNAL | RUXC_GIP_OPT_ACK,
			    ruxc_gip_next(&c->seq), -1, ask, sizeof(ask));
	err = n < 0 ? n : ruxc_gip_send(c, out, n);
	if (err)
		dev_info_ratelimited(c->link.dev, "client %d: serial number request not sent (%d)\n",
				     c->link.id, err);
}

/* The last word on the serial number; @len 0: there is none. */
static void ruxc_gip_serial_done(struct ruxc_gip_client *c, const u8 *serial,
				 size_t len, const char *why)
{
	c->serial = len ? RUXC_GIP_SERIAL_KNOWN : RUXC_GIP_SERIAL_NONE;
	/* The number itself identifies somebody's controller: never logged. */
	if (len)
		dev_info_ratelimited(c->link.dev, "client %d: serial number received (%zu characters)\n",
				     c->link.id, len);
	else
		dev_info_ratelimited(c->link.dev, "client %d: no serial number: %s\n",
				     c->link.id, why);
	if (len && c->link.events->serial)
		c->link.events->serial(c->link.ctx, serial, len);
}

/*
 * At a keep-alive: a request without an answer for a whole interval is
 * repeated, at most three in all. The keep-alive right after a request only
 * starts the interval.
 */
static void ruxc_gip_serial_retry(struct ruxc_gip_client *c)
{
	if (c->serial != RUXC_GIP_SERIAL_ASKED)
		return;
	if (!c->serial_keepalive)
		c->serial_keepalive = true;
	else if (c->serial_attempts < SERIAL_ATTEMPTS)
		ruxc_gip_serial_request(c);
	else
		ruxc_gip_serial_done(c, NULL, 0, c->serial_not_ready ?
				     "not ready" : "no answer");
}

/*
 * An EXTENDED message (xone gip_handle_pkt_extended): sub-command, status,
 * serial number. Only the answer to our request counts.
 */
static void ruxc_gip_extended(struct ruxc_gip_client *c, const u8 *data,
			      size_t len)
{
	const u8 *serial = data + 2;
	int i;

	if (c->serial != RUXC_GIP_SERIAL_ASKED || len < 2 ||
	    data[0] != RUXC_GIP_GET_SERIAL)
		return;
	if (data[1] == SERIAL_NOT_READY) {
		/* Asked again after the next keep-alive interval. */
		c->serial_not_ready = true;
		return;
	}
	if (data[1] != SERIAL_OK) {
		ruxc_gip_serial_done(c, NULL, 0, "refused");
		return;
	}

	len -= 2;
	while (len && !serial[len - 1])
		len--;
	for (i = 0; i < len; i++)
		if (serial[i] <= ' ' || serial[i] > '~')
			break;
	if (i < len || len < RUXC_GIP_SERIAL_MIN || len > RUXC_GIP_SERIAL_MAX)
		ruxc_gip_serial_done(c, NULL, 0, "invalid");
	else
		ruxc_gip_serial_done(c, serial, len, NULL);
}

/*
 * Tell the driver which controls a stick or wheel has, then show it the
 * latest report of a stick: what is held since before is not reported again.
 */
static void ruxc_gip_controls(struct ruxc_gip_client *c,
			      const struct ruxc_controls *k)
{
	const struct ruxc_query *q = &c->query;

	if (c->link.events->controls)
		c->link.events->controls(c->link.ctx, k);
	if (q->last_len && c->link.events->input)
		c->link.events->input(c->link.ctx, RUXC_GIP_INPUT, q->last, q->last_len);
}

static void ruxc_gip_query_done(struct ruxc_gip_client *c,
				const struct ruxc_controls *k)
{
	dev_info_ratelimited(c->link.dev, "client %d: said what controls it has\n",
			     c->link.id);
	ruxc_gip_controls(c, k);
	memset(&c->query, 0, sizeof(c->query));
}

/*
 * Ask a stick or wheel which controls it has, or ask again: only once it is
 * authenticated and its link protected. A failed send counts as an attempt.
 */
static void ruxc_gip_query(struct ruxc_gip_client *c)
{
	u8 request[RUXC_QUERY_MAX], out[16];
	enum ruxc_query_step step;
	struct ruxc_controls k;
	bool silent;
	size_t len;
	int n;

	if (c->stage != RUXC_GIP_AUTHENTICATED || !c->protected)
		return;
	step = ruxc_query_ask(&c->query, request, &len, &silent, &k);
	if (silent)
		dev_info_ratelimited(c->link.dev, "client %d: does not say what controls it has\n",
				     c->link.id);
	switch (step) {
	case RUXC_QUERY_NOTHING:
		break;
	case RUXC_QUERY_SEND:
		n = ruxc_gip_encode(out, sizeof(out), RUXC_GIP_REPORT_REQUEST,
				    0, ruxc_gip_next(&c->seq), -1, request,
				    len);
		if (n > 0)
			ruxc_gip_send(c, out, n);
		break;
	case RUXC_QUERY_ASSUME:
		/* The query stays, for a late answer. */
		ruxc_gip_controls(c, &k);
		break;
	}
}

/**
 * ruxc_gip_protected() - the transport encrypts the link from now on
 * @c: client
 *
 * Asks an authenticated controller for its serial number, once: Windows does
 * it about then (USB capture). A stick or wheel is asked which controls it
 * has. Accessories may be started from now on, and count only in protected
 * frames.
 */
void ruxc_gip_protected(struct ruxc_gip_client *c)
{
	c->protected = true;
	if (c->stage == RUXC_GIP_AUTHENTICATED &&
	    c->serial == RUXC_GIP_SERIAL_WAIT)
		ruxc_gip_serial_request(c);
	/* Repeated at its reports and keep-alives, not by a second call. */
	if (!c->query.attempts)
		ruxc_gip_query(c);
	ruxc_gip_start_accessories(c);
	c->headset_due = true;
}

/*
 * A headset paired with the receiver itself is told its format before it is
 * powered on, and authenticates only after that (xone).
 */
static bool ruxc_gip_auth_waits(const struct ruxc_gip_client *c)
{
	return ruxc_gip_is_headset(c) &&
	       (c->headset.state < RUXC_HS_STARTING ||
		(c->headset.state == RUXC_HS_STARTING && !c->headset.tries));
}

/* Its authentication, when that is due; true if it is to come, in @wait. */
static bool ruxc_gip_headset_auth(struct ruxc_gip_client *c, u64 now_ms,
				  u64 *wait)
{
	u64 due = c->headset.began_ms + HEADSET_AUTH_MS;

	if (c->headset.id || c->stage != RUXC_GIP_IDENTIFIED ||
	    c->headset.state != RUXC_HS_STARTING || !c->headset.tries)
		return false;
	if (now_ms < due) {
		*wait = due - now_ms;
		return true;
	}
	ruxc_gip_begin_auth(c);
	return false;
}

/**
 * ruxc_gip_headset_step() - start the client's headset, set its volume
 * @c: client
 * @now_ms: current time
 *
 * Call it whenever headset_due is set, after ruxc_gip_headset_want(), when
 * another headset of the receiver is gone, and at the time it returns. Does
 * nothing without a headset.
 *
 * Return: in how many ms to call it again, or 0.
 */
u64 ruxc_gip_headset_step(struct ruxc_gip_client *c, u64 now_ms)
{
	struct ruxc_headset *h = &c->headset;
	struct ruxc_hs_allowed allowed;
	struct ruxc_hs_msg msg;
	bool secure = c->protected && c->stage == RUXC_GIP_AUTHENTICATED;
	/*
	 * Not before its last exchange is over: until then it can become an
	 * ordinary one.
	 */
	bool keyless = !h->id && c->stage == RUXC_GIP_KEYLESS && !c->auth_late;
	u64 wait, auth;

	c->headset_due = false;
	if (h->state == RUXC_HS_NONE || h->state == RUXC_HS_FAILED)
		return 0;
	allowed.start = !h->id || secure;
	allowed.sound = secure || keyless;
	allowed.microphone = secure;
	allowed.mono = c->link.transport->headset_room(c->link.port, 1);
	allowed.stereo = c->link.transport->headset_room(c->link.port, 2);

	for (;;) {
		switch (ruxc_hs_step(h, &allowed, now_ms, &msg, &wait)) {
		case RUXC_HS_SEND:
			if (msg.cmd == RUXC_GIP_AUDIO_CONTROL &&
			    h->state == RUXC_HS_AGREEING)
				dev_dbg(c->link.dev, "client %d: headset: format %#04x/%#04x suggested\n",
					c->link.id, h->formats.in,
					h->formats.out);
			/* One that fails is repeated like one not answered. */
			ruxc_gip_send_to(c, h->id, msg.cmd, msg.data, msg.len);
			break;
		case RUXC_HS_ON:
			h->changed = h->reported;
			if (!h->microphone)
				dev_info_ratelimited(c->link.dev, "client %d: the headset plays without authentication, its link is not encrypted and its microphone stays off\n",
						     c->link.id);
			c->link.events->headset_on(c->link.ctx, h);
			break;
		case RUXC_HS_GIVE_UP:
			dev_info_ratelimited(c->link.dev, "client %d: headset without sound: %s\n",
					     c->link.id, h->keyless ?
					     "its link was not encrypted" : h->n_formats ?
					     "no common audio format" :
					     "it lists no audio format");
			/* The device itself is still authenticated. */
			if (!h->id && c->stage == RUXC_GIP_IDENTIFIED)
				ruxc_gip_setup(c);
			return 0;
		case RUXC_HS_WAIT:
			/* Not while a change is under way. */
			if (h->state == RUXC_HS_RUNNING && h->changed &&
			    !h->asking) {
				h->changed = false;
				c->link.events->headset_volume(c->link.ctx, &h->volume);
			}
			if (ruxc_gip_headset_auth(c, now_ms, &auth))
				wait = wait ? min(wait, auth) : auth;
			return wait;
		}
	}
}

/*
 * The controller's keep-alive (about once a second, also while it waits):
 * retry what failed, start authentication if no STATUS came, restart an
 * exchange that made no progress since the last one.
 */
static void ruxc_gip_keepalive(struct ruxc_gip_client *c)
{
	bool stalled;

	switch (c->stage) {
	case RUXC_GIP_IDENTIFIED:
		if (c->setup_pending)
			ruxc_gip_setup(c);
		c->headset_due = true;
		break;
	case RUXC_GIP_POWERED:
	case RUXC_GIP_AUTH_FAILED:
		ruxc_gip_begin_auth(c);
		break;
	case RUXC_GIP_AUTHENTICATING:
		stalled = c->auth_progress_valid &&
			  c->auth_progress == c->auth_progress_seen;
		c->auth_progress_seen = c->auth_progress;
		c->auth_progress_valid = true;
		if (stalled) {
			dev_info_ratelimited(c->link.dev, "client %d: authentication stalled\n",
					     c->link.id);
			ruxc_gip_begin_auth(c);
		}
		break;
	case RUXC_GIP_AUTHENTICATED:
		ruxc_gip_serial_retry(c);
		ruxc_gip_query(c);
		break;
	default:
		break;
	}
}

/**
 * ruxc_gip_auth_step() - go on with one that stopped answering
 * @c: client
 *
 * Starts an authentication that has not moved for RUXC_GIP_AUTH_WAIT_MS, starts
 * it again or gives it up, as at a keep-alive. Not every controller sends
 * those.
 *
 * Return: in how many ms to call it again, or 0.
 */
u64 ruxc_gip_auth_step(struct ruxc_gip_client *c)
{
	unsigned long now = jiffies;
	unsigned long due;

	if (!c->auth_late && (ruxc_gip_connected(c) || c->auth_given_up))
		return 0;
	if (c->stage < RUXC_GIP_POWERED)
		return RUXC_GIP_AUTH_WAIT_MS;
	due = c->auth_moved + msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS);
	if (time_before(now, due))
		return max(jiffies_to_msecs(due - now), 1);
	if (c->auth_late) {
		/* Too late now: whoever answers this is not the controller. */
		ruxc_auth_wipe(&c->auth);
		ruxc_gip_auth_transfers_clear(c);
		ruxc_gip_auth_over(c);
		return 0;
	}
	if (c->stage == RUXC_GIP_AUTHENTICATING)
		dev_info_ratelimited(c->link.dev, "client %d: authentication stalled\n",
				     c->link.id);
	/* A send that fails is tried again the next time. */
	c->auth_moved = jiffies;
	ruxc_gip_begin_auth(c);
	return !c->auth_late && (ruxc_gip_connected(c) || c->auth_given_up) ?
	       0 : RUXC_GIP_AUTH_WAIT_MS;
}

static bool ruxc_gip_transfer_waits(const struct ruxc_gip_rx *rx)
{
	return rx->active && rx->repeats < RUXC_GIP_CHUNK_REPEATS;
}

/* Whether ruxc_gip_chunk_step() has to be called: a transfer is under way. */
bool ruxc_gip_receiving(const struct ruxc_gip_client *c)
{
	int i;

	for (i = 0; i < RUXC_GIP_ACCESSORIES; i++)
		if (ruxc_gip_transfer_waits(&c->accessories[i].rx))
			return true;
	return ruxc_gip_transfer_waits(&c->rx);
}

static u64 ruxc_gip_chunk_again(struct ruxc_gip_client *c,
				struct ruxc_gip_rx *rx)
{
	struct ruxc_gip_ack ack;
	u8 out[16];
	u64 wait;
	int n;

	if (!ruxc_gip_rx_again(rx, &ack, &wait))
		return wait;
	dev_dbg(c->link.dev, "client %d: command %#04x stands still at %u of %u bytes, acknowledged again\n",
		c->link.id, rx->cmd, rx->received, rx->len);
	n = ruxc_gip_ack_encode(out, sizeof(out), &ack);
	if (n > 0)
		ruxc_gip_send(c, out, n);
	return wait;
}

/**
 * ruxc_gip_chunk_step() - acknowledge again what stands still
 * @c: client
 *
 * For transfers from the controller and its accessories.
 *
 * Return: in how many ms to call it again, or 0.
 */
u64 ruxc_gip_chunk_step(struct ruxc_gip_client *c)
{
	u64 ms, wait = ruxc_gip_chunk_again(c, &c->rx);
	int i;

	for (i = 0; i < RUXC_GIP_ACCESSORIES; i++) {
		ms = ruxc_gip_chunk_again(c, &c->accessories[i].rx);
		if (ms)
			wait = wait ? min(wait, ms) : ms;
	}
	return wait;
}

/*
 * Whether an announce repeats the one before the last identify request, sent
 * at @at. The LucidSound LS35X announces itself twice within a few ms; a
 * second request makes it start over and leave after 2 s (xone). A later
 * announce can mean that the request was lost.
 */
static bool ruxc_gip_announce_repeats(bool sent, unsigned long at)
{
	return sent && time_before(jiffies, at +
				   msecs_to_jiffies(RUXC_GIP_ANNOUNCE_MS));
}

static void ruxc_gip_announce(struct ruxc_gip_client *c,
			      const struct ruxc_gip_hdr *h, const u8 *p)
{
	bool first;
	u8 seq;
	int n;
	u8 out[8];

	/* xone handles system commands only with the internal bit. */
	if (!(h->opt & RUXC_GIP_OPT_INTERNAL)) {
		c->not_internal++;
		return;
	}
	if (h->len < RUXC_GIP_ANNOUNCE_LEN) {
		c->bad_frames++;
		dev_info_ratelimited(c->link.dev, "client %d: short announce (%u bytes) ignored\n",
				     c->link.id, h->len);
		return;
	}

	if (!ruxc_gip_connected(c) &&
	    ruxc_gip_announce_repeats(c->identify_sent, c->t_identify))
		return;
	if (c->rx.active && c->stage < RUXC_GIP_IDENTIFIED) {
		/*
		 * The controller announces again about every 0.5 s while it
		 * sends the identify reply. A transfer that moved since the
		 * last announce goes on; one that did not is stuck (seen on
		 * hardware): ask again.
		 */
		if (c->chunk_since_announce) {
			c->chunk_since_announce = false;
			return;
		}
		ruxc_gip_reset(c);
		dev_info_ratelimited(c->link.dev, "client %d: identify transfer stalled, asking again\n",
				     c->link.id);
	} else if (ruxc_gip_connected(c)) {
		/*
		 * The receiver holds the link key now and there is no way to
		 * take it back: ignored, as xone ignores every announce after
		 * the first. A controller that really restarts associates
		 * again and gets a new client. The same goes for one without a
		 * key: its input device stays.
		 */
		if (!c->announces_ignored++)
			dev_info_ratelimited(c->link.dev, "client %d: announce of a connected controller ignored\n",
					     c->link.id);
		return;
	} else if (c->stage >= RUXC_GIP_IDENTIFIED) {
		/* A new controller session before the key: start over. */
		ruxc_gip_reset(c);
		for (n = 0; n < RUXC_GIP_ACCESSORIES; n++)
			ruxc_gip_accessory_detach(c, &c->accessories[n]);
		dev_info_ratelimited(c->link.dev, "client %d: announce again, starting over\n",
				     c->link.id);
	}

	first = c->stage == RUXC_GIP_NEW;
	if (first) {
		c->vendor = get_unaligned_le16(p + 8);
		c->product = get_unaligned_le16(p + 10);
		for (n = 0; n < 4; n++) {
			c->fw[n] = get_unaligned_le16(p + 12 + 2 * n);
			c->hw[n] = get_unaligned_le16(p + 20 + 2 * n);
		}
		c->t_announce = jiffies;
	}

	seq = ruxc_gip_next(&c->seq);
	n = ruxc_gip_encode(out, sizeof(out), RUXC_GIP_IDENTIFY,
			    RUXC_GIP_OPT_INTERNAL, seq, -1, NULL, 0);
	if (n < 0 || ruxc_gip_send(c, out, n)) {
		dev_info_ratelimited(c->link.dev, "client %d: identify request failed\n",
				     c->link.id);
		return;
	}
	c->stage = RUXC_GIP_IDENTIFY_REQUESTED;
	c->identify_sent = true;
	c->t_identify = jiffies;
	c->chunk_since_announce = false;
	if (first)
		dev_info_ratelimited(c->link.dev, "client %d: announce %04x:%04x, firmware %u.%u.%u.%u: identify requested\n",
				     c->link.id, c->vendor, c->product, c->fw[0], c->fw[1],
				     c->fw[2], c->fw[3]);
}

/* Input reports, raw reports and the Guide key go up once it is ready. */
static void ruxc_gip_input(struct ruxc_gip_client *c, u8 cmd,
			   const u8 *data, size_t len)
{
	struct ruxc_controls k;

	if (cmd == RUXC_GIP_INPUT)
		c->input_reports++;
	if (!ruxc_gip_connected(c)) {
		c->early_input++;
		return;
	}
	/* One of a stick or wheel whose input device does not exist yet. */
	if (cmd == RUXC_GIP_INPUT) {
		switch (ruxc_query_report(&c->query, data, len, &k)) {
		case RUXC_QUERY_INPUT:
			break;
		case RUXC_QUERY_READY:
			ruxc_gip_query_done(c, &k);
			break;
		case RUXC_QUERY_WAIT:
			return;
		case RUXC_QUERY_ASK:
			ruxc_gip_query(c);
			return;
		}
	}
	if (c->link.events->input)
		c->link.events->input(c->link.ctx, cmd, data, len);
}

static void ruxc_gip_identified(struct ruxc_gip_client *c, const u8 *data,
				size_t len)
{
	c->stage = RUXC_GIP_IDENTIFIED;
	c->gamepad = ruxc_gp_identify(data, len, &c->feat);
	c->class = ruxc_gp_class(data, len);
	ruxc_query_init(&c->query, c->class, c->vendor, c->product);
	/* An instrument, stick or wheel may list the gamepad class after it. */
	if (c->query.class || ruxc_is_instrument(c->class))
		c->gamepad = false;
	else if (c->gamepad)
		c->class = RUXC_GP_CLASS_GAMEPAD;
	c->driver = ruxc_gip_find_driver(c->class);
	if (c->gamepad)
		ruxc_gp_for_device(&c->feat, c->vendor, c->product,
				   c->fw[0] << 8 | c->fw[1]);
	dev_info_ratelimited(c->link.dev, "client %d: identify reply complete (%zu bytes)\n",
			     c->link.id, len);
	if (c->gamepad)
		dev_info_ratelimited(c->link.dev, "client %d: gamepad (share %d, counters %d, paddles %d, adaptive %d)\n",
				     c->link.id, c->feat.share, c->feat.dli,
				     c->feat.paddles, c->feat.adaptive);
	else
		dev_info_ratelimited(c->link.dev, "client %d: %s%s\n", c->link.id,
				     ruxc_gp_class_name(c->class),
				     c->driver && c->driver->setup_input ? "" :
				     ": no input device");
	if (c->class == RUXC_GP_CLASS_HEADSET) {
		ruxc_gip_headset_found(c, 0, c->vendor, c->product, data, len);
		/* It is powered on once its audio format is agreed. */
		if (ruxc_gip_auth_waits(c))
			return;
	}
	ruxc_gip_setup(c);
}

/* A complete message (one packet or a reassembled transfer). */
static void ruxc_gip_message(struct ruxc_gip_client *c,
			     const struct ruxc_gip_hdr *h, u8 seq,
			     const u8 *data, size_t len)
{
	struct ruxc_controls k;

	if (!(h->opt & RUXC_GIP_OPT_INTERNAL)) {
		if (h->cmd == RUXC_GIP_INPUT ||
		    h->cmd == RUXC_GP_CMD_RAW_REPORT)
			ruxc_gip_input(c, h->cmd, data, len);
		else if (h->cmd == RUXC_GIP_STATIC_CONFIG &&
			 c->stage == RUXC_GIP_AUTHENTICATED &&
			 ruxc_query_config(&c->query, data, len, &k))
			ruxc_gip_query_done(c, &k);
		return;
	}

	if (ruxc_gip_headset_message(c, 0, h->cmd, data, len))
		return;
	switch (h->cmd) {
	case RUXC_GIP_IDENTIFY:
		if (c->stage != RUXC_GIP_IDENTIFY_REQUESTED)
			break;
		ruxc_gip_identified(c, data, len);
		break;
	case RUXC_GP_CMD_VIRTUAL_KEY:
		ruxc_gip_input(c, h->cmd, data, len);
		break;
	case RUXC_GIP_STATUS:
		if (c->link.events->status)
			c->link.events->status(c->link.ctx, data, len);
		/*
		 * Windows starts authentication right after STATUS. An
		 * instrument may answer every POWER with a STATUS: it waits
		 * for the keep-alive.
		 */
		if (c->stage == RUXC_GIP_IDENTIFIED && c->setup_pending &&
		    !ruxc_is_instrument(c->class))
			ruxc_gip_setup(c);
		if (c->stage == RUXC_GIP_POWERED)
			ruxc_gip_begin_auth(c);
		break;
	case RUXC_GIP_KEEPALIVE:
		ruxc_gip_keepalive(c);
		ruxc_gip_start_accessories(c);
		break;
	case RUXC_GIP_EXTENDED:
		ruxc_gip_extended(c, data, len);
		break;
	case RUXC_GIP_AUTH:
		if (c->stage != RUXC_GIP_AUTHENTICATING && !c->auth_late)
			break;
		/* A repeat (our ACK was lost) is acknowledged only. */
		if (c->last_auth_seq == seq)
			break;
		c->last_auth_seq = seq;
		ruxc_gip_auth_moves(c);
		ruxc_gip_auth_message(c, data, len);
		break;
	default:
		break;
	}
}

static void ruxc_gip_chunk(struct ruxc_gip_client *c,
			   const struct ruxc_gip_hdr *h, const u8 *p)
{
	struct ruxc_gip_ack ack;
	bool repeat;
	u8 out[16];
	int ret, n;

	/* A chunk we already have is acknowledged again but is no progress. */
	repeat = c->rx.active && h->cmd == c->rx.cmd && h->seq == c->rx.seq;
	n = c->rx.received;
	ret = ruxc_gip_rx_accept(&c->rx, h, p, &ack);
	if (ret < 0) {
		c->chunk_errors++;
		dev_info_ratelimited(c->link.dev, "client %d: chunk of command %#04x dropped (%d)\n",
				     c->link.id, h->cmd, ret);
		return;
	}
	repeat = repeat && ret != RUXC_GIP_RX_COMPLETE && c->rx.received == n;
	if (!repeat)
		c->chunk_since_announce = true;
	/*
	 * A long certificate may take more than one keep-alive; a message
	 * already handled, sent again, is no progress.
	 */
	if (!repeat && h->cmd == RUXC_GIP_AUTH &&
	    (c->stage == RUXC_GIP_AUTHENTICATING || c->auth_late) &&
	    h->seq != c->last_auth_seq)
		ruxc_gip_auth_moves(c);
	if (ret == RUXC_GIP_RX_ACK) {
		n = ruxc_gip_ack_encode(out, sizeof(out), &ack);
		if (n > 0)
			ruxc_gip_send(c, out, n);
		return;
	}
	if (ret == RUXC_GIP_RX_COMPLETE)
		ruxc_gip_message(c, h, c->rx.seq, c->rx.buf, c->rx.len);
}

static void ruxc_gip_controller_ack(struct ruxc_gip_client *c,
				    const struct ruxc_gip_hdr *h,
				    const u8 *p)
{
	struct ruxc_gip_ack a;
	int err;

	/* Only a chunked host transfer waits for acknowledgments. */
	if (ruxc_gip_ack_parse(h, p, &a) || a.cmd != RUXC_GIP_AUTH ||
	    !c->tx.active)
		return;
	err = ruxc_gip_tx_ack(&c->tx, &a);
	if (err == -ETIMEDOUT) {
		ruxc_gip_auth_fail(c, err, "chunk acknowledgments");
		return;
	}
	if (err)
		return;
	ruxc_gip_auth_moves(c);
	err = ruxc_gip_pump(c);
	if (err)
		ruxc_gip_auth_fail(c, err, "send");
}

/* ---- accessories behind the controller ---- */

static void ruxc_gip_accessory_announce(struct ruxc_gip_client *c,
					struct ruxc_gip_accessory *a,
					const u8 *p, size_t len)
{
	struct ruxc_gip_id dev = { };
	u8 id = a->rx.client;
	u8 out[8];
	int n;

	/* The identify reply is still arriving. */
	if (a->announced && !a->attached && a->rx.active &&
	    a->chunk_since_announce) {
		a->chunk_since_announce = false;
		return;
	}
	if (len >= RUXC_GIP_ANNOUNCE_LEN) {
		dev.vendor = get_unaligned_le16(p + 8);
		dev.product = get_unaligned_le16(p + 10);
		dev.version = p[12] << 8 | p[14];
	}
	if (a->announced && !memcmp(&a->dev, &dev, sizeof(dev)) &&
	    ruxc_gip_announce_repeats(a->identify_sent, a->t_identify))
		return;
	/*
	 * The same one again stays attached and is asked again, as in xone
	 * (which ignores the reply). Otherwise it is new or another one, or
	 * its identify reply was lost.
	 */
	if (!a->attached || memcmp(&a->dev, &dev, sizeof(dev))) {
		ruxc_gip_accessory_detach(c, a);
		a->announced = true;
		a->dev = dev;
		/* Without memory the next announce asks for the reply again. */
		a->rx.buf = kzalloc(RUXC_GIP_ACC_IDENTIFY, GFP_KERNEL);
		if (a->rx.buf)
			a->rx.cap = RUXC_GIP_ACC_IDENTIFY;
	} else if (a->power == RUXC_GIP_ON) {
		/* It may have restarted: no key stays down. */
		a->power = RUXC_GIP_WANTED;
		c->link.events->accessory_stopped(c->link.ctx, id);
	} else if (c->headset.state != RUXC_HS_NONE && c->headset.id == id) {
		ruxc_gip_headset_silence(c);
		ruxc_hs_restart(&c->headset);
		c->headset_due = true;
	}

	n = ruxc_gip_encode(out, sizeof(out), RUXC_GIP_IDENTIFY,
			    RUXC_GIP_OPT_INTERNAL | id,
			    ruxc_gip_next(&c->seq), -1, NULL, 0);
	if (n > 0 && !ruxc_gip_send(c, out, n)) {
		a->identify_sent = true;
		a->t_identify = jiffies;
		dev_dbg(c->link.dev, "client %d: accessory %u asked to identify itself\n",
			c->link.id, id);
	}
}

/*
 * A complete message of an accessory; @data is NULL if it came in chunks that
 * were not kept.
 */
static void ruxc_gip_accessory_message(struct ruxc_gip_client *c,
				       struct ruxc_gip_accessory *a,
				       const struct ruxc_gip_hdr *h,
				       const u8 *data, size_t len)
{
	if (!data || !a->announced || !(h->opt & RUXC_GIP_OPT_INTERNAL))
		return;
	if (h->cmd == RUXC_GIP_IDENTIFY && !a->attached) {
		a->attached = true;
		if (c->link.events->accessory &&
		    c->link.events->accessory(c->link.ctx, a->rx.client, &a->dev, data,
				      len))
			a->power = RUXC_GIP_WANTED;
		if (ruxc_gp_class(data, len) == RUXC_GP_CLASS_HEADSET)
			ruxc_gip_headset_found(c, a->rx.client, a->dev.vendor,
					       a->dev.product, data, len);
		ruxc_gip_accessory_free(a);	/* @data may be in there */
	} else if (h->cmd == RUXC_GIP_STATUS && len >= STATUS_LEN &&
		   !(data[0] & STATUS_CONNECTED)) {
		ruxc_gip_accessory_detach(c, a);
	} else if (ruxc_gip_headset_message(c, a->rx.client, h->cmd, data,
					    len)) {
		return;
	} else if ((h->cmd == RUXC_GIP_HID_REPORT ||
		    h->cmd == RUXC_GP_CMD_VIRTUAL_KEY) &&
		   a->power == RUXC_GIP_ON && len) {
		c->link.events->accessory_input(c->link.ctx, a->rx.client, h->cmd,
					data, len);
	}
}

static void ruxc_gip_accessory_chunk(struct ruxc_gip_client *c,
				     struct ruxc_gip_accessory *a,
				     const struct ruxc_gip_hdr *h,
				     const u8 *p)
{
	struct ruxc_gip_ack ack;
	bool repeat;
	u8 out[16];
	int ret, n;

	/* As for the controller: a repeated chunk is no progress. */
	repeat = a->rx.active && h->cmd == a->rx.cmd && h->seq == a->rx.seq;
	n = a->rx.received;
	ret = ruxc_gip_rx_accept(&a->rx, h, p, &ack);
	if (ret < 0) {
		c->chunk_errors++;
		dev_dbg(c->link.dev, "client %d: accessory %u: chunk of command %#04x dropped (%d)\n",
			c->link.id, a->rx.client, h->cmd, ret);
		return;
	}
	if (ret == RUXC_GIP_RX_COMPLETE) {
		ruxc_gip_accessory_message(c, a, h, a->rx.buf, a->rx.len);
		return;
	}
	if (!repeat || a->rx.received != n)
		a->chunk_since_announce = true;
	if (ret == RUXC_GIP_RX_ACK) {
		n = ruxc_gip_ack_encode(out, sizeof(out), &ack);
		if (n > 0)
			ruxc_gip_send(c, out, n);
	}
}

/* Nothing in it reaches the controller's own state. */
static void ruxc_gip_accessory_packet(struct ruxc_gip_client *c,
				      const struct ruxc_gip_hdr *h,
				      const u8 *p)
{
	struct ruxc_gip_accessory *a;

	a = &c->accessories[(h->opt & RUXC_GIP_OPT_CLIENT) - 1];
	if (h->opt & RUXC_GIP_OPT_CHUNK) {
		ruxc_gip_accessory_chunk(c, a, h, p);
		return;
	}
	if (h->opt & RUXC_GIP_OPT_ACK)
		ruxc_gip_ack_packet(c, h);
	if (h->cmd != RUXC_GIP_ANNOUNCE)
		ruxc_gip_accessory_message(c, a, h, p, h->len);
	else if (h->opt & RUXC_GIP_OPT_INTERNAL)
		ruxc_gip_accessory_announce(c, a, p, h->len);
}

static void ruxc_gip_packet(struct ruxc_gip_client *c,
			    const struct ruxc_gip_hdr *h, const u8 *p,
			    bool protected)
{
	bool chunk = h->opt & RUXC_GIP_OPT_CHUNK;

	c->packets++;
	if (h->opt & RUXC_GIP_OPT_CLIENT)
		c->other_clients++;
	/*
	 * Anybody can send in the clear in the controller's name. Its own frames
	 * are all encrypted once it asked for that (on hardware).
	 */
	if (c->protected && !protected)
		return;
	if (h->opt & RUXC_GIP_OPT_CLIENT) {
		ruxc_gip_accessory_packet(c, h, p);
		ruxc_gip_start_accessories(c);
		return;
	}
	if (chunk) {
		ruxc_gip_chunk(c, h, p);
		return;
	}
	if (h->opt & RUXC_GIP_OPT_ACK)
		ruxc_gip_ack_packet(c, h);
	if (h->cmd == RUXC_GIP_ACK)
		ruxc_gip_controller_ack(c, h, p);
	else if (h->cmd == RUXC_GIP_ANNOUNCE)
		ruxc_gip_announce(c, h, p);
	else
		ruxc_gip_message(c, h, h->seq, p, h->len);
}

/**
 * ruxc_gip_receive() - the GIP bytes of one data frame from the client
 * @c: client state
 * @frame: frame body
 * @len: its length
 * @protected: it came encrypted; once the link is, other frames are dropped
 *
 * At most RUXC_GIP_PACKETS_MAX packets are read; a malformed packet ends
 * the frame (counted, logged rate-limited).
 */
void ruxc_gip_receive(struct ruxc_gip_client *c, const u8 *frame,
		      size_t len, bool protected)
{
	struct ruxc_gip_hdr h;
	const u8 *p;
	int n, i;

	for (i = 0; len; i++) {
		n = i < RUXC_GIP_PACKETS_MAX ?
		    ruxc_gip_parse(frame, len, &h, &p) : -EMSGSIZE;
		if (n < 0) {
			c->bad_frames++;
			dev_info_ratelimited(c->link.dev, "client %d: malformed GIP frame (%d), rest dropped\n",
					     c->link.id, n);
			return;
		}
		ruxc_gip_packet(c, &h, p, protected);
		frame += n;
		len -= n;
	}
}

/**
 * ruxc_gip_send_rumble() - the rumble packet (xone layout)
 * @c: an authenticated client, or a gamepad used without
 * @motors: their levels
 *
 * Return: 0, or the send error.
 */
int ruxc_gip_send_rumble(struct ruxc_gip_client *c,
			 const struct ruxc_gp_motors *motors)
{
	u8 p[RUXC_GP_RUMBLE_LEN];
	u8 out[RUXC_GP_RUMBLE_LEN + 8];
	int n;

	if (!ruxc_gip_drives(c))
		return -EAGAIN;
	ruxc_gp_rumble_payload(p, motors);
	n = ruxc_gip_encode(out, sizeof(out), RUXC_GP_CMD_RUMBLE, 0,
			    ruxc_gip_next(&c->seq), -1, p, sizeof(p));
	return n < 0 ? n : ruxc_gip_send(c, out, n);
}

/**
 * ruxc_gip_send_light() - the LED packet (Guide light)
 * @c: an authenticated client, or a gamepad used without
 * @light: mode and brightness
 *
 * Return: 0, or the send error.
 */
int ruxc_gip_send_light(struct ruxc_gip_client *c,
			struct ruxc_gp_light light)
{
	u8 p[RUXC_GP_LIGHT_LEN];

	if (!ruxc_gip_drives(c))
		return -EAGAIN;
	ruxc_gp_light_payload(p, light);
	return ruxc_gip_send_cmd(c, RUXC_GIP_LED, p, sizeof(p));
}

/**
 * ruxc_gip_power_off() - tell the controller to switch itself off
 * @c: client, at any stage
 *
 * The caller must not hand over the controller's frames after that: the
 * handshake would tell it to stay on.
 *
 * Return: 0, or the send error.
 */
int ruxc_gip_power_off(struct ruxc_gip_client *c)
{
	static const u8 power[] = { POWER_OFF };

	return ruxc_gip_send_cmd(c, RUXC_GIP_POWER, power, sizeof(power));
}

void ruxc_off_init(struct ruxc_off_timer *t, u64 now_ms)
{
	memset(t, 0, sizeof(*t));
	t->asked_ms = now_ms;
}

/**
 * ruxc_off_poll() - the next step of switching a controller off
 * @t: timer
 * @now_ms: current time
 * @wait_ms: for RUXC_OFF_WAIT, when to ask again (never 0)
 *
 * Return: what to do now.
 */
enum ruxc_off_step ruxc_off_poll(const struct ruxc_off_timer *t, u64 now_ms,
				 u64 *wait_ms)
{
	u64 end = t->asked_ms + RUXC_OFF_GRACE_MS;
	u64 retry = t->tried_ms + RUXC_OFF_RETRY_MS;

	if (now_ms >= end || (!t->reached && t->tries >= RUXC_OFF_TRIES))
		return RUXC_OFF_DROP;
	if (!t->reached && (!t->tries || now_ms >= retry))
		return RUXC_OFF_SEND;
	*wait_ms = (t->reached ? end : min(retry, end)) - now_ms;
	return RUXC_OFF_WAIT;
}

/* A send ended at @now_ms; @reached: the receiver took it. */
void ruxc_off_sent(struct ruxc_off_timer *t, bool reached, u64 now_ms)
{
	t->reached = reached;
	t->tries++;
	t->tried_ms = now_ms;
}
