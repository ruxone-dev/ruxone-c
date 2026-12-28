// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Radio set-up after the firmware start: register table, crystal and radio
 * calibration, receiver address, Windows-like template frames, channel
 * evaluation (with an optional load survey), beacon and pairing switch.
 *
 * The sequence, register table, MCU commands and payloads follow xone's
 * transport/mt76.c (xone_mt76_init_radio and helpers). The beacon slot
 * offsets and the three template writes follow Windows' driver as seen in
 * USB captures; without them a power-cold receiver does not beacon. The
 * read-back checks and the beacon counter are this project's. See
 * NOTICE.md.
 */
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/unaligned.h>

#include "ruxc.h"

#define CFG			BIT(30)

/* MCU commands (mainline enum mt76_mcu_cmd names). */
#define CMD_FUN_SET_OP		0x01
#define CMD_LOAD_CR		0x02
#define CMD_INIT_GAIN_OP	0x03
#define CMD_BURST_WRITE		0x08
#define CMD_LED_MODE_OP		0x10
#define CMD_POWER_SAVING_OP	0x14
#define CMD_WOW_FEATURE		0x18
#define CMD_SWITCH_CHANNEL_OP	0x1e
#define CMD_CALIBRATION_OP	0x1f

#define FUNC_Q_SELECT		0x01
#define RF_BBP_CR		0x02
#define RADIO_OFF		0x30
#define RADIO_ON		0x31
#define CAL_TEMP_SENSOR		0x02
#define CAL_RXDCOC		0x03
#define CAL_RC			0x04
#define WOW_ENABLE		0x01
#define WOW_TRAFFIC		0x03

/* Microsoft firmware commands, sent as CMD_INIT_GAIN_OP. */
#define MS_SET_MAC_ADDRESS	0x00
#define MS_SET_IDLE_TIME	0x05
#define MS_SET_CHAN_CANDIDATES	0x07

#define MCU_MEMMAP_WLAN		0x00410000

#define EFUSE_CTRL		0x0024
#define EFUSE_DATA		0x0028
#define EFUSE_AIN		GENMASK(25, 16)
#define EFUSE_MODE		GENMASK(7, 6)
#define EFUSE_KICK		BIT(30)
#define EE_CHIP_ID		0x0000
#define EE_MAC_ADDR		0x0004
#define EE_XTAL_TRIM_1		0x003a
#define EE_XTAL_TRIM_2		0x009e

#define CMB_CTRL		0x0020
#define XO_CTRL5		(CFG | 0x0114)
#define XO_CTRL6		(CFG | 0x0118)
#define XO_C2_VAL		GENMASK(14, 8)
#define BCN_OFFSET(n)		(0x041c + 4 * (n))
#define RF_BYPASS_0		0x0504
#define RF_SETTING_0		0x050c
#define MAC_SYS_CTRL		0x1004
#define MAC_ADDR_DW0		0x1008
#define MAC_BSSID_DW0		0x1010
#define CH_TIME_CFG		0x110c
#define BEACON_TIME_CFG		0x1114
#define TSF_LOW			0x111c
#define TSF_HIGH		0x1120
#define CH_IDLE			0x1130
#define CH_BUSY			0x1134
#define ED_CCA_TIMER		0x1140
#define RX_FILTR_CFG		0x1400
#define TX_STA_CNT0		0x170c	/* read clears: beacons 31:16, failed 15:0 */
#define BBP_AGC_8		0x2320
#define BBP_AGC_9		0x2324
#define BEACON_BASE		0xc000
#define TEMPLATE_PROBE		0xd000
#define TEMPLATE_PAIR		0xd200
#define TEMPLATE_ASSOC		0xd400

#define MAC_SYS_RX_TX		0x0c
#define CH_TIME_ON_CLEAR	0x015f
/* BEACON_TX | TBTT | AP sync | timer | 100 TU in 1/16 TU */
#define BEACON_TIME_ON		0x001f0640
#define RX_FILTER_PROMISC	0x00014f13
#define RX_FILTER_NORMAL	0x00017f17
#define BCN_OFFSET0_WINDOWS	0x0000c000

#define SURVEY_SETTLE_US	(5 * USEC_PER_MSEC)
#define SURVEY_DWELL_MS		50
#define RADIO_CYCLE_MS		50
#define CHANNEL_SETTLE_MS	1000	/* xone: mandatory after a switch */
#define BEACON_SAMPLE_MS	1024	/* ten beacon intervals */
/*
 * No association request is answered while the beacons are counted after a
 * start. That has to last a second: xone found that a controller answered right
 * after the first beacon stays silent and joins again only 7 to 8 s later.
 */
static_assert(BEACON_SAMPLE_MS >= 1000);
#define CHOOSE_TRIES	4	/* channel choices against other receivers */

#define TEMPLATE_CH1		153	/* Windows' first 0xd200 write */
#define TEMPLATE_CH2		44

/* xone_mt76_init_registers, in order. */
static const struct { u32 addr, val; } init_regs[] = {
	{ 0x1004, 0x00000003 }, { 0x0238, 0x00000000 },
	{ 0x1004, 0x00000000 }, { 0x1204, 0x00000000 },
	{ 0x0070, 0x6b006464 }, { 0x0208, 0x00000070 },
	{ 0x0214, 0x00002273 }, { 0x0218, 0x00002344 },
	{ 0x021c, 0x000034aa }, { 0x0230, 0x00041200 },
	{ 0x0250, 0x00000000 }, { 0x0400, 0x00080c00 },
	{ 0x0408, 0x1fbf1f1f }, { 0x0800, 0x00000001 },
	{ 0x1004, 0x0000000c }, { 0x1404, 0x00000013 },
	{ 0x1018, 0x003e3fff }, { 0x1030, 0xfffc9855 },
	{ 0x1034, 0x000000ff }, { 0x1104, 0x00000109 },
	{ 0x1204, 0x00000000 }, { 0x1300, 0x00064320 },
	{ 0x1304, 0x000a4700 }, { 0x1308, 0x00043238 },
	{ 0x130c, 0x0003212f }, { 0x1328, 0x00150f0f },
	{ 0x1330, 0x00101001 }, { 0x1334, 0x00010000 },
	{ 0x1340, 0x0010583f }, { 0x1348, 0x000a0f90 },
	{ 0x134c, 0x47d01f0f }, { 0x1364, 0x03f40003 },
	{ 0x1368, 0x03f40003 }, { 0x136c, 0x01742004 },
	{ 0x1374, 0x01742004 }, { 0x1378, 0x03f42084 },
	{ 0x1380, 0x002c00dc }, { 0x13a8, 0x22160a00 },
	{ 0x13ac, 0x22160a76 }, { 0x13b0, 0x3f3f1818 },
	{ 0x13c0, 0x00000606 }, { 0x13ec, 0x00060fff },
	{ 0x1400, 0x00017f17 }, { 0x1408, 0x0000017f },
	{ 0x140c, 0x00008003 }, { 0x150c, 0x00000002 },
	{ 0x1608, 0x00000002 }, { 0x13e0, 0xe3f42004 },
	{ 0x13e4, 0xe3f42084 }, { 0x13e8, 0xe3f42104 },
	{ 0x1264, 0x00000000 }, { 0x1228, 0xee000000 },
	{ 0x122c, 0xee000000 }, { 0x13a0, 0x0f3c3c3c },
	{ 0x13a4, 0x0f3c3c3c }, { 0x0404, 0x1efebcf5 },
	{ 0x0a38, 0x0000000a }, { 0x0504, 0x7f000000 },
	{ 0x050c, 0x1a800000 }, { 0x1100, 0x33a40e0a },
	{ 0x080c, 0x03ff0223 }, { 0x1344, 0x00000000 },
	{ 0x1114, 0x00000640 }, { 0x141c, 0x0000f0e4 },
	{ 0x110c, CH_TIME_ON_CLEAR },
};

/* Beacon slot offsets (64-byte units from 0xc000), as Windows writes them. */
static const u32 bcn_offsets[] = {
	0x18100800, 0x38302820, 0x58504840, 0x78706860,
};

#define BURST_MAX	RUXC_BEACON_LEN
#define MS_DATA_MAX	RUXC_CANDIDATES_LEN

/* Write @len bytes to WLAN memory or registers at @offset through the MCU. */
int ruxc_burst(struct ruxc_dev *xd, u32 offset, const void *data, size_t len)
{
	u8 buf[4 + BURST_MAX];

	if (WARN_ON(len > BURST_MAX))
		return -EINVAL;
	put_unaligned_le32(offset + MCU_MEMMAP_WLAN, buf);
	memcpy(buf + 4, data, len);
	return ruxc_mcu(xd, CMD_BURST_WRITE, buf, 4 + len);
}

/* As ruxc_burst() for key material: every copy is wiped afterwards. */
int ruxc_burst_secret(struct ruxc_dev *xd, u32 offset, const void *data,
		      size_t len)
{
	u8 buf[4 + BURST_MAX];
	int err;

	if (WARN_ON(len > BURST_MAX))
		return -EINVAL;
	put_unaligned_le32(offset + MCU_MEMMAP_WLAN, buf);
	memcpy(buf + 4, data, len);
	err = ruxc_mcu(xd, CMD_BURST_WRITE, buf, 4 + len);
	memzero_explicit(buf, sizeof(buf));
	ruxc_out_wipe(xd);
	return err;
}

/* A Microsoft firmware command: sub-id, then its data. */
int ruxc_ms_cmd(struct ruxc_dev *xd, u32 sub, const void *data, size_t len)
{
	u8 buf[4 + MS_DATA_MAX];

	if (WARN_ON(len > MS_DATA_MAX))
		return -EINVAL;
	put_unaligned_le32(sub, buf);
	memcpy(buf + 4, data, len);
	return ruxc_mcu(xd, CMD_INIT_GAIN_OP, buf, 4 + len);
}

static int ruxc_mcu_u32(struct ruxc_dev *xd, u8 cmd, u32 val)
{
	__le32 raw = cpu_to_le32(val);

	return ruxc_mcu(xd, cmd, &raw, sizeof(raw));
}

static int ruxc_mcu_2u32(struct ruxc_dev *xd, u8 cmd, u32 a, u32 b)
{
	__le32 raw[2] = { cpu_to_le32(a), cpu_to_le32(b) };

	return ruxc_mcu(xd, cmd, raw, sizeof(raw));
}

int ruxc_set_led(struct ruxc_dev *xd, u32 mode)
{
	return ruxc_mcu_u32(xd, CMD_LED_MODE_OP, mode);
}

/* Read @len bytes of EFUSE at @addr (xone's addressing: bits 3:2 only). */
static int ruxc_efuse(struct ruxc_dev *xd, u16 addr, u8 *out, size_t len)
{
	u32 ctrl, val;
	u8 word[4];
	size_t i;
	int n, err;

	err = ruxc_rr(xd, EFUSE_CTRL, &ctrl);
	if (err)
		return err;
	ctrl &= ~(EFUSE_AIN | EFUSE_MODE);
	ctrl |= EFUSE_KICK | (((u32)addr & ~0x0f) << 16 & EFUSE_AIN);
	err = ruxc_wr(xd, EFUSE_CTRL, ctrl);
	if (err)
		return err;

	for (n = 0; n < 50; n++) {
		err = ruxc_rr(xd, EFUSE_CTRL, &val);
		if (err)
			return err;
		if (!(val & EFUSE_KICK))
			break;
		fsleep(10 * USEC_PER_MSEC);
	}
	if (val & EFUSE_KICK) {
		dev_err(&xd->intf->dev, "EFUSE %#x: read timed out\n", addr);
		return -ETIMEDOUT;
	}

	for (i = 0; i < len; i += 4) {
		err = ruxc_rr(xd, EFUSE_DATA + (addr & 0x0c) + i, &val);
		if (err)
			return err;
		put_unaligned_le32(val, word);
		memcpy(out + i, word, min_t(size_t, 4, len - i));
	}
	return 0;
}

/*
 * Clear the receiver's key tables. The firmware never does: after power-on
 * they hold random values, and without a power cycle what the last start
 * left. In a slot that looks encrypted the receiver drops a new controller's
 * first message, so it connects and then nothing happens. Written only:
 * reading the attributes right after a cold firmware start made a receiver
 * leave the bus.
 */
static int ruxc_clear_keys(struct ruxc_dev *xd)
{
	static const u8 zero[RUXC_KEY_BURST];
	unsigned int i;
	size_t len;
	u32 offset;
	int err;

	for (i = 0; (len = ruxc_key_table_part(i, &offset)); i++) {
		err = ruxc_burst(xd, offset, zero, len);
		if (err)
			return err;
	}
	return 0;
}

static int ruxc_calibrate_crystal(struct ruxc_dev *xd)
{
	u8 trim1[4], trim2[4];
	bool need1;
	u16 trim;
	int err;

	err = ruxc_efuse(xd, EE_XTAL_TRIM_2, trim2, sizeof(trim2));
	if (err)
		return err;
	need1 = ruxc_crystal_needs_trim1(trim2);
	if (need1) {
		err = ruxc_efuse(xd, EE_XTAL_TRIM_1, trim1, sizeof(trim1));
		if (err)
			return err;
	}
	trim = ruxc_crystal_trim(trim2, need1 ? trim1 : NULL);

	err = ruxc_rmw(xd, XO_CTRL5, XO_C2_VAL, (u32)trim << 8 & XO_C2_VAL);
	if (!err)
		err = ruxc_wr(xd, XO_CTRL6, XO_C2_VAL);
	if (!err)
		err = ruxc_wr(xd, CMB_CTRL, 0x0091a7ff);
	return err;
}

static int ruxc_calibrate_radio(struct ruxc_dev *xd)
{
	int err;

	err = ruxc_wr(xd, BBP_AGC_8, 0x18365efa);
	if (!err)
		err = ruxc_wr(xd, BBP_AGC_9, 0x18365efa);
	if (!err)
		err = ruxc_wr(xd, MAC_SYS_CTRL, 0);
	if (!err)
		err = ruxc_wr(xd, RF_BYPASS_0, 0);
	if (!err)
		err = ruxc_wr(xd, RF_SETTING_0, 0);
	if (!err)
		err = ruxc_mcu_2u32(xd, CMD_CALIBRATION_OP, CAL_TEMP_SENSOR, 0);
	if (!err)
		err = ruxc_mcu_2u32(xd, CMD_CALIBRATION_OP, CAL_RXDCOC, 1);
	if (!err)
		err = ruxc_mcu_2u32(xd, CMD_CALIBRATION_OP, CAL_RC, 0);
	if (!err)
		err = ruxc_wr(xd, MAC_SYS_CTRL, MAC_SYS_RX_TX);
	return err;
}

/* Windows' template writes in its order, all through the MCU. */
static int ruxc_write_templates(struct ruxc_dev *xd)
{
	const u8 *addr = xd->radio.addr;
	__le32 off2 = cpu_to_le32(bcn_offsets[2]);
	__le32 off0 = cpu_to_le32(BCN_OFFSET0_WINDOWS);
	u8 t[RUXC_TEMPLATE_LEN];
	int err;

	err = ruxc_burst(xd, BCN_OFFSET(2), &off2, sizeof(off2));
	if (err)
		return err;
	ruxc_template_assoc(addr, t);
	err = ruxc_burst(xd, TEMPLATE_ASSOC, t, sizeof(t));
	if (!err)
		err = ruxc_burst(xd, BCN_OFFSET(0), &off0, sizeof(off0));
	if (!err)
		err = ruxc_burst(xd, BCN_OFFSET(2), &off2, sizeof(off2));
	if (err)
		return err;
	ruxc_template_pair(addr, TEMPLATE_CH1, TEMPLATE_CH2, t);
	err = ruxc_burst(xd, TEMPLATE_PAIR, t, sizeof(t));
	if (!err)
		err = ruxc_burst(xd, BCN_OFFSET(2), &off2, sizeof(off2));
	if (err)
		return err;
	ruxc_template_probe(addr, t);
	return ruxc_burst(xd, TEMPLATE_PROBE, t, sizeof(t));
}

static int ruxc_switch(struct ruxc_dev *xd, const struct ruxc_channel *ch)
{
	u8 msg[RUXC_SWITCH_LEN];

	ruxc_switch_payload(ch, msg);
	return ruxc_mcu(xd, CMD_SWITCH_CHANNEL_OP, msg, sizeof(msg));
}

/* Read and clear the channel counters (microseconds). */
int ruxc_read_load(struct ruxc_dev *xd, u32 *idle, u32 *busy, u32 *cca)
{
	int err;

	err = ruxc_rr(xd, CH_IDLE, idle);
	if (!err)
		err = ruxc_rr(xd, CH_BUSY, busy);
	if (!err)
		err = ruxc_rr(xd, ED_CCA_TIMER, cca);
	return err;
}

/*
 * Operating channel and alternates from the survey. Another receiver may
 * take the same channel at this moment: then choose again, the last time
 * whatever the others do.
 */
static void ruxc_choose_channel(struct ruxc_dev *xd, int pref)
{
	struct ruxc_radio *r = &xd->radio;
	u8 networks[RUXC_CHANNELS];
	u32 loads[RUXC_CHANNELS];
	u16 elsewhere;
	int try;

	memset(networks, RUXC_NETWORKS_UNKNOWN, sizeof(networks));
	for (try = 0; try < CHOOSE_TRIES; try++) {
		elsewhere = ruxc_channels_elsewhere(xd);
		ruxc_count_elsewhere(r->loads, elsewhere, loads);
		r->cur = ruxc_pick_by_load(loads, pref);
		ruxc_alternates(loads, networks, elsewhere, r->cur, r->alt);
		if (ruxc_take_channels(xd, BIT(r->cur),
				       try == CHOOSE_TRIES - 1 ? U16_MAX :
				       elsewhere))
			break;
	}
}

/*
 * xone_mt76_evaluate_channels with an optional load survey: read each
 * channel's TX power from the EFUSE and switch to it; with @survey, sample
 * the read-and-clear idle/busy counters for SURVEY_DWELL_MS (the first read
 * after a switch belongs to the previous channel and is dropped).
 */
static int ruxc_eval_channels(struct ruxc_dev *xd, bool survey, int pref)
{
	struct ruxc_radio *r = &xd->radio;
	struct device *dev = &xd->intf->dev;
	u32 idle, busy, cca;
	u8 entry[8];
	int i, err;

	err = ruxc_wr(xd, RX_FILTR_CFG, RX_FILTER_PROMISC);
	if (!err && survey)
		err = ruxc_wr(xd, CH_TIME_CFG, CH_TIME_ON_CLEAR);
	if (err)
		return err;

	for (i = 0; i < RUXC_CHANNELS; i++) {
		struct ruxc_channel *ch = &r->ch[i];

		err = ruxc_efuse(xd, ruxc_power_entry_addr(ch), entry,
				 sizeof(entry));
		if (err)
			return err;
		ch->power = ruxc_channel_power(ch, entry);
		err = ruxc_switch(xd, ch);
		if (err)
			return err;
		if (!survey)
			continue;

		fsleep(SURVEY_SETTLE_US);
		err = ruxc_read_load(xd, &idle, &busy, &cca);
		if (err)
			return err;
		msleep(SURVEY_DWELL_MS);
		err = ruxc_read_load(xd, &idle, &busy, &cca);
		if (err)
			return err;
		if (ruxc_busy_load(idle, busy, &r->loads[i])) {
			dev_err(dev, "survey channel %u: empty sample\n",
				ch->index);
			return -EIO;
		}
		dev_info(dev, "survey channel %3u: %3u.%03u %% busy (idle %u us, busy %u us, ED-CCA %u us), power %#x\n",
			 ch->index, r->loads[i] / 1000, r->loads[i] % 1000,
			 idle, busy, cca, ch->power);
	}

	if (survey) {
		ruxc_choose_channel(xd, pref);
		r->surveyed = true;
	} else {
		/* Fixed channel; the beacon lists xone's alternatives. */
		r->cur = pref;
		ruxc_take_channels(xd, BIT(pref), U16_MAX);
		r->alt[0] = 165;
		r->alt[1] = 48;
		r->alt[2] = 153;
	}
	return 0;
}

/* Settle on the chosen channel: switch with scan, power cycle, switch. */
static int ruxc_settle_channel(struct ruxc_dev *xd)
{
	struct ruxc_radio *r = &xd->radio;
	struct ruxc_channel *ch = &r->ch[r->cur];
	u8 cand[RUXC_CANDIDATES_LEN], t[RUXC_TEMPLATE_LEN];
	int err;

	err = ruxc_wr(xd, RX_FILTR_CFG, RX_FILTER_NORMAL);
	if (err)
		return err;
	ch->scan = true;
	err = ruxc_switch(xd, ch);
	if (!err)
		err = ruxc_mcu_u32(xd, CMD_POWER_SAVING_OP, RADIO_OFF);
	if (err)
		return err;
	msleep(RADIO_CYCLE_MS);
	err = ruxc_mcu_u32(xd, CMD_POWER_SAVING_OP, RADIO_ON);
	ch->scan = false;
	if (!err)
		err = ruxc_switch(xd, ch);
	if (err)
		return err;

	if (r->surveyed) {
		ruxc_template_pair(r->addr, r->alt[0], r->alt[1], t);
		err = ruxc_burst(xd, TEMPLATE_PAIR, t, sizeof(t));
		if (err)
			return err;
	}
	ruxc_candidates_payload(r->ch, r->cur, r->surveyed ? 0 : 1, cand);
	return ruxc_ms_cmd(xd, MS_SET_CHAN_CANDIDATES, cand, sizeof(cand));
}

/* Where received traffic goes: to the host or (normally) to the firmware. */
static int ruxc_wake_route(struct ruxc_dev *xd, bool to_host)
{
	u8 route[5] = { WOW_TRAFFIC, 0, 0, 0, to_host };

	return ruxc_mcu(xd, CMD_WOW_FEATURE, route, sizeof(route));
}

/* Whether a controller that calls on the current channel wakes the host. */
static int ruxc_wake_enable(struct ruxc_dev *xd, bool on)
{
	u8 wake[6] = { WOW_ENABLE, 0, 0, 0, on, xd->radio.ch[xd->radio.cur].index };

	return ruxc_mcu(xd, CMD_WOW_FEATURE, wake, sizeof(wake));
}

/* Disable controller wake (xone). */
static int ruxc_wake_off(struct ruxc_dev *xd)
{
	int err = ruxc_wake_route(xd, false);

	return err ?: ruxc_wake_enable(xd, false);
}

/**
 * ruxc_arm_wake() - have the firmware wake the host when a controller calls
 * @xd: device with every controller off and no pairing window
 *
 * Order and commands as ruxone-us, where they woke a PC. The receiver sends
 * no beacon afterwards, not even when they are undone: it has to start again.
 * If one fails, waking is turned off again as far as the firmware answers.
 *
 * Return: 0 or a negative errno.
 */
int ruxc_arm_wake(struct ruxc_dev *xd)
{
	int err;

	err = ruxc_wr(xd, MAC_SYS_CTRL, 0);
	if (err)
		return err;
	err = ruxc_wake_enable(xd, true);
	if (!err)
		err = ruxc_wake_route(xd, true);
	if (err) {
		ruxc_wake_route(xd, false);
		ruxc_wake_enable(xd, false);
	}
	return err;
}

/**
 * ruxc_set_pairing() - beacon pair flag and receive filter
 * @xd: device
 * @on: pairing window open
 *
 * Promiscuous receive while pairing, the beacon rewritten with the pair
 * flag, and the beacon timer (re)started.
 *
 * Return: 0 or a negative errno.
 */
int ruxc_set_pairing(struct ruxc_dev *xd, bool on)
{
	struct ruxc_radio *r = &xd->radio;
	u8 beacon[RUXC_BEACON_LEN];
	int err;

	err = ruxc_wr(xd, RX_FILTR_CFG, on ? RX_FILTER_PROMISC : RX_FILTER_NORMAL);
	if (err)
		return err;
	ruxc_beacon(r->addr, r->ch[r->cur].index, on, r->alt, beacon);
	err = ruxc_burst(xd, BEACON_BASE, beacon, sizeof(beacon));
	if (!err)
		err = ruxc_wr(xd, BEACON_TIME_CFG, BEACON_TIME_ON);
	return err;
}

/*
 * Rewrite the beacon's elements while the radio runs, leaving its header
 * and timer alone; @switching: a channel switch was announced.
 */
int ruxc_update_beacon(struct ruxc_dev *xd, bool pair, bool switching,
		       const u8 *alt)
{
	struct ruxc_radio *r = &xd->radio;
	u8 beacon[RUXC_BEACON_LEN];

	ruxc_beacon(r->addr, r->ch[r->cur].index, pair, alt, beacon);
	if (switching)
		ruxc_beacon_switching(beacon);
	return ruxc_burst(xd, BEACON_BASE + RUXC_BEACON_IES,
			  beacon + RUXC_BEACON_IES,
			  sizeof(beacon) - RUXC_BEACON_IES);
}

/* Tune to channel @index now, without the firmware's scan. */
int ruxc_tune(struct ruxc_dev *xd, int index)
{
	struct ruxc_channel ch = xd->radio.ch[index];

	ch.scan = false;
	return ruxc_switch(xd, &ch);
}

/*
 * Have the firmware switch @delay_us after the receiver time @tsf_low; sent
 * once. The answer confirms only that it is scheduled.
 */
int ruxc_schedule_switch(struct ruxc_dev *xd, int index, u32 tsf_low,
			 u32 delay_us)
{
	u8 msg[RUXC_SWITCH_LEN];

	ruxc_timed_switch_payload(&xd->radio.ch[index], tsf_low, delay_us, msg);
	return ruxc_mcu_once(xd, CMD_SWITCH_CHANNEL_OP, msg, sizeof(msg));
}

/* Stop RX/TX and the beacon timer, normal receive filter (not in xone). */
int ruxc_radio_quiesce(struct ruxc_dev *xd)
{
	int err;

	xd->radio.on = false;
	err = ruxc_wr(xd, MAC_SYS_CTRL, 0);
	if (!err)
		err = ruxc_wr(xd, RX_FILTR_CFG, RX_FILTER_NORMAL);
	if (!err)
		err = ruxc_wr(xd, BEACON_TIME_CFG, 0);
	return err;
}

static int ruxc_radio_setup(struct ruxc_dev *xd, int channel,
			    const u8 *address)
{
	struct ruxc_radio *r = &xd->radio;
	struct device *dev = &xd->intf->dev;
	__le32 idle = cpu_to_le32(64);
	u8 id[4], fuse[8];
	int i, pref, err;

	memcpy(r->ch, ruxc_channels, sizeof(r->ch));
	pref = ruxc_channel_find(channel ? channel : 165);
	if (pref < 0)
		return -EINVAL;

	err = ruxc_efuse(xd, EE_CHIP_ID, id, sizeof(id));
	if (err)
		return err;
	r->chip_id = id[1] << 8 | id[2];

	err = ruxc_mcu_2u32(xd, CMD_FUN_SET_OP, FUNC_Q_SELECT, 1);
	if (!err)
		err = ruxc_mcu_u32(xd, CMD_POWER_SAVING_OP, RADIO_ON);
	if (!err)
		err = ruxc_mcu_u32(xd, CMD_LOAD_CR, RF_BBP_CR);
	if (err)
		return err;

	/* The table enables RX/TX: from here on, quiesce on failure. */
	r->on = true;
	for (i = 0; i < ARRAY_SIZE(init_regs); i++) {
		err = ruxc_wr(xd, init_regs[i].addr, init_regs[i].val);
		if (err)
			return err;
	}
	for (i = 0; i < ARRAY_SIZE(bcn_offsets); i++) {
		err = ruxc_wr(xd, BCN_OFFSET(i), bcn_offsets[i]);
		if (err)
			return err;
	}

	err = ruxc_clear_keys(xd);
	if (!err)
		err = ruxc_calibrate_crystal(xd);
	if (!err)
		err = ruxc_efuse(xd, EE_MAC_ADDR, fuse, RUXC_ADDR_LEN);
	if (err)
		return err;
	if (address) {
		memcpy(r->addr, address, RUXC_ADDR_LEN);
		r->addr_from = "set by radio_address";
	} else {
		ruxc_radio_address(fuse, r->addr);
		r->addr_from = memcmp(fuse, r->addr, RUXC_ADDR_LEN) ?
			"62:45:bd prefix set" : "from EFUSE";
	}

	err = ruxc_burst(xd, MAC_ADDR_DW0, r->addr, RUXC_ADDR_LEN);
	if (!err)
		err = ruxc_burst(xd, MAC_BSSID_DW0, r->addr, RUXC_ADDR_LEN);
	if (!err)
		err = ruxc_ms_cmd(xd, MS_SET_MAC_ADDRESS, r->addr,
				  RUXC_ADDR_LEN);
	if (!err)
		err = ruxc_ms_cmd(xd, MS_SET_IDLE_TIME, &idle, sizeof(idle));
	if (!err)
		err = ruxc_write_templates(xd);
	if (!err)
		err = ruxc_calibrate_radio(xd);
	if (!err)
		err = ruxc_eval_channels(xd, !channel, pref);
	if (!err)
		err = ruxc_settle_channel(xd);
	if (err)
		return err;

	msleep(CHANNEL_SETTLE_MS);

	err = ruxc_wake_off(xd);
	if (!err)
		err = ruxc_set_pairing(xd, false);
	if (err)
		return err;

	dev_dbg(dev, "radio set up\n");
	return 0;
}

/**
 * ruxc_radio_init() - set up the radio and start the beacon
 * @xd: device with running firmware
 * @channel: 0 to survey (preferring 165), else a fixed channel number
 * @address: radio address to use, or NULL for the receiver's own
 *
 * Ends with the beacon running and pairing off. On failure the caller stops
 * the beacon timer and RX/TX again if @xd->radio.on is set.
 *
 * Return: 0 or a negative errno.
 */
int ruxc_radio_init(struct ruxc_dev *xd, int channel, const u8 *address)
{
	struct ruxc_radio *r = &xd->radio;
	struct device *dev = &xd->intf->dev;
	unsigned int cmds0, retries0;
	unsigned long t0 = jiffies;
	int err;

	mutex_lock(&xd->mcu_lock);
	cmds0 = xd->mcu_cmds;
	retries0 = xd->mcu_retries;
	xd->mcu_slowest_ms = 0;
	mutex_unlock(&xd->mcu_lock);

	err = ruxc_radio_setup(xd, channel, address);
	if (err) {
		dev_err(dev, "radio init failed: %d\n", err);
		return err;
	}

	mutex_lock(&xd->mcu_lock);
	dev_info(dev, "radio on: chip %#06x, channel %u (%s), alternatives %u %u %u, address %s, %u MCU commands all done, %u retries, slowest %u ms, %u ms in all\n",
		 r->chip_id, r->ch[r->cur].index,
		 r->surveyed ? "survey" : "fixed",
		 r->alt[0], r->alt[1], r->alt[2],
		 r->addr_from,
		 xd->mcu_cmds - cmds0, xd->mcu_retries - retries0,
		 xd->mcu_slowest_ms, jiffies_to_msecs(jiffies - t0));
	mutex_unlock(&xd->mcu_lock);
	return 0;
}

/* The receiver's clock in microseconds. */
int ruxc_read_tsf(struct ruxc_dev *xd, u64 *tsf)
{
	u32 hi, lo, hi2;
	int err;

	err = ruxc_rr(xd, TSF_HIGH, &hi);
	if (!err)
		err = ruxc_rr(xd, TSF_LOW, &lo);
	if (!err)
		err = ruxc_rr(xd, TSF_HIGH, &hi2);
	if (!err && hi != hi2)
		err = ruxc_rr(xd, TSF_LOW, &lo);
	if (!err)
		*tsf = (u64)hi2 << 32 | lo;
	return err;
}

/**
 * ruxc_beacon_count() - log the MAC's beacon counter over 1024 ms
 * @xd: device
 * @when: label for the log line
 * @beacons: set to the count unless an error is returned; may be NULL
 *
 * TX_STA_CNT0 clears on read; its upper half is read as the number of
 * beacons queued for transmission (rt2800 layout; on this chip assumed).
 * This shows the MAC sends beacons, not that they reach the air.
 *
 * Return: 0, or a negative errno on a read error.
 */
int ruxc_beacon_count(struct ruxc_dev *xd, const char *when, u32 *beacons)
{
	u64 tsf0, tsf1;
	u32 cnt;
	int err;

	err = ruxc_rr(xd, TX_STA_CNT0, &cnt);
	if (!err)
		err = ruxc_read_tsf(xd, &tsf0);
	if (err)
		return err;
	msleep(BEACON_SAMPLE_MS);
	err = ruxc_rr(xd, TX_STA_CNT0, &cnt);
	if (!err)
		err = ruxc_read_tsf(xd, &tsf1);
	if (err)
		return err;
	dev_info(&xd->intf->dev, "%s: beacon counter %u, failed TX %u in %u ms (TSF +%llu us)\n",
		 when, cnt >> 16, cnt & 0xffff, BEACON_SAMPLE_MS,
		 (unsigned long long)(tsf1 - tsf0));
	if (beacons)
		*beacons = cnt >> 16;
	return 0;
}

static int ruxc_check_addr(struct ruxc_dev *xd, u32 reg, const char *what)
{
	u32 lo, hi;
	u8 got[8];
	int err;

	err = ruxc_rr(xd, reg, &lo);
	if (!err)
		err = ruxc_rr(xd, reg + 4, &hi);
	if (err)
		return err;
	put_unaligned_le32(lo, got);
	put_unaligned_le32(hi, got + 4);
	if (memcmp(got, xd->radio.addr, RUXC_ADDR_LEN)) {
		dev_err(&xd->intf->dev, "radio check: %s registers do not match\n",
			what);
		return -EIO;
	}
	return 0;
}

/**
 * ruxc_radio_check() - read back the radio state after init
 * @xd: device
 *
 * Address and BSSID registers must match; beacon timer, MAC control,
 * receive filter and slot offsets are logged. Then the beacons are counted:
 * seen once, a receiver answered everything and sent none, so that no
 * controller could find it. What the counter says is known for 045e:02fe only;
 * without beacons that gets one port reset and is used all the same after it,
 * because a counter that never moves does not prove a silent radio.
 *
 * Return: 0, -ENOLINK without beacons before the port reset, or another
 * negative errno on a read error or address mismatch.
 */
int ruxc_radio_check(struct ruxc_dev *xd)
{
	u32 btc, sys, rx, off[4], beacons;
	u64 tsf;
	int i, err;

	err = ruxc_check_addr(xd, MAC_ADDR_DW0, "MAC address");
	if (!err)
		err = ruxc_check_addr(xd, MAC_BSSID_DW0, "BSSID");
	if (!err)
		err = ruxc_rr(xd, BEACON_TIME_CFG, &btc);
	if (!err)
		err = ruxc_rr(xd, MAC_SYS_CTRL, &sys);
	if (!err)
		err = ruxc_rr(xd, RX_FILTR_CFG, &rx);
	for (i = 0; !err && i < 4; i++)
		err = ruxc_rr(xd, BCN_OFFSET(i), &off[i]);
	if (!err)
		err = ruxc_read_tsf(xd, &tsf);
	if (err)
		return err;

	dev_info(&xd->intf->dev, "radio check: MAC address and BSSID registers match, BEACON_TIME_CFG %#010x%s, MAC_SYS_CTRL %#x, RX_FILTR_CFG %#x, BCN_OFFSET %#010x %#010x %#010x %#010x, TSF %llu\n",
		 btc, btc == BEACON_TIME_ON ? "" : " (unexpected)", sys, rx,
		 off[0], off[1], off[2], off[3], (unsigned long long)tsf);
	/* An error fails the start: without the wait, see BEACON_SAMPLE_MS. */
	err = ruxc_beacon_count(xd, "radio check", &beacons);
	if (!err && !beacons && xd->beacons_known)
		err = ruxc_beacon_count(xd, "radio check again", &beacons);
	xd->silent = !err && !beacons && xd->beacons_known;
	if (err || beacons)
		return err;
	if (xd->silent && !xd->reset_done)
		return -ENOLINK;
	dev_warn(&xd->intf->dev, "no beacons counted; if no controller connects, unplug the receiver and plug it in again\n");
	return 0;
}
