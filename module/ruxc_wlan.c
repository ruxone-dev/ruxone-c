// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Radio and client helpers without USB access.
 *
 * The channel table, the SWITCH_CHANNEL and candidate payloads, EFUSE power
 * and crystal values, the beacon, the pair and association responses and the
 * receive message layout follow xone's transport/mt76.c and dongle.c
 * (GPL-2.0-or-later). The three template frames follow Windows' driver as
 * seen in USB captures; the channel load policy is this project's. See
 * NOTICE.md.
 */
#include <linux/array_size.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_wlan.h"

#define UNII_1		1
#define UNII_3		5

#define CH(i, b, w, g, s) { .index = i, .band = b, .bw = w, .group = g, .scan = s }

/* Three 2.4 GHz channels first, then nine 5 GHz ones (xone's table). */
const struct ruxc_channel ruxc_channels[RUXC_CHANNELS] = {
	CH(1, 1, RUXC_BW_20, 0, true),
	CH(6, 2, RUXC_BW_20, 0, true),
	CH(11, 3, RUXC_BW_20, 0, true),
	CH(36, 1, RUXC_BW_40, UNII_1, true),
	CH(40, 1, RUXC_BW_40, UNII_1, false),
	CH(44, 2, RUXC_BW_40, UNII_1, true),
	CH(48, 2, RUXC_BW_40, UNII_1, false),
	CH(149, 1, RUXC_BW_80, UNII_3, true),
	CH(153, 1, RUXC_BW_80, UNII_3, false),
	CH(157, 2, RUXC_BW_80, UNII_3, true),
	CH(161, 2, RUXC_BW_80, UNII_3, false),
	CH(165, 2, RUXC_BW_80, UNII_3, false),
};

#define EE_TX_POWER_2G	0x0056
#define EE_TX_POWER_5G	0x0062
#define EE_POWER_GROUP	5

/* Index of channel @number in ruxc_channels, or -EINVAL. */
int ruxc_channel_find(u8 number)
{
	int i;

	for (i = 0; i < RUXC_CHANNELS; i++)
		if (ruxc_channels[i].index == number)
			return i;
	return -EINVAL;
}

/*
 * For the slots 0 to 16 the attributes, the IVs and the keys, then both banks
 * of shared keys (8 BSS with 4 keys each) and of their modes. The slots 1 to
 * 16 are the clients'.
 */
static const struct {
	u32 start, len;
} key_tables[] = {
	{ 0xa800, 17 * 4 },
	{ 0xa000, 17 * 8 },
	{ 0x8000, 17 * 32 },
	{ 0xac00, 8 * 4 * 32 },
	{ 0xb400, 8 * 4 * 32 },
	{ 0xb000, 4 * 4 },
	{ 0xb3f0, 4 * 4 },
};

/**
 * ruxc_key_table_part() - one of the writes that clear the key tables
 * @i: which one, from 0
 * @offset: where it starts
 *
 * Return: its length, at most RUXC_KEY_BURST, or 0 after the last one.
 */
size_t ruxc_key_table_part(unsigned int i, u32 *offset)
{
	unsigned int t, parts;

	for (t = 0; t < ARRAY_SIZE(key_tables); t++, i -= parts) {
		parts = DIV_ROUND_UP(key_tables[t].len, RUXC_KEY_BURST);
		if (i >= parts)
			continue;
		*offset = key_tables[t].start + i * RUXC_KEY_BURST;
		return min(key_tables[t].len - i * RUXC_KEY_BURST,
			   RUXC_KEY_BURST);
	}
	return 0;
}

/* SWITCH_CHANNEL payload, RUXC_SWITCH_LEN bytes. */
void ruxc_switch_payload(const struct ruxc_channel *ch, u8 *out)
{
	memset(out, 0, RUXC_SWITCH_LEN);
	out[0] = ch->index;
	put_unaligned_le16(0x0101, out + 4);
	out[16] = ch->bw;
	out[17] = ch->power;
	out[18] = ch->scan;
}

/*
 * SWITCH_CHANNEL payload for a switch that the firmware makes @delay_us
 * after the receiver time @tsf_low, as Windows sends it (USB capture).
 */
void ruxc_timed_switch_payload(const struct ruxc_channel *ch, u32 tsf_low,
			       u32 delay_us, u8 *out)
{
	ruxc_switch_payload(ch, out);
	out[7] = 2;	/* timed */
	put_unaligned_le32(tsf_low, out + 8);
	put_unaligned_le32(delay_us, out + 12);
	/* Windows set the scan byte for a move to 153, not for the others. */
	out[18] = ch->index == 153;
}

/* EFUSE address of the channel's 8-byte TX power entry. */
u16 ruxc_power_entry_addr(const struct ruxc_channel *ch)
{
	if (ch->bw == RUXC_BW_20)
		return EE_TX_POWER_2G;
	return EE_TX_POWER_5G + ch->group * EE_POWER_GROUP;
}

/* Target power plus the band's signed offset (bit 7 valid, bit 6 sign). */
u8 ruxc_channel_power(const struct ruxc_channel *ch, const u8 *entry)
{
	int i = ch->bw == RUXC_BW_20 ? 4 : 5;
	u8 target = entry[i];
	u8 offset = entry[i + ch->band];

	if (!(offset & 0x80))
		return target;
	if (offset & 0x40)
		return target + (offset & 0x3f);
	return target - (offset & 0x3f);
}

/* XTAL_TRIM_2 alone is enough unless its high byte is 0 or 0xff. */
bool ruxc_crystal_needs_trim1(const u8 *trim2)
{
	return trim2[3] == 0 || trim2[3] == 0xff;
}

/* Crystal trim from the EFUSE words; @trim1 may be NULL when not needed. */
u16 ruxc_crystal_trim(const u8 *trim2, const u8 *trim1)
{
	u16 val = trim2[3] << 8 | trim2[2];
	int offset = val & 0x7f;

	if ((val & 0xff) == 0xff)
		offset = 0;
	else if (val & 0x80)
		offset = -offset;

	val >>= 8;
	if (val == 0 || val == 0xff) {
		val = trim1 ? ((trim1[3] << 8 | trim1[2]) & 0xff) : 0;
		if (val == 0 || val == 0xff)
			val = 0x14;
	}
	return (u16)((val & 0x7f) + offset);
}

/* Controllers connect only to 62:45:bX:… addresses. */
void ruxc_radio_address(const u8 *fuse, u8 *addr)
{
	static const u8 prefix[] = { 0x62, 0x45, 0xbd };

	memcpy(addr, fuse, RUXC_ADDR_LEN);
	if (addr[0] != 0x62)
		memcpy(addr, prefix, sizeof(prefix));
}

/* SET_CHAN_CANDIDATES data: flag, chosen, count, the other channels. */
void ruxc_candidates_payload(const struct ruxc_channel *chs, int chosen,
			     u32 flag, u8 *out)
{
	int i, n = 3;

	put_unaligned_le32(flag, out);
	put_unaligned_le32(chs[chosen].index, out + 4);
	put_unaligned_le32(RUXC_CHANNELS - 1, out + 8);
	for (i = 0; i < RUXC_CHANNELS; i++)
		if (i != chosen)
			put_unaligned_le32(chs[i].index, out + 4 * n++);
}

/* ---- channel load policy ---- */

/**
 * ruxc_busy_load() - busy share of one counter interval
 * @idle_us: idle time read from the receiver
 * @busy_us: busy time
 * @load: thousandths of a percent busy, on success
 *
 * Return: 0, or -EINVAL for an empty interval.
 */
int ruxc_busy_load(u32 idle_us, u32 busy_us, u32 *load)
{
	u64 total = (u64)idle_us + busy_us;

	if (!total)
		return -EINVAL;
	*load = div64_u64((u64)busy_us * RUXC_LOAD_FULL, total);
	return 0;
}

/* Negative if channel @a is the better choice: quieter, then upper band. */
static int load_cmp(const u32 *loads, int a, int b)
{
	if (loads[a] != loads[b])
		return loads[a] < loads[b] ? -1 : 1;
	return (int)ruxc_channels[b].group - (int)ruxc_channels[a].group;
}

static int quietest(const u32 *loads, int from, int to)
{
	int i, best = from;

	for (i = from + 1; i < to; i++)
		if (load_cmp(loads, i, best) < 0)
			best = i;
	return best;
}

/**
 * ruxc_pick_by_load() - operating channel from a survey
 * @loads: RUXC_CHANNELS loads in table order
 * @preferred: index of the preferred channel
 *
 * Keeps the preferred channel at up to 10 % busy (a 2.4 GHz preference only
 * when every 5 GHz channel is busier than that); otherwise the quietest
 * 5 GHz channel, upper band on a tie, unless all 5 GHz channels are over
 * 10 % and a 2.4 GHz channel is quieter.
 *
 * Return: index of the chosen channel.
 */
int ruxc_pick_by_load(const u32 *loads, int preferred)
{
	int best5 = quietest(loads, RUXC_FIRST_5GHZ, RUXC_CHANNELS);
	bool busy5 = loads[best5] > RUXC_LOAD_PREFER_MAX;
	int best2;

	if (loads[preferred] <= RUXC_LOAD_PREFER_MAX &&
	    (preferred >= RUXC_FIRST_5GHZ || busy5))
		return preferred;
	if (busy5) {
		best2 = quietest(loads, 0, RUXC_FIRST_5GHZ);
		if (loads[best2] < loads[best5])
			return best2;
	}
	return best5;
}

/*
 * @loads with those of the channels in @elsewhere, which the driver's other
 * receivers use, raised so far that a quiet free channel is preferred.
 */
void ruxc_count_elsewhere(const u32 *loads, u16 elsewhere, u32 *out)
{
	int i;

	for (i = 0; i < RUXC_CHANNELS; i++)
		out[i] = elsewhere & BIT(i) ?
			max_t(u32, loads[i], 2 * RUXC_LOAD_PREFER_MAX) :
			loads[i];
}

struct alt_rank {
	const u32 *loads;
	const u8 *networks;
	u16 elsewhere;
};

/* Negative if @a is the better alternate. */
static int alt_cmp(const struct alt_rank *r, int a, int b)
{
	bool taken_a = r->elsewhere & BIT(a), taken_b = r->elsewhere & BIT(b);
	bool busy_a = r->loads[a] > RUXC_LOAD_PREFER_MAX;
	bool busy_b = r->loads[b] > RUXC_LOAD_PREFER_MAX;

	if (taken_a != taken_b)
		return taken_a ? 1 : -1;
	if (busy_a != busy_b)
		return busy_a ? 1 : -1;
	if (r->networks[a] != r->networks[b])
		return (int)r->networks[a] - (int)r->networks[b];
	return load_cmp(r->loads, a, b);
}

/**
 * ruxc_alternates() - three alternative channels for the beacon
 * @loads: RUXC_CHANNELS loads in table order, from ruxc_count_elsewhere()
 * @networks: networks that controllers found per channel, or
 *	RUXC_NETWORKS_UNKNOWN
 * @elsewhere: channels (BIT(index)) of the driver's other receivers
 * @chosen: index of the operating channel
 * @alt: three channel numbers, best first; 0 where none is eligible
 *
 * Other receivers' channels come last, then those over 10 % busy; among the
 * quiet ones those with the fewest networks come first, then
 * ruxc_pick_by_load()'s order. At most one 2.4 GHz channel, and only one
 * at up to 10 % busy.
 */
void ruxc_alternates(const u32 *loads, const u8 *networks, u16 elsewhere,
		     int chosen, u8 *alt)
{
	const struct alt_rank rank = { loads, networks, elsewhere };
	int order[RUXC_CHANNELS];
	int i, j, n = 0, tmp;
	bool used2 = false;

	/* Stable insertion sort: equal channels keep table order. */
	for (i = 0; i < RUXC_CHANNELS; i++) {
		order[i] = i;
		for (j = i; j > 0 && alt_cmp(&rank, order[j], order[j - 1]) < 0; j--) {
			tmp = order[j];
			order[j] = order[j - 1];
			order[j - 1] = tmp;
		}
	}

	memset(alt, 0, 3);
	for (i = 0; i < RUXC_CHANNELS && n < 3; i++) {
		j = order[i];
		if (j == chosen)
			continue;
		if (j < RUXC_FIRST_5GHZ) {
			if (used2 || loads[j] > RUXC_LOAD_PREFER_MAX)
				continue;
			used2 = true;
		}
		alt[n++] = ruxc_channels[j].index;
	}
}

/* ---- frames ---- */

#define FC_ASSOC_RESP	0x0010
#define FC_PROBE_REQ	0x0040
#define FC_RESERVED	0x0070
#define FC_BEACON	0x0080
#define MS_RESERVED	0x70
#define MS_PAIR_RESP	0x02

#define TXWI_LEN	20
#define HDR_LEN		24
#define TXWI_OFDM	BIT(13)
#define TXWI_TS		BIT(3)
#define TXWI_DENSITY_4	(5 << 5)
#define ACK_REQ		0x01
#define ACK_NSEQ	0x02

static void txwi(u8 *out, u16 flags, u8 ack, u8 wcid, u16 len)
{
	memset(out, 0, TXWI_LEN);
	put_unaligned_le16(flags, out);
	put_unaligned_le16(TXWI_OFDM, out + 2);
	out[4] = ack;
	out[5] = wcid;
	put_unaligned_le16(len, out + 6);
}

static void hdr(u8 *out, u16 fc, const u8 *da, const u8 *sa, const u8 *bssid)
{
	memset(out, 0, HDR_LEN);
	put_unaligned_le16(fc, out);
	memcpy(out + 4, da, RUXC_ADDR_LEN);
	memcpy(out + 10, sa, RUXC_ADDR_LEN);
	memcpy(out + 16, bssid, RUXC_ADDR_LEN);
}

static const u8 bcast[RUXC_ADDR_LEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const u8 zero[RUXC_ADDR_LEN];

/* A RUXC_TEMPLATE_LEN template: TXWI, header, body, zero fill. */
static void template(u8 *out, u8 ack, u16 fc, const u8 *da, const u8 *sa,
		     const u8 *bssid, const u8 *body, size_t body_len)
{
	memset(out, 0, RUXC_TEMPLATE_LEN);
	txwi(out, 0, ack, 0, HDR_LEN + body_len);
	hdr(out + TXWI_LEN, fc, da, sa, bssid);
	memcpy(out + TXWI_LEN + HDR_LEN, body, body_len);
}

/* Broadcast probe request, empty SSID, eight OFDM rates (slot at 0xd000). */
void ruxc_template_probe(const u8 *addr, u8 *out)
{
	static const u8 body[] = {
		0x00, 0x00, 0x01, 0x08, 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48,
		0x60, 0x6c,
	};

	template(out, ACK_NSEQ, FC_PROBE_REQ, bcast, addr, bcast, body,
		 sizeof(body));
}

/* Microsoft management frame with two channels (slot at 0xd200). */
void ruxc_template_pair(const u8 *addr, u8 c1, u8 c2, u8 *out)
{
	const u8 body[] = { 0x70, 0x0f, 0x10, 0x00, c1, c2, 0, 0, 0, 0 };

	template(out, ACK_NSEQ, FC_RESERVED, bcast, addr, addr, body,
		 sizeof(body));
}

/* Association response (slot at 0xd400). */
void ruxc_template_assoc(const u8 *addr, u8 *out)
{
	static const u8 body[] = {
		0x00, 0x00, 0x10, 0x01, 0x00, 0x0f, 0, 0, 0, 0, 0, 0,
	};

	template(out, 0x03, FC_ASSOC_RESP, zero, addr, addr, body,
		 sizeof(body));
}

/*
 * Beacon, RUXC_BEACON_LEN bytes: TXWI with hardware timestamp, header,
 * timestamp, interval 100 TU, capability 0xc631, empty SSID and the
 * Microsoft element (pair flag, three alternative channels, channel).
 */
void ruxc_beacon(const u8 *addr, u8 channel, bool pair, const u8 *alt,
		 u8 *out)
{
	static const u8 ie[] = {
		0x00, 0x00, 0xdd, 0x10, 0x00, 0x50, 0xf2, 0x11, 0x01, 0x10,
	};
	u8 *p = out + TXWI_LEN + HDR_LEN;

	memset(out, 0, RUXC_BEACON_LEN);
	txwi(out, TXWI_TS, ACK_NSEQ, 0, RUXC_BEACON_LEN - TXWI_LEN);
	hdr(out + TXWI_LEN, FC_BEACON, bcast, addr, addr);
	put_unaligned_le16(100, p + 8);
	put_unaligned_le16(0xc631, p + 10);
	p += 12;
	memcpy(p, ie, sizeof(ie));
	p[10] = pair;
	memcpy(p + 11, alt, 3);
	p[14] = channel;
}

/* The flag Windows sets from the notice of a channel switch until its end. */
void ruxc_beacon_switching(u8 *beacon)
{
	beacon[RUXC_BEACON_IES + 10] |= 0x08;
}

/* TXWI requesting an ACK, then @frame: the payload of a WLAN packet. */
static int wlan_payload(u8 *out, size_t len, const u8 *frame, size_t frame_len)
{
	if (len < TXWI_LEN + frame_len)
		return -ENOSPC;
	txwi(out, TXWI_DENSITY_4, ACK_REQ, 0xff, frame_len);
	memcpy(out + TXWI_LEN, frame, frame_len);
	return TXWI_LEN + frame_len;
}

/* Pair response to @client (TXWI and frame); returns the length. */
int ruxc_pair_response(const u8 *rx, const u8 *client, u8 *out, size_t len)
{
	static const u8 body[] = {
		MS_RESERVED, MS_PAIR_RESP,
		0x00, 0x45, 0x55, 0x01, 0x0f, 0x8f, 0xff, 0x87, 0x1f,
	};
	u8 frame[HDR_LEN + sizeof(body)];

	hdr(frame, FC_RESERVED, client, rx, rx);
	memcpy(frame + HDR_LEN, body, sizeof(body));
	return wlan_payload(out, len, frame, sizeof(frame));
}

/* Association response to @client: capability 0, status 0x0110, AID 0x0f00. */
int ruxc_assoc_response(const u8 *rx, const u8 *client, u8 *out, size_t len)
{
	u8 frame[HDR_LEN + 14] = { };

	hdr(frame, FC_ASSOC_RESP, client, rx, rx);
	put_unaligned_le16(0x0110, frame + HDR_LEN + 2);
	put_unaligned_le16(0x0f00, frame + HDR_LEN + 4);
	return wlan_payload(out, len, frame, sizeof(frame));
}

#define FC_QOS_FROM_DS	0x0288
#define FC_PROTECTED	0x4000
#define QOS_HDR_LEN	26
#define CMD_INFO_LEN	8
#define QUEUE_AUDIO	2
#define GIP_DURATION	144

/* IV of a newly installed link key (Windows' driver, USB capture). */
const u8 ruxc_wcid_iv[8] = { 0x01, 0x00, 0x00, 0x20 };

/*
 * GIP bytes to a client as xone_dongle_prep_packet() frames them: command
 * info (data queue, slot), TXWI asking for an ACK, QoS data header from
 * the DS (duration 144), QoS control and two bytes of padding. Returns
 * the length or -ENOSPC.
 */
int ruxc_gip_frame(const u8 *rx, u8 wcid, const u8 *client, bool protected,
		   const u8 *gip, size_t gip_len, u8 *out, size_t len)
{
	u16 fc = FC_QOS_FROM_DS | (protected ? FC_PROTECTED : 0);
	u8 *h = out + CMD_INFO_LEN + TXWI_LEN;

	if (len < RUXC_GIP_FRAME_HDR + gip_len || !wcid ||
	    wcid > RUXC_MAX_CLIENTS)
		return -ENOSPC;
	memset(out, 0, RUXC_GIP_FRAME_HDR);
	out[3] = wcid - 1;
	txwi(out + CMD_INFO_LEN, TXWI_DENSITY_4, ACK_REQ, wcid - 1,
	     QOS_HDR_LEN + gip_len);
	hdr(h, fc, client, rx, rx);
	put_unaligned_le16(GIP_DURATION, h + 2);
	memcpy(out + RUXC_GIP_FRAME_HDR, gip, gip_len);
	return RUXC_GIP_FRAME_HDR + gip_len;
}

/* The same with headset samples: on the receiver's queue for them (xone). */
int ruxc_audio_frame(const u8 *rx, u8 wcid, const u8 *client, bool protected,
		     const u8 *gip, size_t gip_len, u8 *out, size_t len)
{
	int n = ruxc_gip_frame(rx, wcid, client, protected, gip, gip_len, out,
			       len);

	if (n > 0)
		out[2] = QUEUE_AUDIO;
	return n;
}

/*
 * A client command (xone_mt76_send_client_command): command info, TXWI,
 * reserved management frame with 0x70 @cmd and @data. Returns the length
 * or -ENOSPC.
 */
int ruxc_client_command(const u8 *rx, u8 wcid, const u8 *client, u8 cmd,
			const u8 *data, size_t data_len, u8 *out, size_t len)
{
	size_t flen = HDR_LEN + 2 + data_len;
	u8 *f = out + CMD_INFO_LEN + TXWI_LEN;

	if (len < CMD_INFO_LEN + TXWI_LEN + flen || !wcid ||
	    wcid > RUXC_MAX_CLIENTS)
		return -ENOSPC;
	memset(out, 0, CMD_INFO_LEN);
	out[3] = wcid - 1;
	txwi(out + CMD_INFO_LEN, TXWI_DENSITY_4, ACK_REQ, wcid - 1, flen);
	hdr(f, FC_RESERVED, client, rx, rx);
	f[HDR_LEN] = MS_RESERVED;
	f[HDR_LEN + 1] = cmd;
	if (data_len)
		memcpy(f + HDR_LEN + 2, data, data_len);
	return CMD_INFO_LEN + TXWI_LEN + flen;
}

/*
 * RUXC_CLIENT_SWITCH data, RUXC_CLIENT_SWITCH_LEN bytes: be on @channel
 * from the receiver time @target on; that clock reads @now.
 */
void ruxc_switch_notice(u8 channel, u64 now, u64 target, u8 *out)
{
	memset(out, 0, RUXC_CLIENT_SWITCH_LEN);
	put_unaligned_le64(now, out);
	out[8] = channel;
	put_unaligned_le64(target, out + 9);
}

/* ---- receive ---- */

#define RX_MAX		0x8400
#define FCE_LEN		4
#define RXWI_LEN	32
#define RXINFO_ICVERR	BIT(9)
#define RXINFO_MICERR	BIT(10)
#define RXINFO_L2PAD	BIT(14)
#define EVT_BUTTON	0x04
#define EVT_PACKET_RX	0x0c
#define EVT_CLIENT_LOST	0x0e
#define MS_PAIR_REQ	0x01
#define MS_SWITCHED	0x04
#define MS_SURVEY	0x08
#define MS_ENCRYPT	0x10

static bool valid_wcid(u8 wcid)
{
	return wcid >= 1 && wcid <= RUXC_MAX_CLIENTS;
}

static bool valid_addr(const u8 *a)
{
	return !(a[0] & 1) && memcmp(a, zero, RUXC_ADDR_LEN);
}

static enum ruxc_rx_kind wcid_event(struct ruxc_rx_event *ev,
				    enum ruxc_rx_kind kind, u8 wcid)
{
	if (!valid_wcid(wcid))
		return RUXC_RX_BAD;
	ev->wcid = wcid;
	return kind;
}

static enum ruxc_rx_kind addr_event(struct ruxc_rx_event *ev,
				    enum ruxc_rx_kind kind)
{
	return valid_addr(ev->addr) ? kind : RUXC_RX_BAD;
}

/*
 * A survey reply (@p after 70 08): the list form has nine bytes per network
 * and one trailing byte. The short form was also seen with a nonzero count
 * and no list: that says nothing, so it only counts without any network.
 */
static enum ruxc_rx_kind survey_reply(struct ruxc_rx_event *ev,
				      const u8 *p, size_t n, u8 wcid)
{
	if (n < 5 || p[0])
		return RUXC_RX_NONE;
	if (!(p[2] == 1 && n == 4 + 9 * (size_t)p[3] + 1) &&
	    !(p[2] == 3 && !p[3] && n == 5))
		return RUXC_RX_NONE;
	ev->channel = p[1];
	ev->networks = p[3];
	return wcid_event(ev, RUXC_RX_SURVEY, wcid);
}

static enum ruxc_rx_kind decode_wlan(const u8 *p, size_t n,
				     struct ruxc_rx_event *ev)
{
	size_t flen, pad, hlen, plen;
	bool no_slot;
	const u8 *frame, *body;
	u32 rxinfo, ctrl;
	u16 fc, kind;

	if (n < RXWI_LEN)
		return RUXC_RX_BAD;
	rxinfo = get_unaligned_le32(p);
	ctrl = get_unaligned_le32(p + 4);
	flen = (ctrl >> 16) & 0x3fff;
	pad = rxinfo & RXINFO_L2PAD ? 2 : 0;
	frame = p + RXWI_LEN;
	n -= RXWI_LEN;

	/*
	 * Control frames shorter than a header (seen while receiving
	 * promiscuously) and frames longer than the delivery (the receiver's
	 * own beacon) are dropped without complaint, as xone does.
	 */
	if (flen < HDR_LEN || n < flen + pad)
		return RUXC_RX_NONE;

	fc = get_unaligned_le16(frame);
	if ((fc & 0x0300) == 0x0300 || (fc & 0x8000))
		return RUXC_RX_BAD;
	kind = fc & 0x00fc;
	hlen = kind == 0x88 ? HDR_LEN + 2 : HDR_LEN;
	if (flen < hlen)
		return RUXC_RX_BAD;
	body = frame + hlen + pad;
	plen = flen - hlen;
	memcpy(ev->addr, frame + 10, RUXC_ADDR_LEN);
	memcpy(ev->ra, frame + 4, RUXC_ADDR_LEN);
	memcpy(ev->bssid, frame + 16, RUXC_ADDR_LEN);
	/* No client slot: another network's traffic (promiscuous). */
	no_slot = (ctrl & 0xff) == 0xff;

	switch (kind) {
	case 0x88:
		if (no_slot)
			return RUXC_RX_NONE;
		if (plen > RUXC_DATA_MAX)
			return RUXC_RX_BAD;
		/*
		 * Anybody can set the header's bit. Every protected frame in
		 * USB captures had the receiver's word that it was decrypted,
		 * and none an error (bits as in mt76).
		 */
		if ((fc & FC_PROTECTED) &&
		    (rxinfo & (RXINFO_ICVERR | RXINFO_MICERR)))
			return RUXC_RX_NONE;
		ev->protected = (fc & FC_PROTECTED) &&
				(rxinfo & RUXC_RXINFO_DECRYPT);
		ev->data_len = plen;
		ev->data = body;
		return wcid_event(ev, RUXC_RX_DATA, ctrl & 0xff);
	case 0x00:
		return addr_event(ev, RUXC_RX_ASSOC);
	case 0xa0:
		if (no_slot)
			return RUXC_RX_NONE;
		return wcid_event(ev, RUXC_RX_DISASSOC, ctrl & 0xff);
	case FC_RESERVED:
		if (plen < 2 || body[0] != MS_RESERVED)
			return RUXC_RX_BAD;
		if (body[1] == MS_PAIR_REQ)
			return addr_event(ev, RUXC_RX_PAIR);
		if (no_slot)
			return RUXC_RX_NONE;
		if (body[1] == MS_ENCRYPT)
			return wcid_event(ev, RUXC_RX_ENCRYPT, ctrl & 0xff);
		if (body[1] == MS_SURVEY)
			return survey_reply(ev, body + 2, plen - 2,
					    ctrl & 0xff);
		if (body[1] == MS_SWITCHED && plen == 12) {
			ev->status = body[2];
			ev->channel = body[3];
			ev->tsf_low = get_unaligned_le32(body + 4);
			return wcid_event(ev, RUXC_RX_SWITCHED, ctrl & 0xff);
		}
		return RUXC_RX_NONE;
	default:
		return RUXC_RX_NONE;
	}
}

/**
 * ruxc_rx_decode() - classify one message from a bulk IN endpoint
 * @msg: the transfer
 * @len: its length
 * @ev: filled for the returned kind
 *
 * Firmware events (port 1) and received 802.11 frames (port 0, or port 1
 * event PACKET_RX). As xone does, a message with command sequence 1 is not
 * an event; answers to numbered commands are matched before this.
 *
 * Return: the kind; RUXC_RX_BAD for a malformed message.
 */
enum ruxc_rx_kind ruxc_rx_decode(const u8 *msg, size_t len,
				 struct ruxc_rx_event *ev)
{
	u32 info;

	memset(ev, 0, sizeof(*ev));
	if (len > RX_MAX || len < 2 * FCE_LEN)
		return RUXC_RX_BAD;

	info = get_unaligned_le32(msg);
	if (((info >> 16) & 0x0f) == 1)
		return RUXC_RX_NONE;

	msg += FCE_LEN;
	len -= 2 * FCE_LEN;
	switch ((info >> 27) & 0x07) {
	case 0:
		return decode_wlan(msg, len, ev);
	case 1:
		switch ((info >> 20) & 0x0f) {
		case EVT_BUTTON:
			return RUXC_RX_BUTTON;
		case EVT_PACKET_RX:
			return decode_wlan(msg, len, ev);
		case EVT_CLIENT_LOST:
			if (!len)
				return RUXC_RX_BAD;
			return wcid_event(ev, RUXC_RX_LOST, msg[0]);
		default:
			return RUXC_RX_NONE;
		}
	default:
		return RUXC_RX_NONE;
	}
}
