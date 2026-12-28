/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Radio and client helpers without USB access: channel table, MCU payloads,
 * template and beacon frames, frames sent to controllers, the channel load
 * policy and the receive message decoder. Covered by ruxc_kunit.c.
 */
#ifndef RUXC_WLAN_H
#define RUXC_WLAN_H

#include <linux/types.h>

#define RUXC_ADDR_LEN		6
#define RUXC_CHANNELS		12
#define RUXC_MAX_CLIENTS		16
#define RUXC_DATA_MAX		2304	/* 802.11 frame body */

/* Bandwidth codes of the SWITCH_CHANNEL payload. */
#define RUXC_BW_20		0
#define RUXC_BW_40		1
#define RUXC_BW_80		2

/* Channel load: thousandths of a percent busy (100000 = 100 %). */
#define RUXC_LOAD_FULL		100000
#define RUXC_LOAD_PREFER_MAX	10000	/* 10 %: keep the preferred channel */

#define RUXC_TEMPLATE_LEN	56
#define RUXC_BEACON_LEN		76
#define RUXC_SWITCH_LEN		20
/* The beacon's elements: after TXWI, header, timestamp and interval. */
#define RUXC_BEACON_IES		56
#define RUXC_CANDIDATES_LEN	(4 * (3 + RUXC_CHANNELS - 1))

/* Raw bulk OUT message for the WLAN queue (header and trailer included). */
#define RUXC_WLAN_PACKET_MAX	128

struct ruxc_channel {
	u8 index;	/* 802.11 channel number */
	u8 band;
	u8 bw;
	u8 group;	/* 5 GHz power group; 0 for 2.4 GHz */
	bool scan;
	u8 power;
};

extern const struct ruxc_channel ruxc_channels[RUXC_CHANNELS];

#define RUXC_FIRST_5GHZ		3	/* index of the first 5 GHz channel */

int ruxc_channel_find(u8 number);

void ruxc_switch_payload(const struct ruxc_channel *ch, u8 *out);
void ruxc_timed_switch_payload(const struct ruxc_channel *ch, u32 tsf_low,
			       u32 delay_us, u8 *out);
u16 ruxc_power_entry_addr(const struct ruxc_channel *ch);
u8 ruxc_channel_power(const struct ruxc_channel *ch, const u8 *entry);
u16 ruxc_crystal_trim(const u8 *trim2, const u8 *trim1);
bool ruxc_crystal_needs_trim1(const u8 *trim2);
void ruxc_radio_address(const u8 *fuse, u8 *addr);
void ruxc_candidates_payload(const struct ruxc_channel *chs, int chosen,
			     u32 flag, u8 *out);

/* Load policy over the RUXC_CHANNELS candidates, loads as above. */
int ruxc_busy_load(u32 idle_us, u32 busy_us, u32 *load);
int ruxc_pick_by_load(const u32 *loads, int preferred);
void ruxc_count_elsewhere(const u32 *loads, u16 elsewhere, u32 *out);
void ruxc_alternates(const u32 *loads, const u8 *networks, u16 elsewhere,
		     int chosen, u8 *alt);

/* @networks of a channel no controller looked at lately. */
#define RUXC_NETWORKS_UNKNOWN	1

void ruxc_template_probe(const u8 *addr, u8 *out);
void ruxc_template_pair(const u8 *addr, u8 c1, u8 c2, u8 *out);
void ruxc_template_assoc(const u8 *addr, u8 *out);
void ruxc_beacon(const u8 *addr, u8 channel, bool pair, const u8 *alt,
		 u8 *out);
void ruxc_beacon_switching(u8 *beacon);

int ruxc_pair_response(const u8 *rx, const u8 *client, u8 *out, size_t len);
int ruxc_assoc_response(const u8 *rx, const u8 *client, u8 *out, size_t len);

/* MCU command 0 payloads for one client (slot wcid - 1). */
#define RUXC_GIP_FRAME_HDR	56	/* info, TXWI, QoS header, pad */
#define RUXC_CLIENT_SWITCH	0x03	/* client command: switch channel */
#define RUXC_CLIENT_SWITCH_LEN	18
#define RUXC_CLIENT_SURVEY	0x07	/* client command: survey a channel */
#define RUXC_CLIENT_SURVEY_LEN	2
#define RUXC_CLIENT_ENCRYPT	0x10	/* enable-encryption client command */
#define RUXC_WCID_ATTR_AES	9	/* WCID attribute: AES pairwise key */

extern const u8 ruxc_wcid_iv[8];

/* The receiver's key tables, cleared in parts of at most this many bytes. */
#define RUXC_KEY_BURST		32
size_t ruxc_key_table_part(unsigned int i, u32 *offset);

/* RX information word: the receiver decrypted the frame. */
#define RUXC_RXINFO_DECRYPT	BIT(16)

int ruxc_gip_frame(const u8 *rx, u8 wcid, const u8 *client, bool protected,
		   const u8 *gip, size_t gip_len, u8 *out, size_t len);
int ruxc_audio_frame(const u8 *rx, u8 wcid, const u8 *client, bool protected,
		     const u8 *gip, size_t gip_len, u8 *out, size_t len);
int ruxc_client_command(const u8 *rx, u8 wcid, const u8 *client, u8 cmd,
			const u8 *data, size_t data_len, u8 *out, size_t len);
void ruxc_switch_notice(u8 channel, u64 now, u64 target, u8 *out);

enum ruxc_rx_kind {
	RUXC_RX_NONE,		/* nothing for the client layer */
	RUXC_RX_BUTTON,	/* receiver pair button */
	RUXC_RX_LOST,		/* firmware lost a client (wcid) */
	RUXC_RX_ASSOC,		/* association request (addr) */
	RUXC_RX_DISASSOC,	/* disassociation (wcid) */
	RUXC_RX_PAIR,		/* pair request (addr) */
	RUXC_RX_ENCRYPT,	/* encryption request (wcid) */
	RUXC_RX_SWITCHED,	/* answer to a switch notice (wcid, channel) */
	RUXC_RX_SURVEY,	/* survey reply (wcid, channel, networks) */
	RUXC_RX_DATA,		/* data frame (wcid) */
	RUXC_RX_BAD,		/* malformed for its kind */
};

struct ruxc_rx_event {
	enum ruxc_rx_kind kind;
	u8 wcid;
	u8 addr[RUXC_ADDR_LEN];	/* transmitter */
	u8 ra[RUXC_ADDR_LEN];		/* receiver (address 1) */
	u8 bssid[RUXC_ADDR_LEN];	/* address 3 */
	bool protected;
	u8 epoch;			/* channel moves before it arrived */
	u8 channel;
	u8 status;
	u8 networks;
	u32 tsf_low;
	u16 data_len;
	const u8 *data;			/* frame body; only while decoding */
};

enum ruxc_rx_kind ruxc_rx_decode(const u8 *msg, size_t len,
				 struct ruxc_rx_event *ev);

#endif /* RUXC_WLAN_H */
