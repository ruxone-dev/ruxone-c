// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * KUnit tests for ruxc_proto.c, ruxc_wlan.c, ruxc_gip.c, ruxc_auth.c,
 * ruxc_gamepad.c, ruxc_address.c, ruxc_status.c, ruxc_idle.c, ruxc_slot.c and, in
 * ruxc_channel_kunit.c, ruxc_channel.c, with the simulated controller of ruxc_gip_sim.c
 * and the shared protocol fixtures (fixtures/ruxc_fixtures.h). Built
 * only with `make RUXC_KUNIT=1`, as the separate module ruxc_kunit.ko; needs
 * CONFIG_KUNIT. The vectors follow the ruxone-us unit tests of the same
 * functions, including two channel surveys recorded from Windows' driver.
 */
#include <kunit/resource.h>
#include <kunit/test.h>
#include <linux/unaligned.h>

#include "ruxc_address.c"
#include "ruxc_auth.c"
#include "ruxc_driver.c"
#include "ruxc_gamepad.c"
#include "ruxc_gip.c"
#include "ruxc_gip_sim.c"
#include "ruxc_headset.c"
#include "ruxc_idle.c"
#include "ruxc_proto.c"
#include "ruxc_slot.c"
#include "ruxc_status.c"
#include "ruxc_wlan.c"
#include "ruxc_channel_kunit.c"
#include "ruxc_controls_kunit.c"
#include "ruxc_headset_kunit.c"
#include "fixtures/ruxc_fixtures.h"

/* No controller was asked which networks it sees. */
static const u8 no_networks[RUXC_CHANNELS] = {
	[0 ... RUXC_CHANNELS - 1] = RUXC_NETWORKS_UNKNOWN,
};

static u8 *fw_image(struct kunit *test, u32 ilm, u32 dlm, size_t *size)
{
	u8 *buf;

	*size = RUXC_FW_HEADER_SIZE + ilm + dlm;
	buf = kunit_kzalloc(test, *size, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, buf);
	put_unaligned_le32(ilm, buf);
	put_unaligned_le32(dlm, buf + 4);
	put_unaligned_le16(0x1234, buf + 8);
	put_unaligned_le16(0x0102, buf + 10);
	memset(buf + RUXC_FW_HEADER_SIZE, 0x7f, ilm + dlm);
	return buf;
}

static void ruxc_fw_parse_valid(struct kunit *test)
{
	struct ruxc_fw_image img;
	size_t size;
	u8 *buf = fw_image(test, 8, 4, &size);

	KUNIT_ASSERT_EQ(test, ruxc_fw_parse(buf, size, &img), 0);
	KUNIT_EXPECT_PTR_EQ(test, img.ilm, (const u8 *)buf + 32);
	KUNIT_EXPECT_EQ(test, img.ilm_len, 8);
	KUNIT_EXPECT_PTR_EQ(test, img.dlm, (const u8 *)buf + 40);
	KUNIT_EXPECT_EQ(test, img.dlm_len, 4);
	KUNIT_EXPECT_EQ(test, img.build_version, 0x1234);
	KUNIT_EXPECT_EQ(test, img.fw_version, 0x0102);
}

static void ruxc_fw_parse_rejects(struct kunit *test)
{
	struct ruxc_fw_image img;
	size_t size;
	u8 *buf = fw_image(test, 8, 4, &size);

	/* Truncated header, short and long total size. */
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, 31, &img), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size - 1, &img), -EINVAL);
	put_unaligned_le32(9, buf);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), -EINVAL);

	/* Empty segments. */
	buf = fw_image(test, 0, 4, &size);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), -EINVAL);
	buf = fw_image(test, 4, 0, &size);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), -EINVAL);

	/* Over the 2 MiB bound; lengths that would wrap a 32-bit sum. */
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, RUXC_FW_MAX_SIZE + 1, &img),
			-EINVAL);
	put_unaligned_le32(0xffffffff, buf);
	put_unaligned_le32(0x24, buf + 4);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, 32 + 0x23, &img), -EINVAL);
}

static void ruxc_fw_parse_destinations(struct kunit *test)
{
	static const u32 real[][2] = {
		{ 0xf010, 0x23ac },	/* 02fe */
		{ 0xedb8, 0x23a0 },	/* 02e6 */
		{ 0xfb3c, 0x23d4 },	/* 02f9 */
		{ 0xffb8, 0x23fc },	/* 091e */
	};
	struct ruxc_fw_image img;
	size_t size;
	u8 *buf;
	int i;

	/* The four receiver models' images. */
	for (i = 0; i < ARRAY_SIZE(real); i++) {
		buf = fw_image(test, real[i][0], real[i][1], &size);
		KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), 0);
	}

	/* The largest ILM and DLM that fit, then one byte more each. */
	buf = fw_image(test, RUXC_FW_ILM_END - RUXC_FW_ILM_BASE,
		       RUXC_FW_DLM_END - RUXC_FW_DLM_BASE, &size);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), 0);
	buf = fw_image(test, RUXC_FW_ILM_END - RUXC_FW_ILM_BASE + 1, 4, &size);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), -EINVAL);
	buf = fw_image(test, 4, RUXC_FW_DLM_END - RUXC_FW_DLM_BASE + 1, &size);
	KUNIT_EXPECT_EQ(test, ruxc_fw_parse(buf, size, &img), -EINVAL);
}

static void ruxc_fw_chunks(struct kunit *test)
{
	struct ruxc_fw_image img;
	struct ruxc_fw_chunk c;
	struct ruxc_fw_iter it;
	size_t size;
	u8 *buf = fw_image(test, RUXC_FW_CHUNK_SIZE + 1, 3, &size);

	KUNIT_ASSERT_EQ(test, ruxc_fw_parse(buf, size, &img), 0);
	ruxc_fw_iter_init(&it, &img);

	KUNIT_ASSERT_TRUE(test, ruxc_fw_iter_next(&it, &c));
	KUNIT_EXPECT_EQ(test, c.addr, RUXC_FW_ILM_BASE);
	KUNIT_EXPECT_EQ(test, c.len, RUXC_FW_CHUNK_SIZE);
	KUNIT_EXPECT_EQ(test, c.padded_len, RUXC_FW_CHUNK_SIZE);

	KUNIT_ASSERT_TRUE(test, ruxc_fw_iter_next(&it, &c));
	KUNIT_EXPECT_EQ(test, c.addr, RUXC_FW_ILM_BASE + RUXC_FW_CHUNK_SIZE);
	KUNIT_EXPECT_EQ(test, c.len, 1);
	KUNIT_EXPECT_EQ(test, c.padded_len, 4);

	KUNIT_ASSERT_TRUE(test, ruxc_fw_iter_next(&it, &c));
	KUNIT_EXPECT_EQ(test, c.addr, RUXC_FW_DLM_BASE);
	KUNIT_EXPECT_EQ(test, c.len, 3);
	KUNIT_EXPECT_EQ(test, c.padded_len, 4);
	KUNIT_EXPECT_PTR_EQ(test, c.data, (const u8 *)img.dlm);

	KUNIT_EXPECT_FALSE(test, ruxc_fw_iter_next(&it, &c));
	KUNIT_EXPECT_FALSE(test, ruxc_fw_iter_next(&it, &c));
}

/* The 02fe image (61456 + 9132 bytes) gives five ILM and one DLM block. */
static void ruxc_fw_chunks_02fe_sizes(struct kunit *test)
{
	struct ruxc_fw_image img;
	struct ruxc_fw_chunk c;
	struct ruxc_fw_iter it;
	size_t size;
	int n = 0;
	u8 *buf = fw_image(test, 61456, 9132, &size);

	KUNIT_ASSERT_EQ(test, ruxc_fw_parse(buf, size, &img), 0);
	ruxc_fw_iter_init(&it, &img);
	while (ruxc_fw_iter_next(&it, &c))
		n++;
	KUNIT_EXPECT_EQ(test, n, 6);
	KUNIT_EXPECT_EQ(test, c.addr, RUXC_FW_DLM_BASE);
	KUNIT_EXPECT_EQ(test, c.padded_len, 9132);
}

static void ruxc_mcu_encode_layout(struct kunit *test)
{
	static const u8 payload[] = { 1, 0, 0, 0, 1, 0, 0, 0, 0xaa };
	u8 buf[32];
	int len;

	memset(buf, 0x55, sizeof(buf));
	len = ruxc_mcu_encode(buf, sizeof(buf), 0x01, 1, payload,
			      sizeof(payload));
	KUNIT_ASSERT_EQ(test, len, 4 + 12 + 4);
	KUNIT_EXPECT_EQ(test, len, (int)ruxc_mcu_msg_len(sizeof(payload)));
	/* bit 30, port 2 (CPU TX), command 1, sequence 1, length 12 */
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(buf), 0x5011000c);
	KUNIT_EXPECT_MEMEQ(test, buf + 4, payload, sizeof(payload));
	KUNIT_EXPECT_EQ(test, buf[13], 0);
	KUNIT_EXPECT_EQ(test, buf[15], 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(buf + 16), 0);
	KUNIT_EXPECT_EQ(test, buf[20], 0x55);

	/* A firmware block: command 0, sequence 0. */
	len = ruxc_mcu_encode(buf, sizeof(buf), 0, 0, payload, 4);
	KUNIT_EXPECT_EQ(test, len, 12);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(buf), 0x50000004);
}

static void ruxc_mcu_encode_rejects(struct kunit *test)
{
	u8 buf[16];

	KUNIT_EXPECT_EQ(test, ruxc_mcu_encode(buf, sizeof(buf), 0x80, 0, NULL, 0),
			-EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_mcu_encode(buf, sizeof(buf), 1, 16, NULL, 0),
			-EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_mcu_encode(buf, sizeof(buf), 1, 1, buf,
					      RUXC_MCU_MAX_PAYLOAD + 1),
			-EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_mcu_encode(buf, 11, 1, 1, buf, 4), -ENOSPC);
	KUNIT_EXPECT_EQ(test, ruxc_mcu_encode(buf, 12, 1, 1, buf, 4), 12);
}

static bool classify(u32 info, u8 *seq, enum ruxc_mcu_answer *answer)
{
	u8 msg[8] = { };

	put_unaligned_le32(info, msg);
	return ruxc_mcu_classify(msg, sizeof(msg), seq, answer);
}

static void ruxc_mcu_classify_answers(struct kunit *test)
{
	const u32 cpu = 1U << 27;
	enum ruxc_mcu_answer a;
	u8 seq;

	KUNIT_ASSERT_TRUE(test, classify(cpu | 5 << 16, &seq, &a));
	KUNIT_EXPECT_EQ(test, seq, 5);
	KUNIT_EXPECT_EQ(test, a, RUXC_MCU_DONE);
	KUNIT_ASSERT_TRUE(test, classify(cpu | 1 << 20 | 3 << 16, &seq, &a));
	KUNIT_EXPECT_EQ(test, seq, 3);
	KUNIT_EXPECT_EQ(test, a, RUXC_MCU_ERROR);
	KUNIT_ASSERT_TRUE(test, classify(cpu | 2 << 20 | 15 << 16, &seq, &a));
	KUNIT_EXPECT_EQ(test, seq, 15);
	KUNIT_EXPECT_EQ(test, a, RUXC_MCU_RETRY);

	/* Unnumbered, other events, an observed PACKET_RX, other ports. */
	KUNIT_EXPECT_FALSE(test, classify(cpu, &seq, &a));
	KUNIT_EXPECT_FALSE(test, classify(cpu | 4 << 20 | 2 << 16, &seq, &a));
	KUNIT_EXPECT_FALSE(test, classify(0x4ac10048, &seq, &a));
	KUNIT_EXPECT_FALSE(test, classify(5 << 16, &seq, &a));
	KUNIT_EXPECT_FALSE(test, ruxc_mcu_classify((const u8 *)"\x01\x02", 2,
						   &seq, &a));
}

static void ruxc_mcu_seq_wraps(struct kunit *test)
{
	u8 seq = 0;
	int i;

	for (i = 1; i <= 15; i++) {
		seq = ruxc_mcu_next_seq(seq);
		KUNIT_EXPECT_EQ(test, seq, i);
	}
	KUNIT_EXPECT_EQ(test, ruxc_mcu_next_seq(seq), 1);
}

static void ruxc_msg_encode_wlan(struct kunit *test)
{
	static const u8 payload[] = { 1, 2, 3, 4, 5 };
	u8 buf[16];

	memset(buf, 0x55, sizeof(buf));
	KUNIT_ASSERT_EQ(test, ruxc_msg_encode(buf, sizeof(buf), RUXC_TXD_WLAN,
					      payload, sizeof(payload)), 16);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(buf), 0x05080008);
	KUNIT_EXPECT_MEMEQ(test, buf + 4, payload, sizeof(payload));
	KUNIT_EXPECT_EQ(test, buf[9], 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(buf + 12), 0);
	/* Length bits belong to the encoder. */
	KUNIT_EXPECT_EQ(test, ruxc_msg_encode(buf, sizeof(buf), 1, NULL, 0),
			-EINVAL);
}

/* ---- ruxc_wlan.c ---- */

static const u8 rx_addr[RUXC_ADDR_LEN] = { 0x62, 0x45, 0xbd, 1, 2, 3 };
static const u8 pad_addr[RUXC_ADDR_LEN] = { 0x7e, 0xed, 0x00, 0x0a, 0x0b, 0x0c };

static void ruxc_channel_table(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, ruxc_channel_find(1), 0);
	KUNIT_EXPECT_EQ(test, ruxc_channel_find(165), 11);
	KUNIT_EXPECT_EQ(test, ruxc_channel_find(14), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_channel_find(0), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_power_entry_addr(&ruxc_channels[1]), 0x56);
	KUNIT_EXPECT_EQ(test, ruxc_power_entry_addr(&ruxc_channels[3]), 0x67);
	KUNIT_EXPECT_EQ(test, ruxc_power_entry_addr(&ruxc_channels[11]), 0x7b);
}

static void ruxc_switch_layout(struct kunit *test)
{
	struct ruxc_channel c = ruxc_channels[3];
	u8 msg[RUXC_SWITCH_LEN];

	c.power = 0x22;
	c.scan = true;
	ruxc_switch_payload(&c, msg);
	KUNIT_EXPECT_EQ(test, msg[0], 0x24);
	KUNIT_EXPECT_EQ(test, msg[4], 1);
	KUNIT_EXPECT_EQ(test, msg[5], 1);
	KUNIT_EXPECT_EQ(test, msg[16], RUXC_BW_40);
	KUNIT_EXPECT_EQ(test, msg[17], 0x22);
	KUNIT_EXPECT_EQ(test, msg[18], 1);
	KUNIT_EXPECT_EQ(test, msg[19], 0);
}

/* Every key table is cleared once, from its start to its end. */
static void ruxc_key_tables(struct kunit *test)
{
	static const u32 want[][2] = {
		{ 0xa800, 0xa844 },	/* attributes of the slots 0 to 16 */
		{ 0xa000, 0xa088 },	/* IVs */
		{ 0x8000, 0x8220 },	/* keys */
		{ 0xac00, 0xb000 },	/* shared keys */
		{ 0xb400, 0xb800 },
		{ 0xb000, 0xb010 },	/* their modes */
		{ 0xb3f0, 0xb400 },
	};
	unsigned int i = 0, t;
	u32 offset, at;
	size_t len;

	for (t = 0; t < ARRAY_SIZE(want); t++) {
		for (at = want[t][0]; at < want[t][1]; at += len) {
			len = ruxc_key_table_part(i++, &offset);
			KUNIT_ASSERT_GT(test, len, 0);
			KUNIT_ASSERT_LE(test, len, RUXC_KEY_BURST);
			KUNIT_EXPECT_EQ(test, len % 4, 0);
			KUNIT_ASSERT_EQ(test, offset, at);
		}
		KUNIT_ASSERT_EQ(test, at, want[t][1]);
	}
	KUNIT_EXPECT_EQ(test, i, 91);
	KUNIT_EXPECT_EQ(test, ruxc_key_table_part(i, &offset), 0);
}

static void ruxc_power_offsets(struct kunit *test)
{
	u8 entry[8] = { };

	entry[4] = 0x20;
	entry[5] = 0x30;
	entry[6] = 0x80 | 0x40 | 3;	/* band 2 at 20 MHz: +3 */
	KUNIT_EXPECT_EQ(test, ruxc_channel_power(&ruxc_channels[1], entry), 0x23);
	entry[7] = 0x80 | 2;		/* band 3: -2 */
	KUNIT_EXPECT_EQ(test, ruxc_channel_power(&ruxc_channels[2], entry), 0x1e);
	entry[6] = 0x05;		/* no valid bit: target */
	KUNIT_EXPECT_EQ(test, ruxc_channel_power(&ruxc_channels[1], entry), 0x20);
	KUNIT_EXPECT_EQ(test, ruxc_channel_power(&ruxc_channels[3], entry), 0x30);
}

static u16 trim(u8 t2_2, u8 t2_3, int t1_2)
{
	u8 t2[4] = { 0, 0, t2_2, t2_3 }, t1[4] = { 0, 0, t1_2, 0 };

	return ruxc_crystal_trim(t2, t1_2 < 0 ? NULL : t1);
}

static void ruxc_crystal_fallbacks(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, trim(0x05, 0x20, -1), 0x25);
	KUNIT_EXPECT_EQ(test, trim(0x85, 0x20, -1), 0x1b);
	KUNIT_EXPECT_EQ(test, trim(0xff, 0x20, -1), 0x20);
	KUNIT_EXPECT_EQ(test, trim(0x02, 0xff, 0x30), 0x32);
	KUNIT_EXPECT_EQ(test, trim(0x00, 0x00, 0xff), 0x14);
}

static void ruxc_address_prefix(struct kunit *test)
{
	static const u8 other[] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
	static const u8 want[] = { 0x62, 0x45, 0xbd, 0x33, 0x44, 0x55 };
	u8 a[RUXC_ADDR_LEN];

	ruxc_radio_address(rx_addr, a);
	KUNIT_EXPECT_MEMEQ(test, a, rx_addr, RUXC_ADDR_LEN);
	ruxc_radio_address(other, a);
	KUNIT_EXPECT_MEMEQ(test, a, want, RUXC_ADDR_LEN);
}

static void ruxc_candidates_layout(struct kunit *test)
{
	static const u32 want[] = {
		0, 149, 11, 1, 6, 11, 36, 40, 44, 48, 153, 157, 161, 165,
	};
	u8 out[RUXC_CANDIDATES_LEN];
	int i;

	ruxc_candidates_payload(ruxc_channels, 7, 0, out);
	for (i = 0; i < ARRAY_SIZE(want); i++)
		KUNIT_EXPECT_EQ(test, get_unaligned_le32(out + 4 * i), want[i]);
	ruxc_candidates_payload(ruxc_channels, 11, 1, out);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(out), 1);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(out + 4), 165);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(out + 52), 161);
}

static void ruxc_load_counts(struct kunit *test)
{
	u32 load;

	KUNIT_EXPECT_EQ(test, ruxc_busy_load(0, 0, &load), -EINVAL);
	KUNIT_ASSERT_EQ(test, ruxc_busy_load(30000, 20000, &load), 0);
	KUNIT_EXPECT_EQ(test, load, 40000);
	KUNIT_ASSERT_EQ(test, ruxc_busy_load(0, U32_MAX, &load), 0);
	KUNIT_EXPECT_EQ(test, load, RUXC_LOAD_FULL);
	KUNIT_ASSERT_EQ(test, ruxc_busy_load(U32_MAX, U32_MAX, &load), 0);
	KUNIT_EXPECT_EQ(test, load, 50000);
}

/* Windows surveys in us busy per ~15 ms dwell: quiet, and load on 165. */
static void surveyed(const u32 *busy_us, u32 *loads)
{
	int i;

	for (i = 0; i < RUXC_CHANNELS; i++)
		loads[i] = busy_us[i] * 20 / 3;	/* us / 150 % in 1/1000 % */
}

static void ruxc_load_recorded(struct kunit *test)
{
	static const u32 quiet_us[] = {
		5493, 2966, 477, 185, 322, 296, 643, 90, 81, 90, 86, 86,
	};
	static const u32 busy_us[] = {
		13727, 5333, 959, 271, 627, 180, 262, 6529, 157, 1745, 274, 9082,
	};
	u32 loads[RUXC_CHANNELS];
	u8 alt[3];

	surveyed(quiet_us, loads);
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 11);
	surveyed(busy_us, loads);
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 8);	/* 153 */
	ruxc_alternates(loads, no_networks, 0, 8, alt);
	KUNIT_EXPECT_EQ(test, alt[0], 44);
	KUNIT_EXPECT_EQ(test, alt[1], 48);
	KUNIT_EXPECT_EQ(test, alt[2], 36);
}

static void ruxc_load_ties(struct kunit *test)
{
	u32 loads[RUXC_CHANNELS];
	u8 alt[3];
	int i;

	for (i = 0; i < RUXC_CHANNELS; i++)
		loads[i] = 20000;
	loads[0] = 11000;
	loads[1] = 0;
	loads[2] = 1000;
	loads[3] = 10000;
	loads[7] = 10000;
	/* Upper band wins a tie; a quiet 2.4 GHz preference is not kept. */
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 7);
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 1), 7);
	ruxc_alternates(loads, no_networks, 0, 7, alt);
	KUNIT_EXPECT_EQ(test, alt[0], 6);
	KUNIT_EXPECT_EQ(test, alt[1], 36);
	KUNIT_EXPECT_EQ(test, alt[2], 153);

	loads[11] = 10000;
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 11);
	for (i = 3; i < RUXC_CHANNELS; i++)
		loads[i] = 11000;
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 1);
	loads[0] = 12000;
	loads[1] = 12000;
	loads[2] = 12000;
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 7);

	/* All quiet and equal: 149, then the rest of the upper band. */
	for (i = 0; i < RUXC_CHANNELS; i++)
		loads[i] = 2000;
	loads[11] = 40000;
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(loads, 11), 7);
	ruxc_alternates(loads, no_networks, 0, 7, alt);
	KUNIT_EXPECT_EQ(test, alt[0], 153);
	KUNIT_EXPECT_EQ(test, alt[1], 157);
	KUNIT_EXPECT_EQ(test, alt[2], 161);
}

/* Networks and the other receivers' channels in the ranking. */
static void ruxc_load_others(struct kunit *test)
{
	u8 networks[RUXC_CHANNELS], alt[3];
	u32 loads[RUXC_CHANNELS], out[RUXC_CHANNELS];
	int i;

	for (i = 0; i < RUXC_CHANNELS; i++)
		loads[i] = 2000;
	memcpy(networks, no_networks, sizeof(networks));
	networks[7] = 2;	/* 149 */
	networks[4] = 0;	/* 40 */
	ruxc_alternates(loads, networks, 0, 11, alt);
	KUNIT_EXPECT_EQ(test, alt[0], 40);
	KUNIT_EXPECT_EQ(test, alt[1], 153);
	KUNIT_EXPECT_EQ(test, alt[2], 157);

	/* 165 in use elsewhere: the next one, while it is quiet. */
	ruxc_count_elsewhere(loads, BIT(11), out);
	KUNIT_EXPECT_EQ(test, out[11], 20000);
	KUNIT_EXPECT_EQ(test, out[10], 2000);
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(out, 11), 7);
	/* All others busier: shared. A higher load of its own stays. */
	for (i = 0; i < RUXC_CHANNELS; i++)
		loads[i] = 25000;
	loads[11] = 0;
	loads[3] = 40000;
	ruxc_count_elsewhere(loads, BIT(11) | BIT(3), out);
	KUNIT_EXPECT_EQ(test, out[3], 40000);
	KUNIT_EXPECT_EQ(test, ruxc_pick_by_load(out, 11), 11);

	/* A channel in use is advertised last, however busy the others. */
	loads[10] = 20000;
	networks[10] = 0;
	networks[4] = RUXC_NETWORKS_UNKNOWN;
	networks[7] = RUXC_NETWORKS_UNKNOWN;
	ruxc_alternates(loads, networks, 0, 11, alt);
	KUNIT_EXPECT_EQ(test, alt[0], 161);
	ruxc_alternates(loads, networks, BIT(10), 11, alt);
	KUNIT_EXPECT_EQ(test, alt[0], 149);
	KUNIT_EXPECT_EQ(test, alt[1], 153);
	KUNIT_EXPECT_EQ(test, alt[2], 157);
}

/* The frames of a channel switch, as in a Windows USB capture. */
static void ruxc_switch_frames(struct kunit *test)
{
	static const u8 alt[] = { 165, 48, 153 };
	u8 msg[RUXC_SWITCH_LEN], plain[RUXC_SWITCH_LEN];
	u8 b[RUXC_BEACON_LEN], c[RUXC_BEACON_LEN];
	u8 notice[RUXC_CLIENT_SWITCH_LEN];
	int i;

	ruxc_switch_payload(&ruxc_channels[8], plain);
	ruxc_timed_switch_payload(&ruxc_channels[8], 0x01020304, 0x30d40, msg);
	KUNIT_EXPECT_EQ(test, msg[0], 153);
	KUNIT_EXPECT_EQ(test, msg[7], 2);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(msg + 8), 0x01020304);
	KUNIT_EXPECT_EQ(test, get_unaligned_le32(msg + 12), 0x30d40);
	KUNIT_EXPECT_EQ(test, msg[18], 1);
	KUNIT_EXPECT_MEMEQ(test, msg, plain, 7);
	KUNIT_EXPECT_MEMEQ(test, msg + 16, plain + 16, 2);
	ruxc_timed_switch_payload(&ruxc_channels[9], 0, 0, msg);
	KUNIT_EXPECT_EQ(test, msg[18], 0);

	ruxc_beacon(rx_addr, 36, false, alt, b);
	ruxc_beacon(rx_addr, 36, false, alt, c);
	ruxc_beacon_switching(c);
	for (i = 0; i < RUXC_BEACON_LEN; i++)
		KUNIT_EXPECT_EQ(test, c[i], i == 66 ? 0x08 : b[i]);
	/* The elements begin with the empty SSID and the Microsoft one. */
	KUNIT_EXPECT_EQ(test, b[RUXC_BEACON_IES + 2], 0xdd);

	ruxc_switch_notice(161, 0x0102030405060708, 0x1112131415161718, notice);
	KUNIT_EXPECT_EQ(test, get_unaligned_le64(notice), 0x0102030405060708);
	KUNIT_EXPECT_EQ(test, notice[8], 161);
	KUNIT_EXPECT_EQ(test, get_unaligned_le64(notice + 9),
			0x1112131415161718);
	KUNIT_EXPECT_EQ(test, notice[17], 0);
}

static void ruxc_beacon_layout(struct kunit *test)
{
	static const u8 head[] = { 0x08, 0x00, 0x00, 0x20, 0x02, 0x00, 56, 0 };
	static const u8 alt[] = { 165, 48, 153 };
	u8 b[RUXC_BEACON_LEN];

	ruxc_beacon(rx_addr, 36, true, alt, b);
	KUNIT_EXPECT_MEMEQ(test, b, head, sizeof(head));
	KUNIT_EXPECT_EQ(test, b[20], 0x80);
	KUNIT_EXPECT_EQ(test, b[24], 0xff);
	KUNIT_EXPECT_EQ(test, b[29], 0xff);
	KUNIT_EXPECT_MEMEQ(test, b + 30, rx_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_MEMEQ(test, b + 36, rx_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(b + 52), 100);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(b + 54), 0xc631);
	KUNIT_EXPECT_EQ(test, b[58], 0xdd);
	KUNIT_EXPECT_EQ(test, b[56 + 10], 1);
	KUNIT_EXPECT_MEMEQ(test, b + 67, alt, 3);
	KUNIT_EXPECT_EQ(test, b[56 + 14], 36);
	KUNIT_EXPECT_EQ(test, b[75], 0);
}

static void ruxc_template_layout(struct kunit *test)
{
	u8 t[RUXC_TEMPLATE_LEN];

	ruxc_template_probe(rx_addr, t);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 2), 0x2000);
	KUNIT_EXPECT_EQ(test, t[4], 0x02);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 6), 36);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 20), 0x0040);
	KUNIT_EXPECT_EQ(test, t[24], 0xff);
	KUNIT_EXPECT_MEMEQ(test, t + 30, rx_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, t[36], 0xff);
	KUNIT_EXPECT_EQ(test, t[46], 0x01);
	KUNIT_EXPECT_EQ(test, t[55], 0x6c);

	ruxc_template_pair(rx_addr, 153, 157, t);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 6), 34);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 20), 0x0070);
	KUNIT_EXPECT_MEMEQ(test, t + 36, rx_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, t[44], 0x70);
	KUNIT_EXPECT_EQ(test, t[45], 0x0f);
	KUNIT_EXPECT_EQ(test, t[48], 153);
	KUNIT_EXPECT_EQ(test, t[49], 157);
	KUNIT_EXPECT_EQ(test, t[50], 0);
	KUNIT_EXPECT_EQ(test, t[55], 0);

	ruxc_template_assoc(rx_addr, t);
	KUNIT_EXPECT_EQ(test, t[4], 0x03);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 20), 0x0010);
	KUNIT_EXPECT_EQ(test, t[24], 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 46), 0x0110);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(t + 48), 0x0f00);
}

static void ruxc_responses(struct kunit *test)
{
	static const u8 pair_tail[] = {
		0x70, 0x02, 0x00, 0x45, 0x55, 0x01, 0x0f, 0x8f, 0xff, 0x87, 0x1f,
	};
	u8 p[RUXC_WLAN_PACKET_MAX];

	KUNIT_ASSERT_EQ(test, ruxc_pair_response(rx_addr, pad_addr, p, sizeof(p)),
			20 + 35);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p), 0x00a0);	/* density 4 */
	KUNIT_EXPECT_EQ(test, p[4], 0x01);
	KUNIT_EXPECT_EQ(test, p[5], 0xff);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p + 6), 35);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p + 20), 0x0070);
	KUNIT_EXPECT_MEMEQ(test, p + 24, pad_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_MEMEQ(test, p + 30, rx_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_MEMEQ(test, p + 44, pair_tail, sizeof(pair_tail));

	KUNIT_ASSERT_EQ(test, ruxc_assoc_response(rx_addr, pad_addr, p, sizeof(p)),
			20 + 38);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p + 20), 0x0010);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p + 44), 0);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p + 46), 0x0110);
	KUNIT_EXPECT_EQ(test, get_unaligned_le16(p + 48), 0x0f00);
	KUNIT_EXPECT_EQ(test, ruxc_assoc_response(rx_addr, pad_addr, p, 57),
			-ENOSPC);
}

/* A port-0 receive message carrying one frame, as ruxone-us builds it. */
static size_t rx_frame(u8 *buf, u8 kind, u8 wcid, const u8 *body,
		       size_t body_len, bool padded)
{
	size_t hlen = kind == 0x88 ? 26 : 24;
	size_t flen = hlen + body_len;
	size_t len = 4 + 32 + flen + (padded ? 2 : 0) + 4;

	memset(buf, 0, len);
	buf[5] = padded ? BIT(6) : 0;
	put_unaligned_le32(wcid | (u32)flen << 16, buf + 8);
	buf[4 + 32] = kind;
	memcpy(buf + 4 + 32 + 10, pad_addr, RUXC_ADDR_LEN);
	memcpy(buf + 4 + 32 + hlen + (padded ? 2 : 0), body, body_len);
	return len;
}

/* Answers to a switch notice and to a survey request. */
static void ruxc_rx_channel(struct kunit *test)
{
	static const u8 sw[] = { 0x70, 4, 0, 153, 5, 4, 3, 2, 1, 0, 0, 0 };
	static const struct {
		u8 body[16];
		size_t len;
		int networks;	/* -1: not a survey event */
	} survey[] = {
		{ { 0x70, 8, 0, 153, 3, 0, 0xa0 }, 7, 0 },
		{ { 0x70, 8, 0, 153, 1, 0, 0xa0 }, 7, 0 },
		{ { 0x70, 8, 0, 153, 1, 1 }, 16, 1 },
		{ { 0x70, 8, 0, 153, 1, 1 }, 15, -1 },
		/* A count without its list, a failed survey, too short. */
		{ { 0x70, 8, 0, 153, 3, 22, 0xa0 }, 7, -1 },
		{ { 0x70, 8, 1, 153, 3, 0, 0xa0 }, 7, -1 },
		{ { 0x70, 8 }, 2, -1 },
	};
	struct ruxc_rx_event ev;
	u8 buf[128];
	size_t len;
	int i, kind;

	len = rx_frame(buf, 0x70, 2, sw, sizeof(sw), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_SWITCHED);
	KUNIT_EXPECT_EQ(test, ev.wcid, 2);
	KUNIT_EXPECT_EQ(test, ev.status, 0);
	KUNIT_EXPECT_EQ(test, ev.channel, 153);
	KUNIT_EXPECT_EQ(test, ev.tsf_low, 0x02030405);
	len = rx_frame(buf, 0x70, 2, sw, sizeof(sw) - 1, false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	len = rx_frame(buf, 0x70, 0, sw, sizeof(sw), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);
	len = rx_frame(buf, 0x70, 0xff, sw, sizeof(sw), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);

	for (i = 0; i < ARRAY_SIZE(survey); i++) {
		len = rx_frame(buf, 0x70, 1, survey[i].body, survey[i].len,
			       false);
		kind = ruxc_rx_decode(buf, len, &ev);
		if (survey[i].networks < 0) {
			KUNIT_EXPECT_EQ(test, kind, RUXC_RX_NONE);
			continue;
		}
		KUNIT_EXPECT_EQ(test, kind, RUXC_RX_SURVEY);
		KUNIT_EXPECT_EQ(test, ev.wcid, 1);
		KUNIT_EXPECT_EQ(test, ev.channel, 153);
		KUNIT_EXPECT_EQ(test, ev.networks, survey[i].networks);
	}
}

static void ruxc_address_ports(struct kunit *test)
{
	static const char text[] =
		"3-1.2=62:45:bd:01:02:03,1-4=62:45:BF:0a:0B:0c";
	static const u8 first[] = { 0x62, 0x45, 0xbd, 1, 2, 3 };
	static const u8 second[] = { 0x62, 0x45, 0xbf, 0x0a, 0x0b, 0x0c };
	const char *problem;
	u8 addr[RUXC_ADDR_LEN];
	int entry;

	KUNIT_EXPECT_EQ(test, ruxc_address_for_port(text, "3-1.2", addr, &entry,
						    &problem), 1);
	KUNIT_EXPECT_MEMEQ(test, addr, first, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_address_for_port(text, "1-4", addr, &entry,
						    &problem), 1);
	KUNIT_EXPECT_MEMEQ(test, addr, second, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_address_for_port(text, "1-4.1", addr, &entry,
						    &problem), 0);
	KUNIT_EXPECT_EQ(test, ruxc_address_for_port(text, "3-1", addr, &entry,
						    &problem), 0);
	KUNIT_EXPECT_EQ(test, ruxc_address_for_port("", "3-1", addr, &entry,
						    &problem), 0);
}

static void ruxc_address_refused(struct kunit *test)
{
	static const struct {
		const char *text;
		int entry;
		const char *problem;	/* a part of it */
	} bad[] = {
		{ "3-1", 1, "port=address" },
		{ "62:45:bd:01:02:03", 1, "port=address" },
		{ "3-1=62:45:bd:01:02:03,", 2, "port=address" },
		{ "usb3=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-=62:45:bd:01:02:03", 1, "USB port such" },
		{ "-1=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-01=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-1234=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-1:1.0=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-1..2=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-1-2=62:45:bd:01:02:03", 1, "USB port such" },
		{ "=62:45:bd:01:02:03", 1, "USB port such" },
		{ "3-1=", 1, "not an address" },
		{ "3-1=62:45:bd:01:02", 1, "not an address" },
		{ "3-1=62:45:bd:01:02:03:04", 1, "not an address" },
		{ "3-1=62:45:bd:01:02:0g", 1, "not an address" },
		{ "3-1=62-45-bd-01-02-03", 1, "not an address" },
		{ "3-1=62:45:bd:01:02:+3", 1, "not an address" },
		{ "3-1=63:45:bd:01:02:03", 1, "multicast" },
		{ "3-1=ff:ff:ff:ff:ff:ff", 1, "multicast" },
		{ "3-1=62:45:c4:01:02:03", 1, "only connect" },
		{ "3-1=62:45:bd:01:02:03,3-1=62:45:bd:01:02:04", 2,
		  "port twice" },
		{ "3-1=62:45:bd:01:02:03,3-2=62:45:b1:01:02:03,3-3=62:45:BD:01:02:03",
		  3, "address twice" },
	};
	const char *problem;
	u8 addr[RUXC_ADDR_LEN];
	int i, entry, err;

	for (i = 0; i < ARRAY_SIZE(bad); i++) {
		/* Also for a receiver that no entry names. */
		err = ruxc_address_for_port(bad[i].text, i & 1 ? "3-1" : "9-9",
					    addr, &entry, &problem);
		KUNIT_EXPECT_EQ_MSG(test, err, -EINVAL, "%s", bad[i].text);
		KUNIT_EXPECT_EQ_MSG(test, entry, bad[i].entry, "%s", bad[i].text);
		KUNIT_ASSERT_NOT_NULL(test, problem);
		KUNIT_EXPECT_TRUE_MSG(test, strstr(problem, bad[i].problem),
				      "%s: %s", bad[i].text, problem);
	}
}

/* xone's list, hashed. */
static void ruxc_address_digest(struct kunit *test)
{
	static const char hex[] =
		"67e3269868e132b5bf3d884226d7c70b3737399d646f107945b909858431ba78";
	static const u8 own[] = { 0x62, 0x45, 0xbd, 1, 2, 3 };
	u8 digest[SHA256_DIGEST_SIZE];

	KUNIT_ASSERT_EQ(test, hex2bin(digest, hex, sizeof(digest)), 0);
	KUNIT_EXPECT_TRUE(test, counterfeit_digest(digest));
	digest[31] ^= 1;
	KUNIT_EXPECT_FALSE(test, counterfeit_digest(digest));
	KUNIT_EXPECT_FALSE(test, ruxc_address_counterfeit(own));
}

static void ruxc_rx_frames(struct kunit *test)
{
	static const u8 gip[] = { 0x20, 0, 1, 0 };
	static const u8 pair[] = { 0x70, 0x01 };
	static const u8 enc[] = { 0x70, 0x10 };
	static const u8 other[] = { 0x70, 0x07 };
	static const u8 junk[] = { 0x71, 0x01 };
	struct ruxc_rx_event ev;
	u8 buf[128];
	size_t len;

	len = rx_frame(buf, 0x88, 2, gip, sizeof(gip), true);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_DATA);
	KUNIT_EXPECT_EQ(test, ev.wcid, 2);
	KUNIT_EXPECT_EQ(test, ev.data_len, 4);
	KUNIT_EXPECT_MEMEQ(test, ev.addr, pad_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_FALSE(test, ev.protected);
	/* The receiver's word that it was decrypted counts, not the header. */
	buf[4 + 2] = 0x01;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_DATA);
	KUNIT_EXPECT_FALSE(test, ev.protected);
	buf[4 + 32 + 1] = 0x40;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_DATA);
	KUNIT_EXPECT_TRUE(test, ev.protected);
	KUNIT_EXPECT_EQ(test, ev.data_len, 4);
	buf[4 + 1] |= 0x02;		/* ICV error */
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	buf[4 + 1] ^= 0x02 | 0x04;	/* MIC error */
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	buf[4 + 1] ^= 0x04;
	buf[4 + 2] = 0;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_DATA);
	KUNIT_EXPECT_FALSE(test, ev.protected);

	len = rx_frame(buf, 0x88, 0, gip, sizeof(gip), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);
	len = rx_frame(buf, 0x88, 17, gip, sizeof(gip), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);
	/* Another network's frames while promiscuous: no slot, not malformed. */
	len = rx_frame(buf, 0x88, 0xff, gip, sizeof(gip), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	len = rx_frame(buf, 0xa0, 0xff, NULL, 0, false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	len = rx_frame(buf, 0x70, 0xff, enc, sizeof(enc), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);

	len = rx_frame(buf, 0x00, 0xff, NULL, 0, false);
	memcpy(buf + 4 + 32 + 4, rx_addr, RUXC_ADDR_LEN);
	buf[4 + 32 + 16] = 0x42;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_ASSOC);
	KUNIT_EXPECT_MEMEQ(test, ev.addr, pad_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_MEMEQ(test, ev.ra, rx_addr, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, ev.bssid[0], 0x42);
	buf[4 + 32 + 10] = 0x01;	/* group address */
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);
	memset(buf + 4 + 32 + 10, 0, RUXC_ADDR_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);

	len = rx_frame(buf, 0xa0, 3, NULL, 0, false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_DISASSOC);
	KUNIT_EXPECT_EQ(test, ev.wcid, 3);
	KUNIT_EXPECT_MEMEQ(test, ev.addr, pad_addr, RUXC_ADDR_LEN);

	len = rx_frame(buf, 0x70, 0xff, pair, sizeof(pair), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_PAIR);
	KUNIT_EXPECT_MEMEQ(test, ev.addr, pad_addr, RUXC_ADDR_LEN);
	len = rx_frame(buf, 0x70, 4, enc, sizeof(enc), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_ENCRYPT);
	KUNIT_EXPECT_EQ(test, ev.wcid, 4);
	KUNIT_EXPECT_MEMEQ(test, ev.addr, pad_addr, RUXC_ADDR_LEN);
	len = rx_frame(buf, 0x70, 4, other, sizeof(other), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	len = rx_frame(buf, 0x70, 4, junk, sizeof(junk), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);
	len = rx_frame(buf, 0x70, 4, NULL, 0, false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);

	/* Beacons and other management frames are not for the clients. */
	len = rx_frame(buf, 0x80, 0xff, gip, sizeof(gip), false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
	/* Four-address frames are outside the model. */
	len = rx_frame(buf, 0x88, 1, gip, sizeof(gip), false);
	buf[4 + 32 + 1] = 0x03;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_BAD);
}

static void ruxc_rx_edges(struct kunit *test)
{
	struct ruxc_rx_event ev;
	u8 buf[128] = { };
	u8 *big;
	size_t len;

	/* A 16-byte RTS while promiscuous: dropped silently. */
	put_unaligned_le32(0x00080030, buf);
	put_unaligned_le32(0xff | 16 << 16, buf + 8);
	buf[36] = 0xb4;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 4 + 32 + 16 + 4, &ev),
			RUXC_RX_NONE);

	/* A frame longer than its delivery (own beacon): dropped silently. */
	len = rx_frame(buf, 0x00, 0xff, NULL, 0, false);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len - 5, &ev), RUXC_RX_NONE);

	/* Too short for the RXWI, the FCE words, or too long. */
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 20, &ev), RUXC_RX_BAD);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 7, &ev), RUXC_RX_BAD);
	big = kunit_kzalloc(test, 0x8401, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, big);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(big, 0x8401, &ev), RUXC_RX_BAD);

	/* Command sequence 1 is not an event (xone). */
	len = rx_frame(buf, 0x00, 0xff, NULL, 0, false);
	put_unaligned_le32(1 << 16, buf);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, len, &ev), RUXC_RX_NONE);
}

static void ruxc_rx_events(struct kunit *test)
{
	struct ruxc_rx_event ev;
	u8 buf[12] = { };

	put_unaligned_le32(1U << 27 | 4U << 20, buf);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 8, &ev), RUXC_RX_BUTTON);

	put_unaligned_le32(1U << 27 | 14U << 20 | 4, buf);
	buf[4] = 2;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 12, &ev), RUXC_RX_LOST);
	KUNIT_EXPECT_EQ(test, ev.wcid, 2);
	buf[4] = 0;
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 12, &ev), RUXC_RX_BAD);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 8, &ev), RUXC_RX_BAD);

	/* An unknown event, a PACKET_RX with no frame, other ports. */
	put_unaligned_le32(1U << 27 | 10U << 20, buf);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 12, &ev), RUXC_RX_NONE);
	put_unaligned_le32(1U << 27 | 12U << 20, buf);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 12, &ev), RUXC_RX_BAD);
	put_unaligned_le32(2U << 27 | 4U << 20, buf);
	KUNIT_EXPECT_EQ(test, ruxc_rx_decode(buf, 12, &ev), RUXC_RX_NONE);
}

/* ---- GIP frames to a client (ruxc_wlan.c) ---- */

static void ruxc_gip_frame_layout(struct kunit *test)
{
	static const u8 rx[6] = { 0x62, 0x45, 0xbd, 1, 2, 3 };
	static const u8 pad[6] = { 0x02, 0, 0, 0, 0, 0xa1 };
	static const u8 gip[] = { 0x04, 0x20, 0x01, 0x00 };
	static const u8 txwi[] = { 0xa0, 0x00, 0x00, 0x20, 0x01, 0x01, 30, 0 };
	static const u8 cmd_txwi[] = { 0xa0, 0x00, 0x00, 0x20, 0x01, 0x00, 28, 0 };
	static const u8 data[2];
	u8 out[96];
	int n;

	/* xone_dongle_prep_packet (vector from the ruxone-us unit test). */
	n = ruxc_gip_frame(rx, 2, pad, false, gip, sizeof(gip), out,
			   sizeof(out));
	KUNIT_ASSERT_EQ(test, n, 8 + 20 + 26 + 2 + 4);
	KUNIT_EXPECT_EQ(test, out[2], 0);
	KUNIT_EXPECT_EQ(test, out[3], 1);
	KUNIT_EXPECT_MEMEQ(test, out + 8, txwi, sizeof(txwi));
	KUNIT_EXPECT_EQ(test, out[28], 0x88);
	KUNIT_EXPECT_EQ(test, out[29], 0x02);
	KUNIT_EXPECT_EQ(test, out[30], 144);
	KUNIT_EXPECT_MEMEQ(test, out + 32, pad, 6);
	KUNIT_EXPECT_MEMEQ(test, out + 38, rx, 6);
	KUNIT_EXPECT_MEMEQ(test, out + 44, rx, 6);
	KUNIT_EXPECT_MEMEQ(test, out + 56, gip, sizeof(gip));
	n = ruxc_gip_frame(rx, 2, pad, true, gip, sizeof(gip), out,
			   sizeof(out));
	KUNIT_EXPECT_EQ(test, out[29], 0x42);
	KUNIT_EXPECT_EQ(test, ruxc_gip_frame(rx, 0, pad, false, gip, 4, out,
					     sizeof(out)), -ENOSPC);
	KUNIT_EXPECT_EQ(test, ruxc_gip_frame(rx, 1, pad, false, gip, 4, out,
					     59), -ENOSPC);

	/* Enable-encryption client command: 70 10 00 00. */
	n = ruxc_client_command(rx, 1, pad, RUXC_CLIENT_ENCRYPT, data,
				sizeof(data), out, sizeof(out));
	KUNIT_ASSERT_EQ(test, n, 8 + 20 + 24 + 4);
	KUNIT_EXPECT_EQ(test, out[3], 0);
	KUNIT_EXPECT_MEMEQ(test, out + 8, cmd_txwi, sizeof(cmd_txwi));
	KUNIT_EXPECT_EQ(test, out[28], 0x70);
	KUNIT_EXPECT_EQ(test, out[29], 0x00);
	KUNIT_EXPECT_EQ(test, out[52], 0x70);
	KUNIT_EXPECT_EQ(test, out[53], 0x10);
	KUNIT_EXPECT_EQ(test, out[54], 0);
	KUNIT_EXPECT_EQ(test, out[55], 0);
}

/* ---- authentication (ruxc_auth.c) ---- */

static void ruxc_prf_vectors(struct kunit *test)
{
	static const u8 tls[100] = {
		0xe3, 0xf2, 0x29, 0xba, 0x72, 0x7b, 0xe1, 0x7b, 0x8d, 0x12,
		0x26, 0x20, 0x55, 0x7c, 0xd4, 0x53, 0xc2, 0xaa, 0xb2, 0x1d,
		0x07, 0xc3, 0xd4, 0x95, 0x32, 0x9b, 0x52, 0xd4, 0xe6, 0x1e,
		0xdb, 0x5a, 0x6b, 0x30, 0x17, 0x91, 0xe9, 0x0d, 0x35, 0xc9,
		0xc9, 0xa4, 0x6b, 0x4e, 0x14, 0xba, 0xf9, 0xaf, 0x0f, 0xa0,
		0x22, 0xf7, 0x07, 0x7d, 0xef, 0x17, 0xab, 0xfd, 0x37, 0x97,
		0xc0, 0x56, 0x4b, 0xab, 0x4f, 0xbc, 0x91, 0x66, 0x6e, 0x9d,
		0xef, 0x9b, 0x97, 0xfc, 0xe3, 0x4f, 0x79, 0x67, 0x89, 0xba,
		0xa4, 0x80, 0x82, 0xd1, 0x22, 0xee, 0x42, 0xc5, 0xa7, 0x2e,
		0x5a, 0x51, 0x10, 0xff, 0xf7, 0x01, 0x87, 0x34, 0x7b, 0x66,
	};
	static const u8 master[48] = {
		0x3b, 0x80, 0x2b, 0x92, 0xa8, 0xf6, 0xf7, 0x29, 0x33, 0xad,
		0x47, 0x9e, 0x5a, 0x72, 0x7d, 0x63, 0x49, 0x3c, 0x05, 0x33,
		0xee, 0x9d, 0x75, 0x87, 0xc5, 0xd7, 0x24, 0xf3, 0x19, 0xd4,
		0x28, 0x3f, 0x42, 0x81, 0x3e, 0xc8, 0x0a, 0x62, 0x88, 0x7f,
		0xe8, 0x00, 0xa2, 0x42, 0xbe, 0xd6, 0xe4, 0x46,
	};
	static const u8 key[16] = {
		0xf6, 0x65, 0x1f, 0xe6, 0xd5, 0x06, 0xcb, 0x8b,
		0x6f, 0x40, 0xa0, 0xa3, 0xd8, 0x87, 0x5e, 0xab,
	};
	u8 k[48], seed[64], out[100];
	int i;

	ruxc_prf(st_prf_key, sizeof(st_prf_key), "test label", st_prf_seed,
		 sizeof(st_prf_seed), out, sizeof(out));
	KUNIT_EXPECT_MEMEQ(test, out, tls, sizeof(tls));

	/* GIP labels and lengths (ruxone-us values, Python hmac). */
	for (i = 0; i < 64; i++) {
		k[i % 48] = i % 48;
		seed[i] = 64 + i;
	}
	ruxc_prf(k, 32, ruxc_auth_label_master, seed, 64, out, 48);
	KUNIT_EXPECT_MEMEQ(test, out, master, sizeof(master));
	for (i = 0; i < 64; i++)
		seed[i] = 100 + i;
	ruxc_prf(k, 48, ruxc_auth_label_key, seed, 64, out, 16);
	KUNIT_EXPECT_MEMEQ(test, out, key, sizeof(key));
}

static void ruxc_ecdh_known_answer(struct kunit *test)
{
	u8 pub[RUXC_AUTH_PUB_LEN], x[RUXC_AUTH_SECRET_LEN], bad[64];
	struct ruxc_ecdh *e;

	KUNIT_ASSERT_EQ(test, ruxc_ecdh_new(&e, ruxc_auth_kat_priv), 0);
	KUNIT_EXPECT_EQ(test, ruxc_ecdh_public(e, pub), 0);
	KUNIT_EXPECT_MEMEQ(test, pub, ruxc_auth_kat_host_pub, sizeof(pub));
	KUNIT_EXPECT_EQ(test, ruxc_ecdh_shared(e, ruxc_auth_kat_client_pub, x),
			0);
	KUNIT_EXPECT_MEMEQ(test, x, ruxc_auth_kat_shared, sizeof(x));
	/* Not a point on the curve. */
	memset(bad, 0xff, sizeof(bad));
	KUNIT_EXPECT_LT(test, ruxc_ecdh_shared(e, bad, x), 0);
	ruxc_ecdh_free(e);
	KUNIT_EXPECT_EQ(test, ruxc_auth_selftest(), 0);
}

/* The ruxone-us test RNG (xorshift64), little-endian words. */
static void kat_random(void *ctx, u8 *buf, size_t len)
{
	u64 *v = ctx;
	u8 w[8];
	size_t n;

	while (len) {
		*v ^= *v << 13;
		*v ^= *v >> 7;
		*v ^= *v << 17;
		put_unaligned_le64(*v, w);
		n = min(len, sizeof(w));
		memcpy(buf, w, n);
		buf += n;
		len -= n;
	}
}

static const u8 kat_ack[] = { 0x00, 0xc1, 0x00, 0x01, 0x00, 0x00 };

/* A client AUTH data message (handshake header, data header v2, body). */
static size_t kat_msg(u8 *m, u8 hs, u8 cmd, const u8 *body, size_t len)
{
	m[0] = 0x00;
	m[1] = 0xc2;
	m[2] = 0x00;
	m[3] = hs;
	put_unaligned_be16(len + 4, m + 4);
	m[6] = cmd;
	m[7] = 2;
	put_unaligned_be16(len, m + 8);
	if (body)
		memcpy(m + 10, body, len);
	else
		memset(m + 10, 0, len);
	return 10 + len;
}

/* Header bytes and lengths of each host message in a Windows capture. */
static const struct {
	u8 hdr[10];
	u8 n, len;
} kat_windows[9] = {
	{ { 0x00, 0x41, 0x00, 0x01, 0x00, 0x2c, 0x01, 0x01, 0x00, 0x28 }, 10, 58 },
	{ { 0x00, 0x42, 0x00, 0x02, 0x00, 0x54, 0, 0, 0, 0 }, 10, 14 },
	{ { 0x00, 0x41, 0x00, 0x21, 0x00, 0x28, 0x21, 0x02, 0x00, 0x24 }, 10, 54 },
	{ { 0x00, 0x42, 0x00, 0x22, 0x00, 0xb0, 0, 0, 0, 0 }, 10, 14 },
	{ { 0x00, 0x42, 0x00, 0x23, 0x03, 0x04, 0, 0, 0, 0 }, 10, 14 },
	{ { 0x00, 0x42, 0x00, 0x24, 0x00, 0x84, 0, 0, 0, 0 }, 10, 14 },
	{ { 0x00, 0x41, 0x00, 0x25, 0x00, 0x44, 0x25, 0x02, 0x00, 0x40 }, 10, 82 },
	{ { 0x00, 0x41, 0x00, 0x26, 0x00, 0x24, 0x26, 0x02, 0x00, 0x20 }, 10, 50 },
	{ { 0x00, 0x42, 0x00, 0x27, 0x00, 0x44, 0, 0, 0, 0 }, 10, 14 },
};

static void kat_check(struct kunit *test, const struct ruxc_auth_msg *m,
		      int i)
{
	KUNIT_EXPECT_EQ_MSG(test, m->len, kat_windows[i].len, "message %d", i);
	KUNIT_EXPECT_MEMEQ_MSG(test, m->data, kat_windows[i].hdr,
			       kat_windows[i].n, "message %d", i);
	KUNIT_EXPECT_TRUE(test, m->ack);
	KUNIT_EXPECT_TRUE(test, !memchr_inv(m->data + m->len - 8, 0, 8));
}

/*
 * Known answers from the ruxone-us test (checked there against an
 * independent Python implementation): with the ruxone-us test RNG seed
 * for the host randoms and the private key that RNG yields there, the
 * host public key, host Finished, acceptance of the device Finished and
 * the link key match byte for byte.
 */
static void ruxc_auth_known_answer(struct kunit *test)
{
	static const u8 host_fin[32] = {
		0x4a, 0x62, 0x8a, 0x69, 0x0f, 0xb0, 0x8a, 0x11,
		0x81, 0xcf, 0x89, 0x92, 0xa2, 0xf4, 0xbb, 0xae,
		0x43, 0x57, 0x10, 0x48, 0xc4, 0x6d, 0x89, 0x2a,
		0x5d, 0xae, 0xc8, 0x3e, 0x1c, 0x06, 0x79, 0x63,
	};
	static const u8 dev_fin[32] = {
		0x04, 0xdf, 0x73, 0x4f, 0xc8, 0x3e, 0x0b, 0x64,
		0x43, 0x68, 0x94, 0x77, 0x3c, 0x9b, 0x54, 0x99,
		0x08, 0x0c, 0x80, 0xb0, 0x3f, 0x08, 0xeb, 0x9c,
		0x60, 0xb3, 0x85, 0x80, 0x12, 0x92, 0x02, 0x07,
	};
	static const u8 link_key[16] = {
		0xd4, 0x16, 0x3b, 0xd6, 0xe9, 0x1c, 0x69, 0x88,
		0x02, 0x52, 0x93, 0x29, 0x47, 0x85, 0xf1, 0x62,
	};
	static const u8 done[] = { 0x01, 0x00 };
	struct ruxc_auth *a = kunit_kzalloc(test, sizeof(*a), GFP_KERNEL);
	u8 *m = kunit_kzalloc(test, 1024, GFP_KERNEL);
	u8 body[RUXC_AUTH_CERT_LEN], key[16];
	struct ruxc_auth_msg out;
	u64 seed = 0x4b41545f73656564ULL;
	size_t len;
	int i;

	KUNIT_ASSERT_NOT_NULL(test, a);
	KUNIT_ASSERT_NOT_NULL(test, m);
	a->random = kat_random;
	a->random_ctx = &seed;
	a->test_priv = ruxc_auth_kat_priv;

	ruxc_auth_start(a, &out);
	kat_check(test, &out, 0);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 6, &out, key), 0);
	kat_check(test, &out, 1);
	len = kat_msg(m, 0x22, 0x02, NULL, 80);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key), 0);
	kat_check(test, &out, 2);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 6, &out, key), 0);
	kat_check(test, &out, 3);
	memset(body, 0, sizeof(body));
	for (i = 0; i < 32; i++)
		body[i] = 0x80 + i;
	len = kat_msg(m, 0x22, 0x22, body, RUXC_AUTH_HELLO_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key), 0);
	kat_check(test, &out, 4);
	memset(body, 0x5a, sizeof(body));
	len = kat_msg(m, 0x23, 0x23, body, RUXC_AUTH_CERT_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key), 0);
	kat_check(test, &out, 5);
	memset(body, 0, sizeof(body));
	memcpy(body, ruxc_auth_kat_client_pub, 64);
	len = kat_msg(m, 0x24, 0x24, body, RUXC_AUTH_PUBKEY_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key), 0);
	kat_check(test, &out, 6);
	KUNIT_EXPECT_MEMEQ(test, out.data + 10, ruxc_auth_kat_host_pub, 64);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 6, &out, key), 0);
	kat_check(test, &out, 7);
	KUNIT_EXPECT_MEMEQ(test, out.data + 10, host_fin, sizeof(host_fin));
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 6, &out, key), 0);
	kat_check(test, &out, 8);
	memset(body, 0, sizeof(body));
	memcpy(body, dev_fin, sizeof(dev_fin));
	len = kat_msg(m, 0x27, 0x27, body, RUXC_AUTH_FINISH_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key),
			RUXC_AUTH_COMPLETE);
	KUNIT_EXPECT_MEMEQ(test, key, link_key, sizeof(link_key));
	/* Windows' final AUTH `01 00`, without the GIP ACK option. */
	KUNIT_EXPECT_EQ(test, out.len, 2);
	KUNIT_EXPECT_MEMEQ(test, out.data, done, 2);
	KUNIT_EXPECT_FALSE(test, out.ack);
	KUNIT_EXPECT_EQ(test, a->state, RUXC_AUTH_DONE);
	KUNIT_EXPECT_TRUE(test, !memchr_inv(a->master, 0, sizeof(a->master)));
	/* A stray message after success does not undo it. */
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 6, &out, key),
			-EILSEQ);
	KUNIT_EXPECT_EQ(test, a->state, RUXC_AUTH_DONE);

	/* The same run with one bit of the device Finished flipped. */
	seed = 0x4b41545f73656564ULL;
	ruxc_auth_start(a, &out);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	len = kat_msg(m, 0x22, 0x02, NULL, 80);
	ruxc_auth_receive(a, m, len, &out, key);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	memset(body, 0, sizeof(body));
	for (i = 0; i < 32; i++)
		body[i] = 0x80 + i;
	len = kat_msg(m, 0x22, 0x22, body, RUXC_AUTH_HELLO_LEN);
	ruxc_auth_receive(a, m, len, &out, key);
	memset(body, 0x5a, sizeof(body));
	len = kat_msg(m, 0x23, 0x23, body, RUXC_AUTH_CERT_LEN);
	ruxc_auth_receive(a, m, len, &out, key);
	memset(body, 0, sizeof(body));
	memcpy(body, ruxc_auth_kat_client_pub, 64);
	len = kat_msg(m, 0x24, 0x24, body, RUXC_AUTH_PUBKEY_LEN);
	ruxc_auth_receive(a, m, len, &out, key);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	memset(body, 0, sizeof(body));
	memcpy(body, dev_fin, sizeof(dev_fin));
	body[0] ^= 1;
	len = kat_msg(m, 0x27, 0x27, body, RUXC_AUTH_FINISH_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key),
			-EKEYREJECTED);
	KUNIT_EXPECT_EQ(test, a->state, RUXC_AUTH_FAILED);
}

static void ruxc_auth_errors(struct kunit *test)
{
	static const u8 err_ack[] = { 0x00, 0xc1, 0x05, 0x01, 0, 0 };
	static const u8 bad_ack[] = { 0x00, 0xc1, 0x00, 0x09, 0, 0 };
	struct ruxc_auth *a = kunit_kzalloc(test, sizeof(*a), GFP_KERNEL);
	u8 *m = kunit_kzalloc(test, 1024, GFP_KERNEL);
	struct ruxc_auth_msg out;
	u8 key[16];
	size_t len;

	KUNIT_ASSERT_NOT_NULL(test, a);
	KUNIT_ASSERT_NOT_NULL(test, m);
	ruxc_auth_start(a, &out);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, err_ack, 6, &out, key),
			-EPROTO);
	ruxc_auth_start(a, &out);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, bad_ack, 6, &out, key),
			-ECONNREFUSED);
	ruxc_auth_start(a, &out);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 2, &out, key),
			-EBADMSG);
	/* Data before any request; a failed exchange stays failed. */
	ruxc_auth_start(a, &out);
	len = kat_msg(m, 0x24, 0x24, NULL, RUXC_AUTH_PUBKEY_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key),
			-EILSEQ);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, kat_ack, 6, &out, key),
			-EILSEQ);
	/* A version 1 controller. */
	ruxc_auth_start(a, &out);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	len = kat_msg(m, 0x02, 0x02, NULL, 80);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key),
			-EOPNOTSUPP);
	/* A short client hello, then an invalid public key. */
	ruxc_auth_start(a, &out);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	len = kat_msg(m, 0x22, 0x02, NULL, 80);
	ruxc_auth_receive(a, m, len, &out, key);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	len = kat_msg(m, 0x22, 0x22, NULL, RUXC_AUTH_HELLO_LEN - 1);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key),
			-EBADMSG);
	ruxc_auth_start(a, &out);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	len = kat_msg(m, 0x22, 0x02, NULL, 80);
	ruxc_auth_receive(a, m, len, &out, key);
	ruxc_auth_receive(a, kat_ack, 6, &out, key);
	len = kat_msg(m, 0x22, 0x22, NULL, RUXC_AUTH_HELLO_LEN);
	ruxc_auth_receive(a, m, len, &out, key);
	memset(m + 10, 2, RUXC_AUTH_CERT_LEN);
	len = kat_msg(m, 0x23, 0x23, m + 10, RUXC_AUTH_CERT_LEN);
	ruxc_auth_receive(a, m, len, &out, key);
	memset(m + 10, 0xff, RUXC_AUTH_PUBKEY_LEN);
	len = kat_msg(m, 0x24, 0x24, m + 10, RUXC_AUTH_PUBKEY_LEN);
	KUNIT_EXPECT_EQ(test, ruxc_auth_receive(a, m, len, &out, key),
			-EINVAL);
}

/* ---- GIP packets and chunks (ruxc_gip.c) ---- */

static int gip_encode_simple(u8 *out, u8 cmd, u8 seq, const u8 *p, size_t n)
{
	return ruxc_gip_encode(out, 16, cmd, RUXC_GIP_OPT_INTERNAL, seq, -1,
			       p, n);
}

static void ruxc_gip_host_packets(struct kunit *test)
{
	static const u8 identify[] = { 0x04, 0x20, 0x01, 0x00 };
	static const u8 power[] = { 0x05, 0x20, 0x02, 0x01, 0x00 };
	static const u8 led[] = { 0x0a, 0x20, 0x03, 0x03, 0x00, 0x01, 0x14 };
	static const u8 led_p[] = { 0x00, 0x01, 0x14 };
	static const u8 zero;
	u8 out[16];

	/* Windows' host packets after announce and identify (capture). */
	KUNIT_EXPECT_EQ(test, gip_encode_simple(out, 0x04, 1, NULL, 0), 4);
	KUNIT_EXPECT_MEMEQ(test, out, identify, sizeof(identify));
	KUNIT_EXPECT_EQ(test, gip_encode_simple(out, 0x05, 2, &zero, 1), 5);
	KUNIT_EXPECT_MEMEQ(test, out, power, sizeof(power));
	KUNIT_EXPECT_EQ(test, gip_encode_simple(out, 0x0a, 3, led_p, 3), 7);
	KUNIT_EXPECT_MEMEQ(test, out, led, sizeof(led));
	KUNIT_EXPECT_EQ(test, ruxc_gip_encode(out, 6, 0x0a, 0x20, 3, -1,
					      led_p, 3), -ENOSPC);
}

static void ruxc_gip_parse_bounds(struct kunit *test)
{
	static const u8 minimal[] = { 0x04, 0x20, 0x01, 0x00 };
	static const u8 trunc[] = { 0x20, 0x00, 0x01, 0x05, 1, 2 };
	static const u8 huge[] = { 0x20, 0, 0, 0xff, 0xff, 0xff, 0x0f };
	static const u8 endless[] = { 0x20, 0, 0, 0xff, 0xff, 0xff, 0xff, 0x0f };
	static const u8 big[] = { 0x20, 0, 0, 0x81, 0x12 };	/* 2305 */
	static const u8 audio[] = { 0x60, 0, 0, 0x81, 0x12 };
	struct ruxc_gip_hdr h;
	const u8 *p;

	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(minimal, 4, &h, &p), 4);
	KUNIT_EXPECT_EQ(test, h.cmd, 0x04);
	KUNIT_EXPECT_EQ(test, h.len, 0);
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(minimal, 3, &h, &p), -EBADMSG);
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(trunc, sizeof(trunc), &h, &p),
			-EBADMSG);
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(huge, sizeof(huge), &h, &p),
			-EMSGSIZE);
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(endless, sizeof(endless), &h, &p),
			-EOVERFLOW);
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(big, sizeof(big), &h, &p),
			-EMSGSIZE);
	/* Audio has a larger bound; then the payload is missing. */
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(audio, sizeof(audio), &h, &p),
			-EBADMSG);
}

/* A received chunk; checks that all bytes were used. */
static int gip_rx(struct kunit *test, struct ruxc_gip_rx *rx, const u8 *hdr,
		  size_t hl, const u8 *payload, size_t pl,
		  struct ruxc_gip_ack *ack)
{
	u8 frame[160];
	struct ruxc_gip_hdr h;
	const u8 *p;

	memcpy(frame, hdr, hl);
	memcpy(frame + hl, payload, pl);
	KUNIT_EXPECT_EQ(test, ruxc_gip_parse(frame, hl + pl, &h, &p),
			(int)(hl + pl));
	return ruxc_gip_rx_accept(rx, &h, p, ack);
}

/*
 * The Xbox One identify reply as captured: 275 bytes in 122-byte chunks,
 * with the acknowledgments Windows sent (payload synthetic).
 */
static void ruxc_gip_identify_capture(struct kunit *test)
{
	static const u8 h1[] = { 0x04, 0xf0, 0x02, 0x7a, 0x93, 0x02 };
	static const u8 h2[] = { 0x04, 0xb0, 0x02, 0xfa, 0x00, 0x7a };
	static const u8 h3[] = { 0x04, 0xb0, 0x02, 0x1f, 0xf4, 0x01 };
	static const u8 h4[] = { 0x04, 0xa0, 0x02, 0x00, 0x93, 0x02 };
	static const u8 acks[3][13] = {
		{ 1, 0x20, 2, 9, 0, 4, 0x20, 0x7a, 0, 0, 0, 0x99, 0 },
		{ 1, 0x20, 2, 9, 0, 4, 0x20, 0xf4, 0, 0, 0, 0x1f, 0 },
		{ 1, 0x20, 2, 9, 0, 4, 0x20, 0x13, 1, 0, 0, 0, 0 },
	};
	u8 *buf = kunit_kzalloc(test, 512, GFP_KERNEL);
	struct ruxc_gip_ack ack;
	struct ruxc_gip_rx rx;
	u8 data[275], out[16], other[sizeof(h2)];
	int i;

	KUNIT_ASSERT_NOT_NULL(test, buf);
	for (i = 0; i < sizeof(data); i++)
		data[i] = i * 7 + 3;
	ruxc_gip_rx_init(&rx, 0, buf, 512);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ruxc_gip_ack_encode(out, 16, &ack), 13);
	KUNIT_EXPECT_MEMEQ(test, out, acks[0], 13);
	/* Our acknowledgment was lost: the first chunk again. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ack.length, 122);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h2, 6, data + 122, 122, &ack),
			RUXC_GIP_RX_ACK);
	ruxc_gip_ack_encode(out, 16, &ack);
	KUNIT_EXPECT_MEMEQ(test, out, acks[1], 13);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h3, 6, data + 244, 31, &ack),
			RUXC_GIP_RX_ACK);
	ruxc_gip_ack_encode(out, 16, &ack);
	KUNIT_EXPECT_MEMEQ(test, out, acks[2], 13);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h4, 6, NULL, 0, &ack),
			RUXC_GIP_RX_COMPLETE);
	KUNIT_EXPECT_EQ(test, rx.len, 275);
	KUNIT_EXPECT_MEMEQ(test, buf, data, sizeof(data));
	KUNIT_EXPECT_FALSE(test, rx.active);

	/* Missing start, out of order, conflicting, too long. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h2, 6, data, 122, &ack),
			-ENODATA);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			RUXC_GIP_RX_ACK);
	/* Other bytes for a part that is there. */
	memcpy(other, h2, sizeof(other));
	other[5] = 1;
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, other, 6, data, 122, &ack),
			-ERANGE);
	KUNIT_EXPECT_FALSE(test, rx.active);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			RUXC_GIP_RX_ACK);
	/* Another first chunk replaces the unfinished transfer. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data + 1, 122, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ack.length, 122);
	KUNIT_EXPECT_MEMEQ(test, buf, data + 1, 122);
	/* A later chunk of another transfer conflicts and drops it. */
	memcpy(other, h2, sizeof(other));
	other[2]++;
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, other, 6, data + 122, 122, &ack),
			-EEXIST);
	KUNIT_EXPECT_FALSE(test, rx.active);
	ruxc_gip_rx_init(&rx, 0, buf, 200);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			-EMSGSIZE);
	/* Another client's chunk. */
	ruxc_gip_rx_init(&rx, 1, buf, 512);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			-EINVAL);
}

/*
 * The same reply with a chunk missing in the middle, as with a device that
 * goes on without waiting (xone, LucidSound LS35X).
 */
static void ruxc_gip_chunk_missing(struct kunit *test)
{
	static const u8 h1[] = { 0x04, 0xf0, 0x02, 0x7a, 0x93, 0x02 };
	static const u8 h2[] = { 0x04, 0xb0, 0x02, 0xfa, 0x00, 0x7a };
	static const u8 h3[] = { 0x04, 0xb0, 0x02, 0x1f, 0xf4, 0x01 };
	static const u8 h4[] = { 0x04, 0xa0, 0x02, 0x00, 0x93, 0x02 };
	static const u8 wrong[] = { 0x04, 0xa0, 0x02, 0x00, 0x90, 0x00 };
	u8 *buf = kunit_kzalloc(test, 512, GFP_KERNEL);
	struct ruxc_gip_ack ack;
	struct ruxc_gip_rx rx;
	u8 data[275];
	int i;

	KUNIT_ASSERT_NOT_NULL(test, buf);
	for (i = 0; i < sizeof(data); i++)
		data[i] = i * 7 + 3;
	ruxc_gip_rx_init(&rx, 0, buf, 512);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			RUXC_GIP_RX_ACK);
	/* The second one is missing: told once what came before it. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h3, 6, data + 244, 31, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ack.length, 122);
	KUNIT_EXPECT_EQ(test, ack.remaining, 153);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h3, 6, data + 244, 31, &ack),
			RUXC_GIP_RX_PENDING);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h1, 6, data, 122, &ack),
			RUXC_GIP_RX_PENDING);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h4, 6, NULL, 0, &ack),
			RUXC_GIP_RX_PENDING);
	/* It goes on from there. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h2, 6, data + 122, 122, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ack.length, 244);
	/* The last one is missing: the end comes too early. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h4, 6, NULL, 0, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ack.length, 244);
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, h3, 6, data + 244, 31, &ack),
			RUXC_GIP_RX_ACK);
	KUNIT_EXPECT_EQ(test, ack.remaining, 0);
	/* The offset of the end does not count. */
	KUNIT_EXPECT_EQ(test, gip_rx(test, &rx, wrong, 6, NULL, 0, &ack),
			RUXC_GIP_RX_COMPLETE);
	KUNIT_EXPECT_EQ(test, rx.len, 275);
	KUNIT_EXPECT_MEMEQ(test, buf, data, sizeof(data));
}

/* A transfer that stands still is acknowledged again, five times at most. */
static void ruxc_gip_chunk_stands(struct kunit *test)
{
	static const u8 h1[] = { 0x04, 0xf0, 0x02, 0x7a, 0x93, 0x02 };
	static const u8 h2[] = { 0x04, 0xb0, 0x02, 0xfa, 0x00, 0x7a };
	struct ruxc_gip_ack ack = { };
	struct ruxc_gip_rx rx;
	u8 data[244] = { };
	u64 wait;
	int i;

	ruxc_gip_rx_init(&rx, 0, NULL, 512);
	KUNIT_EXPECT_FALSE(test, ruxc_gip_rx_again(&rx, &ack, &wait));
	KUNIT_EXPECT_EQ(test, wait, 0);
	gip_rx(test, &rx, h1, 6, data, 122, &ack);
	/* Not yet. */
	KUNIT_EXPECT_FALSE(test, ruxc_gip_rx_again(&rx, &ack, &wait));
	KUNIT_EXPECT_GT(test, wait, 0);
	KUNIT_EXPECT_LE(test, wait, RUXC_GIP_CHUNK_MS);
	for (i = 0; i < 3; i++) {
		rx.said -= msecs_to_jiffies(RUXC_GIP_CHUNK_MS) + 1;
		ack.length = 0;
		KUNIT_EXPECT_TRUE(test, ruxc_gip_rx_again(&rx, &ack, &wait));
		KUNIT_EXPECT_EQ(test, ack.length, 122);
		KUNIT_EXPECT_EQ(test, ack.remaining, 153);
		KUNIT_EXPECT_EQ(test, wait, RUXC_GIP_CHUNK_MS);
	}
	/* The next chunk starts the count again. */
	gip_rx(test, &rx, h2, 6, data + 122, 122, &ack);
	for (i = 0; i < 5; i++) {
		rx.said -= msecs_to_jiffies(RUXC_GIP_CHUNK_MS) + 1;
		KUNIT_EXPECT_TRUE(test, ruxc_gip_rx_again(&rx, &ack, &wait));
		KUNIT_EXPECT_EQ(test, ack.length, 244);
	}
	KUNIT_EXPECT_EQ(test, wait, 0);
	rx.said -= msecs_to_jiffies(RUXC_GIP_CHUNK_MS) + 1;
	KUNIT_EXPECT_FALSE(test, ruxc_gip_rx_again(&rx, &ack, &wait));
	KUNIT_EXPECT_TRUE(test, rx.active);
}

/* The host's 82-byte AUTH message as Windows sent it (AUTH seq 7). */
static void ruxc_gip_auth_chunks_capture(struct kunit *test)
{
	static const u8 c1[] = { 0x06, 0xf0, 0x07, 0xba, 0x00, 0x52 };
	static const u8 c2[] = { 0x06, 0xb0, 0x07, 0x98, 0x00, 0x3a };
	static const u8 c3[] = { 0x06, 0xa0, 0x07, 0x80, 0x00, 0x52 };
	static const u8 a1[] = { 1, 0x20, 7, 9, 0, 6, 0x20, 0x3a, 0, 0, 0, 0x18, 0 };
	static const u8 a2[] = { 1, 0x20, 7, 9, 0, 6, 0x20, 0x52, 0, 0, 0, 0, 0 };
	struct ruxc_gip_tx *tx = kunit_kzalloc(test, sizeof(*tx), GFP_KERNEL);
	struct ruxc_gip_ack ack;
	struct ruxc_gip_hdr h;
	u8 data[82], out[80];
	const u8 *p;
	int i, n;

	KUNIT_ASSERT_NOT_NULL(test, tx);
	for (i = 0; i < sizeof(data); i++)
		data[i] = i;
	KUNIT_ASSERT_EQ(test, ruxc_gip_tx_init(tx, 0x06, 0x20, 7, data, 82,
					       RUXC_GIP_SEND_CHUNK, false), 0);
	n = ruxc_gip_tx_next(tx, out, sizeof(out));
	KUNIT_EXPECT_EQ(test, n, 64);
	KUNIT_EXPECT_MEMEQ(test, out, c1, 6);
	KUNIT_EXPECT_MEMEQ(test, out + 6, data, 58);
	KUNIT_EXPECT_EQ(test, ruxc_gip_tx_next(tx, out, sizeof(out)), 0);
	ruxc_gip_parse(a1, sizeof(a1), &h, &p);
	KUNIT_ASSERT_EQ(test, ruxc_gip_ack_parse(&h, p, &ack), 0);
	KUNIT_EXPECT_EQ(test, ruxc_gip_tx_ack(tx, &ack), 0);
	n = ruxc_gip_tx_next(tx, out, sizeof(out));
	KUNIT_EXPECT_EQ(test, n, 30);
	KUNIT_EXPECT_MEMEQ(test, out, c2, 6);
	KUNIT_EXPECT_MEMEQ(test, out + 6, data + 58, 24);
	ruxc_gip_parse(a2, sizeof(a2), &h, &p);
	ruxc_gip_ack_parse(&h, p, &ack);
	KUNIT_EXPECT_EQ(test, ruxc_gip_tx_ack(tx, &ack), 0);
	n = ruxc_gip_tx_next(tx, out, sizeof(out));
	KUNIT_EXPECT_EQ(test, n, 6);
	KUNIT_EXPECT_MEMEQ(test, out, c3, 6);
	KUNIT_EXPECT_FALSE(test, tx->active);
	KUNIT_EXPECT_TRUE(test, !memchr_inv(tx->data, 0, sizeof(data)));

	/* An acknowledgment without progress resends, three times at most. */
	ruxc_gip_tx_init(tx, 0x06, 0x20, 7, data, 82, RUXC_GIP_SEND_CHUNK,
			 false);
	ack.length = 0;
	ack.remaining = 82;
	for (i = 0; i < 3; i++) {
		KUNIT_EXPECT_GT(test, ruxc_gip_tx_next(tx, out, sizeof(out)), 0);
		KUNIT_EXPECT_EQ(test, ruxc_gip_tx_ack(tx, &ack), 0);
	}
	KUNIT_EXPECT_GT(test, ruxc_gip_tx_next(tx, out, sizeof(out)), 0);
	KUNIT_EXPECT_EQ(test, ruxc_gip_tx_ack(tx, &ack), -ETIMEDOUT);
	KUNIT_EXPECT_FALSE(test, tx->active);
	/* Wrong remaining count. */
	ruxc_gip_tx_init(tx, 0x06, 0x20, 7, data, 82, RUXC_GIP_SEND_CHUNK,
			 false);
	ruxc_gip_tx_next(tx, out, sizeof(out));
	ack.length = 58;
	ack.remaining = 0;
	KUNIT_EXPECT_EQ(test, ruxc_gip_tx_ack(tx, &ack), -EINVAL);
}

/* ---- host side against the simulated controller ---- */

struct gip_link_test {
	struct ruxc_gip_client *c;
	struct ruxc_gip_sim *sim;
	u8 queue[64][160];
	u16 qlen[64];
	int qhead, qcount;
	u8 sent[96][72];
	u8 sent_len[96];
	int nsent;
	u8 key[16];
	int keys;
	int fail_from;		/* sends from this index fail (0 = never) */
	int lose_ack;		/* this acknowledgment is lost (0 = none) */
	u8 fail_cmd;		/* sends of this command fail (0 = none) */
	bool clear;		/* frames are fed as not protected */
	u64 now;		/* of the headset steps, ms */
	bool no_room;		/* for another headset */
	struct ruxc_hs_volume level;	/* last one the driver was told */
	int readies, inputs, refused, statuses;
	int controls;		/* times the driver was told of any, */
	struct ruxc_controls k;	/* and the last ones */
	struct ruxc_gp_state st;
	struct ruxc_gp_battery battery;
	u8 serial[RUXC_GIP_SERIAL_MAX];
	size_t serial_len;
	int serials;
	int plugs, unplugs;
	u8 plug_id;		/* GIP client id of the last of either */
	struct ruxc_gip_id plug_dev;
	enum ruxc_gp_class plug_class;
	u8 plug_data[4];	/* start of its identify reply */
	size_t plug_len;
	bool want;		/* the driver wants accessories started, */
	enum ruxc_gip_start start;		/* and answers this then */
	u8 later_id;		/* this one has to wait (0 = none) */
	/*
	 * (S)tart, (X) stopped, (H)ID, (V)irtual key; headset (O)n, of(F),
	 * vo(L)ume, (M)icrophone.
	 */
	char heard[16];
	u8 typed[4];		/* start of the last payload */
	struct ruxc_gp_hid hid;		/* of the last one plugged in */
	u8 hid_descriptor[64];
};

static bool gip_test_accessory(void *ctx, u8 id,
			       const struct ruxc_gip_id *dev,
			       const u8 *identify, size_t len)
{
	struct gip_link_test *t = ctx;

	t->plugs++;
	t->plug_id = id;
	t->plug_dev = *dev;
	t->plug_class = ruxc_gp_class(identify, len);
	t->plug_len = len;
	memcpy(t->plug_data, identify, min(len, sizeof(t->plug_data)));
	memset(&t->hid, 0, sizeof(t->hid));
	if (!ruxc_gp_hid(identify, len, &t->hid))
		memcpy(t->hid_descriptor, t->hid.descriptor,
		       min(t->hid.len, sizeof(t->hid_descriptor)));
	return t->want;
}

static void gip_test_hear(struct gip_link_test *t, u8 id, char what)
{
	size_t n = strlen(t->heard);

	t->plug_id = id;
	if (n < sizeof(t->heard) - 1)
		t->heard[n] = what;
}

static enum ruxc_gip_start gip_test_accessory_start(void *ctx, u8 id)
{
	struct gip_link_test *t = ctx;

	gip_test_hear(t, id, 'S');
	return id == t->later_id ? RUXC_GIP_START_LATER : t->start;
}

static void gip_test_accessory_stopped(void *ctx, u8 id)
{
	gip_test_hear(ctx, id, 'X');
}

static void gip_test_accessory_input(void *ctx, u8 id, u8 cmd, const u8 *data,
				     size_t len)
{
	struct gip_link_test *t = ctx;

	gip_test_hear(t, id, cmd == RUXC_GIP_HID_REPORT ? 'H' :
		      cmd == RUXC_GP_CMD_VIRTUAL_KEY ? 'V' : '?');
	memset(t->typed, 0, sizeof(t->typed));
	memcpy(t->typed, data, min(len, sizeof(t->typed)));
}

static bool gip_test_headset_room(void *ctx, unsigned int channels)
{
	struct gip_link_test *t = ctx;

	return !t->no_room;
}

static void gip_test_headset_on(void *ctx, const struct ruxc_headset *h)
{
	gip_test_hear(ctx, h->id, 'O');
}

static void gip_test_headset_off(void *ctx)
{
	gip_test_hear(ctx, 0, 'F');
}

static void gip_test_headset_volume(void *ctx, const struct ruxc_hs_volume *v)
{
	struct gip_link_test *t = ctx;

	gip_test_hear(t, 0, 'L');
	t->level = *v;
}

static void gip_test_headset_samples(void *ctx, const u8 *data, size_t len)
{
	struct gip_link_test *t = ctx;

	gip_test_hear(t, 0, 'M');
	memcpy(t->typed, data, min(len, sizeof(t->typed)));
}

static void gip_test_accessory_gone(void *ctx, u8 id)
{
	struct gip_link_test *t = ctx;

	t->unplugs++;
	t->plug_id = id;
}

static void gip_test_serial(void *ctx, const u8 *serial, size_t len)
{
	struct gip_link_test *t = ctx;

	t->serials++;
	t->serial_len = min(len, sizeof(t->serial));
	memcpy(t->serial, serial, t->serial_len);
}

static void gip_test_ready(void *ctx)
{
	struct gip_link_test *t = ctx;

	t->readies++;
}

static void gip_test_controls(void *ctx, const struct ruxc_controls *k)
{
	struct gip_link_test *t = ctx;

	/* A new input device. */
	t->controls++;
	t->k = *k;
	memset(&t->st, 0, sizeof(t->st));
}

static void gip_test_input(void *ctx, u8 cmd, const u8 *data, size_t len)
{
	struct gip_link_test *t = ctx;
	int err;

	if (cmd == RUXC_GP_CMD_INPUT && t->controls)
		err = ruxc_controls_input(&t->k, &t->st, data, len);
	else if (cmd == RUXC_GP_CMD_INPUT)
		err = ruxc_gp_input(&t->c->feat, &t->st, data, len);
	else if (cmd == RUXC_GP_CMD_RAW_REPORT)
		err = ruxc_gp_raw_report(&t->c->feat, &t->st, data, len);
	else
		err = ruxc_gp_virtual_key(&t->st, data, len);
	if (err)
		t->refused++;
	else
		t->inputs++;
}

static void gip_test_status(void *ctx, const u8 *data, size_t len)
{
	struct gip_link_test *t = ctx;

	if (ruxc_gp_battery(&t->battery, data, len))
		t->refused++;
	else
		t->statuses++;
}

static int gip_test_send(void *ctx, const u8 *gip, size_t len)
{
	struct gip_link_test *t = ctx;

	if (t->fail_from && t->nsent + 1 >= t->fail_from)
		return -EIO;
	if (t->fail_cmd && gip[0] == t->fail_cmd)
		return -EIO;
	if (t->nsent < ARRAY_SIZE(t->sent) && len <= sizeof(t->sent[0])) {
		memcpy(t->sent[t->nsent], gip, len);
		t->sent_len[t->nsent] = len;
	}
	t->nsent++;
	if (gip[0] == RUXC_GIP_ACK && t->lose_ack && !--t->lose_ack)
		return 0;
	if (t->sim)
		ruxc_gip_sim_host(t->sim, gip, len);
	return 0;
}

static int gip_test_key(void *ctx, const u8 *key)
{
	struct gip_link_test *t = ctx;

	memcpy(t->key, key, 16);
	t->keys++;
	return 0;
}

static void gip_test_emit(void *ctx, const u8 *gip, size_t len)
{
	struct gip_link_test *t = ctx;
	int i = (t->qhead + t->qcount) % ARRAY_SIZE(t->queue);

	if (t->qcount == ARRAY_SIZE(t->queue) || len > sizeof(t->queue[0]))
		return;
	memcpy(t->queue[i], gip, len);
	t->qlen[i] = len;
	t->qcount++;
}

/* As if @ms passed since the last identify requests. */
static void gip_test_later(struct gip_link_test *t, unsigned int ms)
{
	int i;

	t->c->t_identify -= msecs_to_jiffies(ms) + 1;
	for (i = 0; i < RUXC_GIP_ACCESSORIES; i++)
		t->c->accessories[i].t_identify -= msecs_to_jiffies(ms) + 1;
}

/* A frame from the controller; time passes before each announce. */
static void gip_test_deliver(struct gip_link_test *t, const u8 *frame,
			     size_t len, bool protected)
{
	if (len && frame[0] == RUXC_GIP_ANNOUNCE)
		gip_test_later(t, RUXC_GIP_ANNOUNCE_MS);
	ruxc_gip_receive(t->c, frame, len, protected);
}

/* Deliver what the simulated controller sent, until it is quiet. */
static void gip_test_run(struct gip_link_test *t)
{
	int i, guard = 0;

	while (t->qcount && guard++ < 1000) {
		i = t->qhead;
		t->qhead = (t->qhead + 1) % ARRAY_SIZE(t->queue);
		t->qcount--;
		gip_test_deliver(t, t->queue[i], t->qlen[i], true);
	}
}

/* Also when an assertion ends the test. */
static void gip_test_free(void *ctx)
{
	struct gip_link_test *t = ctx;

	ruxc_gip_client_wipe(t->c);
	if (t->sim)
		ruxc_gip_sim_free(t->sim);
}

static const struct ruxc_gip_transport_ops gip_test_transport = {
	.send = gip_test_send,
	.install_key = gip_test_key,
	.headset_room = gip_test_headset_room,
};

static const struct ruxc_gip_events gip_test_events = {
	.ready = gip_test_ready,
	.controls = gip_test_controls,
	.input = gip_test_input,
	.status = gip_test_status,
	.serial = gip_test_serial,
	.accessory = gip_test_accessory,
	.accessory_gone = gip_test_accessory_gone,
	.accessory_start = gip_test_accessory_start,
	.accessory_stopped = gip_test_accessory_stopped,
	.accessory_input = gip_test_accessory_input,
	.headset_on = gip_test_headset_on,
	.headset_off = gip_test_headset_off,
	.headset_volume = gip_test_headset_volume,
	.headset_samples = gip_test_headset_samples,
};

static struct gip_link_test *gip_test_new_leave(struct kunit *test, bool sim,
						enum ruxc_sim_leave leave)
{
	struct gip_link_test *t = kunit_kzalloc(test, sizeof(*t), GFP_KERNEL);
	struct ruxc_gip_link link = {
		.transport = &gip_test_transport,
		.events = &gip_test_events,
		.id = 1,
	};

	KUNIT_ASSERT_NOT_NULL(test, t);
	t->c = kunit_kzalloc(test, sizeof(*t->c), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, t->c);
	link.port = t;
	link.ctx = t;
	ruxc_gip_client_init(t->c, &link);
	if (sim) {
		t->sim = kunit_kzalloc(test, sizeof(*t->sim), GFP_KERNEL);
		KUNIT_ASSERT_NOT_NULL(test, t->sim);
		KUNIT_ASSERT_EQ(test, ruxc_gip_sim_init(t->sim, gip_test_emit,
							t, leave), 0);
	}
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, gip_test_free, t),
			0);
	return t;
}

static int gip_test_rumble(struct gip_link_test *t, u8 left, u8 right)
{
	const struct ruxc_gp_motors m = { .left = left, .right = right };

	return ruxc_gip_send_rumble(t->c, &m);
}

static struct gip_link_test *gip_test_new(struct kunit *test, bool sim)
{
	return gip_test_new_leave(test, sim, RUXC_SIM_LEAVE_AT_STOP);
}

static void ruxc_gip_handshake(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);
	int i, auth = 0;
	u8 expect = 1;

	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
	KUNIT_EXPECT_TRUE(test, t->sim->done);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->keys, 1);
	KUNIT_EXPECT_MEMEQ(test, t->key, t->sim->key, 16);
	KUNIT_EXPECT_EQ(test, t->c->vendor, 0x045e);
	KUNIT_EXPECT_EQ(test, t->c->product, 0x0b12);
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 1);
	KUNIT_EXPECT_EQ(test, t->c->chunk_errors, 0);
	KUNIT_EXPECT_EQ(test, t->c->bad_frames, 0);

	/* Identify request, then POWER and LED as in the capture. */
	KUNIT_EXPECT_EQ(test, t->sent[0][0], 0x04);
	/*
	 * AUTH packets (not GIP ACKs): their own sequence 1, 2, ... as
	 * Windows; the 82-byte key in two chunks and a completion on one
	 * sequence; the last one `01 00` without the ACK option.
	 */
	for (i = 0; i < t->nsent && i < ARRAY_SIZE(t->sent); i++) {
		if (t->sent[i][0] != 0x06)
			continue;
		auth++;
		if (t->sent[i][1] & RUXC_GIP_OPT_CHUNK) {
			if (t->sent[i][1] & RUXC_GIP_OPT_START)
				KUNIT_EXPECT_EQ(test, t->sent[i][2], expect++);
			continue;
		}
		KUNIT_EXPECT_EQ(test, t->sent[i][2], expect++);
	}
	KUNIT_EXPECT_EQ(test, expect, 11);
	KUNIT_EXPECT_EQ(test, auth, 12);
	for (i = t->nsent - 1; i >= 0 && t->sent[i][0] != 0x06; i--)
		;
	KUNIT_ASSERT_GE(test, i, 0);
	KUNIT_EXPECT_EQ(test, t->sent[i][1], RUXC_GIP_OPT_INTERNAL);
	KUNIT_EXPECT_EQ(test, t->sent[i][4], 0x01);

	/* The identify reply named a gamepad with Share and counters. */
	KUNIT_EXPECT_TRUE(test, t->c->gamepad);
	KUNIT_EXPECT_TRUE(test, t->c->feat.share);
	KUNIT_EXPECT_TRUE(test, t->c->feat.dli);
	KUNIT_EXPECT_EQ(test, t->readies, 1);
	/* The battery was reported before authentication. */
	KUNIT_EXPECT_EQ(test, t->statuses, 1);
	KUNIT_EXPECT_EQ(test, t->battery.status,
			POWER_SUPPLY_STATUS_DISCHARGING);
	KUNIT_EXPECT_EQ(test, t->battery.level,
			POWER_SUPPLY_CAPACITY_LEVEL_HIGH);

	/* Traffic afterwards: input goes up, keep-alive changes nothing. */
	ruxc_gip_sim_traffic(t->sim, 3);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->input_reports, 3);
	KUNIT_EXPECT_EQ(test, t->inputs, 3);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->keys, 1);

	/*
	 * A new announce after the key install: ignored (the receiver keeps
	 * the key), no identify request, no second key.
	 */
	i = t->nsent;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->keys, 1);
	KUNIT_EXPECT_EQ(test, t->nsent, i);
	KUNIT_EXPECT_EQ(test, t->c->announces_ignored, 1);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_authenticated(t->c));

	/*
	 * The first rumble that moves a motor brings the simulated pad's
	 * input script: eight reports, the Guide key down and up, and a
	 * STATUS with another battery, which starts nothing.
	 */
	t->inputs = 0;
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
	KUNIT_EXPECT_EQ(test, t->sim->rumbles, 1);
	KUNIT_EXPECT_TRUE(test, t->sim->script_sent);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->inputs, 10);
	KUNIT_EXPECT_EQ(test, t->refused, 0);
	KUNIT_EXPECT_EQ(test, t->statuses, 2);
	KUNIT_EXPECT_EQ(test, t->battery.status, POWER_SUPPLY_STATUS_CHARGING);
	KUNIT_EXPECT_EQ(test, t->battery.level,
			POWER_SUPPLY_CAPACITY_LEVEL_NORMAL);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->keys, 1);
	KUNIT_EXPECT_EQ(test, t->st.keys, 0);
	KUNIT_EXPECT_EQ(test, t->st.abs[2], -1);	/* ABS_Y at rest */
	KUNIT_EXPECT_FALSE(test, t->sim->leaving);
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 0, 0), 0);
	KUNIT_EXPECT_EQ(test, t->sim->rumble.left, 0);
	KUNIT_EXPECT_TRUE(test, t->sim->leaving);
}

/* A resent first chunk does not keep a stuck identify transfer alive. */
static void ruxc_gip_identify_stall(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	static const u8 start[] = { 0x04, 0xf0, 0x02, 0x02, 0x10, 1, 2 };
	u8 a[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x20, 0x05, 28 };
	int sent;

	gip_test_deliver(t, a, sizeof(a), true);
	gip_test_deliver(t, start, sizeof(start), true);
	sent = t->nsent;
	/* The transfer moved since the last announce: wait. */
	gip_test_deliver(t, a, sizeof(a), true);
	KUNIT_EXPECT_EQ(test, t->nsent, sent);
	KUNIT_EXPECT_TRUE(test, t->c->rx.active);
	/* Only the same chunk again (acknowledged): identify once more. */
	gip_test_deliver(t, start, sizeof(start), true);
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 1);
	gip_test_deliver(t, a, sizeof(a), true);
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 2);
	KUNIT_EXPECT_FALSE(test, t->c->rx.active);
}

/* A second announce at once asks for nothing (xone, LucidSound LS35X). */
static void ruxc_gip_announce_twice(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	u8 a[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x20, 0x05, 28 };

	ruxc_gip_receive(t->c, a, sizeof(a), false);
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->nsent, 1);
	/* The request may have been lost. */
	gip_test_later(t, RUXC_GIP_ANNOUNCE_MS);
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->nsent, 2);
	/* The same once it identified itself: not started over. */
	t->c->stage = RUXC_GIP_POWERED;
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_POWERED);
	gip_test_later(t, RUXC_GIP_ANNOUNCE_MS);
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFY_REQUESTED);
	KUNIT_EXPECT_EQ(test, t->nsent, 3);
	/* A request that was not sent does not count. */
	gip_test_later(t, RUXC_GIP_ANNOUNCE_MS);
	t->fail_cmd = RUXC_GIP_IDENTIFY;
	t->c->stage = RUXC_GIP_POWERED;
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	t->fail_cmd = 0;
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->nsent, 4);

	/* An accessory: the same one, not another one in its place. */
	a[1] |= 1;
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->nsent, 5);
	a[4 + 10]++;
	ruxc_gip_receive(t->c, a, sizeof(a), false);
	KUNIT_EXPECT_EQ(test, t->nsent, 6);
}

/* One of our acknowledgments is lost: the same exchange still ends. */
static void ruxc_gip_handshake_loses(struct kunit *test)
{
	struct gip_link_test *t;
	int lost, i;

	for (lost = 0; lost < 12; lost++) {
		t = gip_test_new(test, true);
		t->lose_ack = lost + 1;
		ruxc_gip_sim_start(t->sim);
		gip_test_run(t);
		for (i = 0; i < 3 && !ruxc_gip_authenticated(t->c); i++) {
			KUNIT_EXPECT_TRUE(test, ruxc_gip_receiving(t->c));
			t->c->rx.said -= msecs_to_jiffies(RUXC_GIP_CHUNK_MS) + 1;
			ruxc_gip_chunk_step(t->c);
			gip_test_run(t);
		}
		KUNIT_EXPECT_TRUE_MSG(test, ruxc_gip_authenticated(t->c),
				      "without acknowledgment %d", lost);
		KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 1);
		if (!t->lose_ack)
			continue;
		/* More than there are. */
		KUNIT_EXPECT_GT(test, lost, 3);
		break;
	}
}

/* Before the key install a new announce still starts over. */
static void ruxc_gip_announce_before_key(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	u8 a[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x20, 0x05, 28 };
	u8 input[4 + 14] = { 0x20, 0x00, 0x06, 14 };

	put_unaligned_le16(0x045e, a + 4 + 8);
	put_unaligned_le16(0x0b12, a + 4 + 10);
	gip_test_deliver(t, a, sizeof(a), true);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFY_REQUESTED);
	t->c->stage = RUXC_GIP_AUTHENTICATING;
	gip_test_deliver(t, a, sizeof(a), true);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFY_REQUESTED);
	KUNIT_EXPECT_EQ(test, t->c->announces_ignored, 0);
	KUNIT_EXPECT_EQ(test, t->nsent, 2);	/* two identify requests */

	/* Input before authentication is dropped; no rumble either. */
	gip_test_deliver(t, input, sizeof(input), true);
	KUNIT_EXPECT_EQ(test, t->inputs, 0);
	KUNIT_EXPECT_EQ(test, t->c->early_input, 1);
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 1, 1), -EAGAIN);
	KUNIT_EXPECT_EQ(test, t->nsent, 2);
}

static void gip_test_feed(struct gip_link_test *t, const u8 *f, size_t n)
{
	gip_test_deliver(t, f, n, !t->clear);
}

static void gip_test_keepalive(struct gip_link_test *t)
{
	static const u8 keepalive[] = { 0x1f, 0x20, 1, 1, 6 };

	gip_test_deliver(t, keepalive, sizeof(keepalive), true);
}

static void ruxc_gip_host_rules(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	static const u8 identify[] = { 0x04, 0x20, 0x01, 0x02, 0xaa, 0xbb };
	static const u8 status[] = { 0x03, 0x20, 0x02, 0x04, 0x86, 0, 0, 0 };
	static const u8 keepalive[] = { 0x1f, 0x30, 0x03, 0x01, 0x06 };
	static const u8 auth_start[] = { 0x06, 0xf0, 0x01, 0x02, 0x10, 1, 2 };
	static const u8 auth_next[] = { 0x06, 0xb0, 0x01, 0x02, 0x02, 3, 4 };
	static const u8 accessory[] = { 0x0b, 0x31, 0x04, 0x01, 0x00 };
	u8 announce[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x00, 0x01, 28 };
	u8 six[6 * 5];
	int i, sent;

	put_unaligned_le16(0x045e, announce + 4 + 8);
	put_unaligned_le16(0x02ea, announce + 4 + 10);

	/* Without the internal bit, or short: ignored. */
	gip_test_feed(t, announce, sizeof(announce));
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_NEW);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	announce[1] = 0x20;
	announce[3] = 20;
	gip_test_feed(t, announce, 24);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_NEW);
	announce[3] = 28;
	gip_test_feed(t, announce, sizeof(announce));
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFY_REQUESTED);
	KUNIT_EXPECT_EQ(test, t->c->product, 0x02ea);

	/* A failed POWER/LED send is retried at STATUS. */
	t->fail_from = t->nsent + 1;
	gip_test_feed(t, identify, sizeof(identify));
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFIED);
	KUNIT_EXPECT_TRUE(test, t->c->setup_pending);
	t->fail_from = 0;
	gip_test_feed(t, status, sizeof(status));
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTHENTICATING);
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 1);

	/* Accessory packets: acknowledged only. */
	sent = t->nsent;
	gip_test_feed(t, accessory, sizeof(accessory));
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 1);
	KUNIT_EXPECT_EQ(test, t->sent[sent][0], 0x01);
	KUNIT_EXPECT_EQ(test, t->sent[sent][1], 0x21);

	/*
	 * No progress between two keep-alives: restart, which drops a
	 * partial AUTH transfer; after three attempts it gives up.
	 */
	gip_test_feed(t, auth_start, sizeof(auth_start));
	KUNIT_EXPECT_TRUE(test, t->c->rx.active);
	gip_test_feed(t, keepalive, sizeof(keepalive));
	/* A new chunk is progress, the same one again is not. */
	gip_test_feed(t, auth_next, sizeof(auth_next));
	gip_test_feed(t, keepalive, sizeof(keepalive));
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 1);
	gip_test_feed(t, auth_next, sizeof(auth_next));
	gip_test_feed(t, keepalive, sizeof(keepalive));
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 2);
	KUNIT_EXPECT_FALSE(test, t->c->rx.active);
	gip_test_feed(t, keepalive, sizeof(keepalive));
	gip_test_feed(t, keepalive, sizeof(keepalive));
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 3);
	gip_test_feed(t, keepalive, sizeof(keepalive));
	gip_test_feed(t, keepalive, sizeof(keepalive));
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 3);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
	KUNIT_EXPECT_TRUE(test, t->c->auth_given_up);
	sent = t->nsent;
	gip_test_feed(t, keepalive, sizeof(keepalive));
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 1);	/* its ACK only */

	/* At most five packets per frame. */
	for (i = 0; i < 6; i++)
		memcpy(six + 5 * i, keepalive, 5);
	sent = t->c->packets;
	gip_test_feed(t, six, sizeof(six));
	KUNIT_EXPECT_EQ(test, t->c->packets, sent + 5);
	KUNIT_EXPECT_EQ(test, t->c->bad_frames, 2);	/* + the short announce */
}

/* ---- gamepad reports and rumble (ruxc_gamepad.c), shared fixtures ---- */

struct fx_model {
	const char *prefix;
	struct ruxc_gp_features f;
};

/* The "param features" line of each model in input.txt. */
static const struct fx_model fx_models[] = {
	{ "input.xbox-one.", { .dli = true } },
	{ "input.series-s.", { .share = true, .dli = true } },
	{ "input.elite2-raw.", { .paddles = RUXC_GP_PADDLES_ELITE2_RAW } },
	{ "input.elite2-early5.", { .paddles = RUXC_GP_PADDLES_ELITE2_5 } },
	{ "input.elite2-old.", { .paddles = RUXC_GP_PADDLES_ELITE2_OLD } },
};

struct fx_event {
	u16 type, code;
	s32 value;
};

/* Every control that is not 0, sorted by type and code, as the fixtures. */
static int gp_events(const struct ruxc_gp_features *f,
		     const struct ruxc_gp_state *st, struct fx_event *ev)
{
	struct fx_event tmp;
	int i, j, n = 0;

	for (i = 0; i < RUXC_GP_KEYS; i++)
		if (ruxc_gp_has_key(f, i) && (st->keys & BIT(i)))
			ev[n++] = (struct fx_event){ EV_KEY, ruxc_gp_keys[i], 1 };
	for (i = 0; i < RUXC_GP_AXES; i++)
		if (ruxc_gp_has_axis(f, i) && st->abs[i])
			ev[n++] = (struct fx_event){ EV_ABS,
				ruxc_gp_axes[i].code, st->abs[i] };
	for (i = 1; i < n; i++)
		for (j = i; j > 0 && (ev[j - 1].type > ev[j].type ||
				      (ev[j - 1].type == ev[j].type &&
				       ev[j - 1].code > ev[j].code)); j--) {
			tmp = ev[j];
			ev[j] = ev[j - 1];
			ev[j - 1] = tmp;
		}
	return n;
}

static void ruxc_gp_fixtures_input(struct kunit *test)
{
	struct fx_event got[RUXC_GP_KEYS + RUXC_GP_AXES];
	const struct ruxc_gp_features *f;
	struct ruxc_gp_state st;
	struct ruxc_gip_hdr h;
	const u8 *p;
	int i, k, m, n, ran = 0;

	for (i = 0; i < ARRAY_SIZE(fx_cases); i++) {
		const struct fx_case *c = fx_cases[i];

		if (strncmp(c->id, "input.", 6))
			continue;
		f = NULL;
		for (m = 0; m < ARRAY_SIZE(fx_models); m++)
			if (!strncmp(c->id, fx_models[m].prefix,
				     strlen(fx_models[m].prefix)))
				f = &fx_models[m].f;
		KUNIT_ASSERT_NOT_NULL_MSG(test, f, "%s: unknown model", c->id);
		KUNIT_ASSERT_EQ(test, c->steps[0].op, FX_DEVICE);
		KUNIT_ASSERT_GT(test, ruxc_gip_parse(c->steps[0].data,
						     c->steps[0].len, &h, &p),
				0);
		memset(&st, 0, sizeof(st));
		if (h.cmd == RUXC_GP_CMD_INPUT)
			KUNIT_EXPECT_EQ(test, ruxc_gp_input(f, &st, p, h.len), 0);
		else if (h.cmd == RUXC_GP_CMD_RAW_REPORT)
			KUNIT_EXPECT_EQ(test, ruxc_gp_raw_report(f, &st, p, h.len), 0);
		else
			KUNIT_EXPECT_EQ(test, ruxc_gp_virtual_key(&st, p, h.len), 0);
		n = gp_events(f, &st, got);
		KUNIT_EXPECT_EQ_MSG(test, n, (int)c->n_steps - 1, "%s", c->id);
		for (k = 1; k < c->n_steps && k - 1 < n; k++) {
			KUNIT_EXPECT_EQ_MSG(test, c->steps[k].op, FX_EVENT, "%s", c->id);
			KUNIT_EXPECT_EQ_MSG(test, got[k - 1].type, c->steps[k].a,
					    "%s", c->id);
			KUNIT_EXPECT_EQ_MSG(test, got[k - 1].code, c->steps[k].b,
					    "%s", c->id);
			KUNIT_EXPECT_EQ_MSG(test, got[k - 1].value,
					    c->steps[k].value, "%s", c->id);
		}
		ran++;
	}
	KUNIT_EXPECT_EQ(test, ran, 25);
}

/* rumble.txt params: gain and up to two effects played at once. */
static const struct {
	const char *id;
	u16 gain;
	u16 strong[2], weak[2];
	u8 left, right;		/* its expect lines */
} fx_rumble[] = {
	{ "ff.strong-full", 0xffff, { 0xffff }, { 0 }, 100, 0 },
	{ "ff.weak-full", 0xffff, { 0 }, { 0xffff }, 0, 100 },
	{ "ff.half-quarter", 0xffff, { 0x8000 }, { 0x4000 }, 50, 25 },
	{ "ff.gain-half", 0x8000, { 0xffff }, { 0xffff }, 50, 50 },
	{ "ff.two-effects-sum", 0xffff, { 0xc000, 0xc000 }, { 0x1000, 0x1000 },
	  100, 12 },
	{ "ff.small", 0xffff, { 0x0100 }, { 0x0300 }, 0, 1 },
};

/* The memless helper: each effect scaled by the gain, summed, saturated. */
static u32 memless_sum(const u16 *m, u16 gain)
{
	u32 sum = 0;
	int i;

	for (i = 0; i < 2; i++)
		sum = min(sum + (u32)m[i] * gain / 0xffff, 0xffffU);
	return sum;
}

static const struct fx_case *fx_find(const char *id)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(fx_cases); i++)
		if (!strcmp(fx_cases[i]->id, id))
			return fx_cases[i];
	return NULL;
}

static void fx_expect_host(struct kunit *test, const char *id, const u8 *out,
			   int n)
{
	const struct fx_case *c = fx_find(id);

	KUNIT_ASSERT_NOT_NULL_MSG(test, c, "%s missing", id);
	KUNIT_ASSERT_EQ(test, c->steps[0].op, FX_HOST);
	KUNIT_EXPECT_EQ_MSG(test, n, (int)c->steps[0].len, "%s", id);
	KUNIT_EXPECT_MEMEQ_MSG(test, out, c->steps[0].data, c->steps[0].len,
			       "%s", id);
}

static void ruxc_gp_fixtures_rumble(struct kunit *test)
{
	/* Sequence 7 each. */
	static const struct {
		const char *id;
		struct ruxc_gp_motors m;
	} packets[] = {
		{ "gip.rumble", { 100, 50 } },
		{ "gip.rumble-clamped", { 200, 255 } },
		{ "gip.rumble-stop", { } },
		{ "gip.rumble-triggers", { 0, 0, 40, 60 } },
	};
	struct ruxc_gp_motors m = { };
	u8 p[RUXC_GP_RUMBLE_LEN], out[32];
	int i, n, ff = 0;

	for (i = 0; i < ARRAY_SIZE(fx_cases); i++)
		ff += !strncmp(fx_cases[i]->id, "ff.", 3);
	KUNIT_EXPECT_EQ(test, ff, ARRAY_SIZE(fx_rumble));

	for (i = 0; i < ARRAY_SIZE(fx_rumble); i++) {
		m.left = ruxc_gp_rumble_level(memless_sum(fx_rumble[i].strong,
							  fx_rumble[i].gain));
		m.right = ruxc_gp_rumble_level(memless_sum(fx_rumble[i].weak,
							   fx_rumble[i].gain));
		KUNIT_EXPECT_EQ_MSG(test, m.left, fx_rumble[i].left, "%s",
				    fx_rumble[i].id);
		KUNIT_EXPECT_EQ_MSG(test, m.right, fx_rumble[i].right, "%s",
				    fx_rumble[i].id);
		ruxc_gp_rumble_payload(p, &m);
		n = ruxc_gip_encode(out, sizeof(out), RUXC_GP_CMD_RUMBLE, 0, 1,
				    -1, p, sizeof(p));
		fx_expect_host(test, fx_rumble[i].id, out, n);
	}

	for (i = 0; i < ARRAY_SIZE(packets); i++) {
		ruxc_gp_rumble_payload(p, &packets[i].m);
		n = ruxc_gip_encode(out, sizeof(out), RUXC_GP_CMD_RUMBLE, 0, 7,
				    -1, p, sizeof(p));
		fx_expect_host(test, packets[i].id, out, n);
	}
}

/* Identify fixtures, the announce rules and the Elite raw request. */
static void ruxc_gp_features_and_setup(struct kunit *test)
{
	static const u8 status[] = { 0x03, 0x20, 0x02, 0x04, 0x86, 0, 0, 0 };
	const struct fx_case *c;
	struct ruxc_gp_features f;
	struct gip_link_test *t;

	c = fx_find("gip.identify-series-s");
	KUNIT_ASSERT_NOT_NULL(test, c);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_identify(c->steps[0].data,
						 c->steps[0].len, &f));
	KUNIT_EXPECT_TRUE(test, f.share);
	KUNIT_EXPECT_TRUE(test, f.dli);
	c = fx_find("gip.identify-xbox-one");
	KUNIT_ASSERT_NOT_NULL(test, c);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_identify(c->steps[0].data,
						 c->steps[0].len, &f));
	KUNIT_EXPECT_FALSE(test, f.share);
	KUNIT_EXPECT_TRUE(test, f.dli);
	/* Truncated: no class, no features. */
	KUNIT_EXPECT_FALSE(test, ruxc_gp_identify(c->steps[0].data, 40, &f));
	KUNIT_EXPECT_FALSE(test, ruxc_gp_identify(c->steps[0].data, 20, &f));

	f = (struct ruxc_gp_features){ .share = true };
	ruxc_gp_for_device(&f, 0x045e, 0x02e3, 0x0500);
	KUNIT_EXPECT_EQ(test, f.paddles, RUXC_GP_PADDLES_ELITE);
	KUNIT_EXPECT_FALSE(test, f.share);
	KUNIT_EXPECT_EQ(test, ruxc_gp_profile_max(&f), 1);
	f = (struct ruxc_gp_features){ };
	ruxc_gp_for_device(&f, 0x045e, 0x0b00, 0x04ff);
	KUNIT_EXPECT_EQ(test, f.paddles, RUXC_GP_PADDLES_ELITE2_OLD);
	ruxc_gp_for_device(&f, 0x045e, 0x0b00, 0x050a);
	KUNIT_EXPECT_EQ(test, f.paddles, RUXC_GP_PADDLES_ELITE2_5);
	ruxc_gp_for_device(&f, 0x045e, 0x0b00, 0x050b);
	KUNIT_EXPECT_EQ(test, f.paddles, RUXC_GP_PADDLES_ELITE2_RAW);
	f = (struct ruxc_gp_features){ };
	ruxc_gp_for_device(&f, 0x045e, 0x0b12, 0x0517);
	KUNIT_EXPECT_EQ(test, f.paddles, RUXC_GP_PADDLES_NONE);
	KUNIT_EXPECT_EQ(test, ruxc_gp_profile_max(&f), 0);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_has_axis(&f, RUXC_GP_AXIS_PROFILE));
	KUNIT_EXPECT_FALSE(test, ruxc_gp_has_key(&f, RUXC_GP_KEY_SHARE));
	KUNIT_EXPECT_TRUE(test, ruxc_gp_has_key(&f, 10));

	/* Elite 2 with firmware 5.11+: POWER, the raw request, LED. */
	t = gip_test_new(test, false);
	t->c->stage = RUXC_GIP_IDENTIFIED;
	t->c->gamepad = true;
	t->c->driver = &ruxc_driver_gamepad;
	t->c->feat.paddles = RUXC_GP_PADDLES_ELITE2_RAW;
	t->c->seq = 6;		/* POWER 7, the request 8 as the fixture */
	ruxc_gip_setup(t->c);
	KUNIT_ASSERT_EQ(test, t->nsent, 3);
	KUNIT_EXPECT_EQ(test, t->sent[0][0], RUXC_GIP_POWER);
	fx_expect_host(test, "gip.elite2-raw-report-request", t->sent[1],
		       t->sent_len[1]);
	KUNIT_EXPECT_EQ(test, t->sent[2][0], RUXC_GIP_LED);
	/* Other pads: POWER and LED only. */
	t->nsent = 0;
	t->c->stage = RUXC_GIP_IDENTIFIED;
	t->c->feat.paddles = RUXC_GP_PADDLES_NONE;
	ruxc_gip_setup(t->c);
	KUNIT_EXPECT_EQ(test, t->nsent, 2);
	KUNIT_EXPECT_EQ(test, t->sent[1][0], RUXC_GIP_LED);
	/* STATUS then starts authentication. */
	gip_test_feed(t, status, sizeof(status));
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTHENTICATING);
}

static void ruxc_gp_rejects_and_gap(struct kunit *test)
{
	struct ruxc_gp_features f = { .share = true, .dli = true };
	struct ruxc_gp_state st = { };
	static const u8 guide_other[] = { 1, 0x5c };
	u8 p[44] = { 0x10 };

	/* Too short for the prefix or for the Share byte: nothing changes. */
	KUNIT_EXPECT_EQ(test, ruxc_gp_input(&f, &st, p, 13), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_gp_input(&f, &st, p, 20), -EINVAL);
	KUNIT_EXPECT_EQ(test, st.keys, 0);
	KUNIT_EXPECT_EQ(test, ruxc_gp_input(&f, &st, p, 44), 0);
	KUNIT_EXPECT_EQ(test, st.keys, BIT(3));	/* BTN_A */
	KUNIT_EXPECT_EQ(test, ruxc_gp_virtual_key(&st, guide_other, 2), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_gp_virtual_key(&st, guide_other, 1), -EINVAL);
	f.paddles = RUXC_GP_PADDLES_ELITE2_RAW;
	KUNIT_EXPECT_EQ(test, ruxc_gp_raw_report(&f, &st, p, 15), -EINVAL);

	KUNIT_EXPECT_EQ(test, ruxc_gp_rumble_level(0xffff), 100);
	KUNIT_EXPECT_EQ(test, ruxc_gp_rumble_level(0x20000), 100);
}

/*
 * The other leave moments of the simulated pad: with its motors running
 * (the rumble after the script that moves a motor), or never.
 */
static void ruxc_gip_sim_leave_moments(struct kunit *test)
{
	struct gip_link_test *t;

	t = gip_test_new_leave(test, true, RUXC_SIM_LEAVE_RUNNING);
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
	KUNIT_EXPECT_TRUE(test, t->sim->script_sent);
	KUNIT_EXPECT_FALSE(test, t->sim->leaving);
	gip_test_run(t);
	/* A stop does not make this one leave. */
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 0, 0), 0);
	KUNIT_EXPECT_FALSE(test, t->sim->leaving);
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 50), 0);
	KUNIT_EXPECT_TRUE(test, t->sim->leaving);

	t = gip_test_new_leave(test, true, RUXC_SIM_LEAVE_NEVER);
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->inputs, 10);
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 50), 0);
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 0, 0), 0);
	KUNIT_EXPECT_EQ(test, t->sim->rumbles, 3);
	KUNIT_EXPECT_FALSE(test, t->sim->leaving);
}

/*
 * Each model is recognised and its script arrives: the paddles one by one in
 * the order of the report's bits, the profiles, and nothing it does not have.
 */
static void ruxc_gip_sim_models(struct kunit *test)
{
	static const struct {
		const char *name;
		u16 product;
		enum ruxc_gp_paddles paddles;
		int inputs, profiles, held;
		u8 order[4];	/* paddle keys from RUXC_GP_KEY_PADDLE */
	} m[] = {
		{ "series-s", 0x0b12, RUXC_GP_PADDLES_NONE, 10 },
		{ "one", 0x02ea, RUXC_GP_PADDLES_NONE, 10 },
		{ "elite", 0x02e3, RUXC_GP_PADDLES_ELITE, 17, 1, 4,
		  { 0, 1, 2, 3 } },
		{ "elite2-fw4", 0x0b00, RUXC_GP_PADDLES_ELITE2_OLD, 18, 3, 0,
		  { 1, 3, 0, 2 } },
		{ "elite2-fw5.7", 0x0b00, RUXC_GP_PADDLES_ELITE2_5, 18, 3, 0,
		  { 1, 3, 0, 2 } },
		{ "elite2", 0x0b00, RUXC_GP_PADDLES_ELITE2_RAW, 18, 3, 0,
		  { 1, 3, 0, 2 } },
		{ "adaptive", 0x0b0a, RUXC_GP_PADDLES_NONE, 14, 3 },
	};
	const u32 paddles = 0xf << RUXC_GP_KEY_PADDLE;
	struct gip_link_test *t;
	enum ruxc_sim_plugged plugged;
	u32 keys, pressed;
	int i, n, next, held, profiles, shares, model, err;
	s32 profile;

	for (i = 0; i < ARRAY_SIZE(m); i++) {
		t = gip_test_new_leave(test, true, RUXC_SIM_LEAVE_NEVER);
		model = ruxc_gip_sim_model(m[i].name, 0, &plugged);
		KUNIT_ASSERT_GE_MSG(test, model, 0, "%s", m[i].name);
		t->sim->model = model;
		ruxc_gip_sim_start(t->sim);
		gip_test_run(t);
		KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
		KUNIT_EXPECT_EQ(test, t->sim->error, 0);
		KUNIT_EXPECT_EQ(test, t->c->product, m[i].product);
		KUNIT_EXPECT_TRUE(test, t->c->gamepad);
		KUNIT_EXPECT_EQ(test, t->c->feat.paddles, m[i].paddles);
		KUNIT_EXPECT_EQ(test, t->c->feat.share, i == 0);
		KUNIT_EXPECT_EQ(test, t->c->feat.dli, i < 2);
		KUNIT_EXPECT_EQ(test, t->sim->raw_asked,
				m[i].paddles == RUXC_GP_PADDLES_ELITE2_RAW);

		KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
		next = 0;
		held = 0;
		profiles = 0;
		shares = 0;
		/* One message at a time, to see every state. */
		for (n = 0; t->qcount && n < 64; n++) {
			keys = t->st.keys;
			profile = t->st.abs[RUXC_GP_AXIS_PROFILE];
			gip_test_deliver(t, t->queue[t->qhead],
					 t->qlen[t->qhead], true);
			t->qhead = (t->qhead + 1) % ARRAY_SIZE(t->queue);
			t->qcount--;
			pressed = t->st.keys & ~keys;
			shares += !!(pressed & BIT(RUXC_GP_KEY_SHARE));
			if (t->st.abs[RUXC_GP_AXIS_PROFILE] != profile) {
				profiles++;
				held = max_t(int, held,
					     hweight32(t->st.keys & paddles));
				continue;
			}
			pressed &= paddles;
			if (!pressed)
				continue;
			KUNIT_ASSERT_LT_MSG(test, next, 4, "%s", m[i].name);
			err = pressed != BIT(RUXC_GP_KEY_PADDLE +
					     m[i].order[next++]);
			KUNIT_EXPECT_EQ_MSG(test, err, 0, "%s: paddle %d",
					    m[i].name, next);
		}
		KUNIT_EXPECT_EQ(test, next,
				m[i].paddles == RUXC_GP_PADDLES_NONE ? 0 : 4);
		/* The way back to profile 0 counts too. */
		KUNIT_EXPECT_EQ(test, profiles,
				m[i].profiles ? m[i].profiles + 1 : 0);
		KUNIT_EXPECT_EQ(test, held, m[i].held);
		KUNIT_EXPECT_EQ(test, shares, i == 0);
		KUNIT_EXPECT_EQ(test, t->inputs, m[i].inputs);
		KUNIT_EXPECT_EQ(test, t->refused, 0);
		KUNIT_EXPECT_EQ(test, t->st.keys, 0);
	}
}

/* An Elite Series 2 sends no raw reports unasked; only it may be asked. */
static void ruxc_gip_sim_raw_request(struct kunit *test)
{
	static const struct {
		enum ruxc_sim_model model;
		u8 opt, what;
		bool good;
	} asks[] = {
		{ RUXC_SIM_ELITE2, RUXC_GIP_OPT_ACK, 0x07, true },
		{ RUXC_SIM_ELITE2, 0, 0x07, false },
		{ RUXC_SIM_ELITE2, RUXC_GIP_OPT_ACK, 0x06, false },
		{ RUXC_SIM_ELITE2_5, RUXC_GIP_OPT_ACK, 0x07, false },
	};
	const u8 rumble[] = { RUXC_GP_CMD_RUMBLE, 0, 1, 9,
			      0, 0x0f, 0, 0, 100, 0, 0xff, 0, 0xeb };
	struct gip_link_test *t;
	int i, n;

	for (i = 0; i < ARRAY_SIZE(asks); i++) {
		const u8 ask[] = { RUXC_GP_CMD_RAW_REQUEST, asks[i].opt, 1, 2,
				   asks[i].what, 0 };

		t = gip_test_new(test, true);
		t->sim->model = asks[i].model;
		ruxc_gip_sim_host(t->sim, ask, sizeof(ask));
		KUNIT_EXPECT_EQ(test, t->sim->raw_asked, asks[i].good);
		KUNIT_EXPECT_EQ(test, t->sim->error,
				asks[i].good ? 0 : -EBADMSG);
	}

	t = gip_test_new(test, true);
	t->sim->model = RUXC_SIM_ELITE2;
	ruxc_gip_sim_host(t->sim, rumble, sizeof(rumble));
	KUNIT_EXPECT_TRUE(test, t->sim->script_sent);
	KUNIT_EXPECT_EQ(test, t->qcount, 11);	/* the common part */
	for (n = 0; n < t->qcount; n++)
		KUNIT_EXPECT_NE(test, t->queue[n][0], RUXC_GP_CMD_RAW_REPORT);
}

/* ---- instruments, arcade sticks and wheels ---- */

/* Requests for the controls among the packets sent. */
static int gip_test_asked(const struct gip_link_test *t)
{
	int i, n = 0;

	for (i = 0; i < t->nsent && i < ARRAY_SIZE(t->sent); i++)
		n += t->sent[i][0] == RUXC_GIP_REPORT_REQUEST &&
		     !(t->sent[i][1] & RUXC_GIP_OPT_INTERNAL);
	return n;
}

/* An authenticated stick or wheel on a protected link that was asked once. */
static struct gip_link_test *gip_test_query(struct kunit *test,
					    enum ruxc_gp_class class)
{
	struct gip_link_test *t = gip_test_new(test, false);

	t->c->stage = RUXC_GIP_AUTHENTICATED;
	t->c->serial = RUXC_GIP_SERIAL_NONE;
	t->c->class = class;
	ruxc_query_init(&t->c->query, class, 0, 0);
	/* Not before the link is protected. */
	gip_test_keepalive(t);
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 0);
	ruxc_gip_protected(t->c);
	ruxc_gip_protected(t->c);
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 1);
	return t;
}

static void gip_test_report(struct gip_link_test *t, u8 cmd, const u8 *p,
			    size_t len)
{
	u8 f[64];

	f[0] = cmd;
	f[1] = 0;
	f[2] = 1;
	f[3] = len;
	memcpy(f + 4, p, len);
	gip_test_feed(t, f, 4 + len);
}

static void gip_test_model(struct kunit *test, struct gip_link_test *t,
			   const char *name)
{
	enum ruxc_sim_plugged plugged;
	int model = ruxc_gip_sim_model(name, 0, &plugged);

	KUNIT_ASSERT_GE_MSG(test, model, 0, "%s", name);
	t->sim->model = model;
}

/* The simulated ones: how each starts, what it holds, and that it lives on. */
static void ruxc_gip_sim_others(struct kunit *test)
{
	static const struct {
		const char *name;
		enum ruxc_gp_class class;
		bool keyless;
		struct ctl_want held[9];
	} m[] = {
		{ "stick", RUXC_GP_CLASS_ARCADE_STICK, false, {
			{ BTN_A, 1 }, { BTN_TR2, 1 }, { ABS_X, 4096 },
			{ ABS_Y, -32768 }, { ABS_HAT0Y, -1 }, } },
		{ "wheel", RUXC_GP_CLASS_WHEEL, false, {
			{ BTN_B, 1 }, { ABS_WHEEL, -16384 }, { ABS_GAS, 512 },
			{ ABS_BRAKE, 100 }, { RUXC_ABS_CLUTCH, 50 },
			{ RUXC_ABS_HANDBRAKE, 20 }, { RUXC_ABS_SHIFTER, 3 }, } },
		{ "stratocaster", RUXC_GP_CLASS_STRATOCASTER, true, {
			{ ABS_HAT0Y, 1 }, { ABS_X, 33 }, { ABS_Y, 22 },
			{ ABS_Z, 11 }, { 0x2c0, 1 }, { 0x2c9, 1 }, } },
		{ "jaguar", RUXC_GP_CLASS_JAGUAR, false, {
			{ BTN_START, 1 }, { ABS_Y, 22 }, { ABS_Z, 11 },
			{ 0x2c7, 1 }, } },
		{ "drums", RUXC_GP_CLASS_DRUMS, true, {
			{ BTN_X, 1 }, { 0x2c0, 1 }, { 0x2c2, 1 },
			{ 0x2c8, 1 }, } },
	};
	struct gip_link_test *t;
	bool asked;
	int i, j;

	for (i = 0; i < ARRAY_SIZE(m); i++) {
		t = gip_test_new(test, true);
		gip_test_model(test, t, m[i].name);
		asked = m[i].class == RUXC_GP_CLASS_ARCADE_STICK ||
			m[i].class == RUXC_GP_CLASS_WHEEL;
		ruxc_gip_sim_start(t->sim);
		gip_test_run(t);
		KUNIT_ASSERT_TRUE_MSG(test, ruxc_gip_connected(t->c), "%s",
				      m[i].name);
		KUNIT_ASSERT_TRUE(test, t->sim->done);
		KUNIT_EXPECT_EQ(test, t->keys, !m[i].keyless);
		KUNIT_EXPECT_EQ(test, ruxc_gip_authenticated(t->c),
				!m[i].keyless);
		KUNIT_EXPECT_EQ(test, t->readies, 1);
		KUNIT_EXPECT_EQ(test, t->controls, !asked);
		if (!m[i].keyless)
			ruxc_gip_protected(t->c);
		gip_test_run(t);
		KUNIT_EXPECT_EQ(test, t->sim->described, asked);
		KUNIT_EXPECT_EQ(test, t->sim->serial_asked, !m[i].keyless);
		ruxc_gip_sim_traffic(t->sim, 1);
		gip_test_run(t);
		KUNIT_ASSERT_EQ(test, t->controls, 1);
		KUNIT_EXPECT_EQ(test, t->c->class, m[i].class);
		KUNIT_EXPECT_EQ(test, t->k.class, m[i].class);
		KUNIT_EXPECT_FALSE(test, t->c->gamepad);
		for (j = 0; m[i].held[j].value; j++)
			KUNIT_EXPECT_EQ_MSG(test, ctl_value(&t->k, &t->st,
							    m[i].held[j].code),
					    m[i].held[j].value, "%s: code %#x",
					    m[i].name, m[i].held[j].code);
		KUNIT_EXPECT_GE(test, t->inputs, 1);
		KUNIT_EXPECT_EQ(test, t->refused, 0);
		KUNIT_EXPECT_EQ(test, t->statuses, 1);

		/* Another announce does not end it, nor is it asked again. */
		ruxc_gip_sim_start(t->sim);
		for (j = 0; j < 3; j++)
			ruxc_gip_sim_traffic(t->sim, 1);
		gip_test_run(t);
		KUNIT_EXPECT_TRUE(test, ruxc_gip_connected(t->c));
		KUNIT_EXPECT_EQ(test, t->c->announces_ignored, 1);
		KUNIT_EXPECT_EQ(test, t->readies, 1);
		KUNIT_EXPECT_EQ(test, t->controls, 1);
		KUNIT_EXPECT_EQ(test, t->sim->described, asked);
		/* No LED, no rumble, nothing it does not know. */
		KUNIT_EXPECT_EQ(test, t->sim->error, 0);
		KUNIT_EXPECT_EQ(test, t->sim->lights, 0);
	}
}

/* "Complete" without a handshake is retried until it is sent. */
static void ruxc_gip_keyless_retry(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);

	gip_test_model(test, t, "drums");
	t->fail_cmd = RUXC_GIP_AUTH;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFIED);
	KUNIT_EXPECT_TRUE(test, t->c->setup_pending);
	KUNIT_EXPECT_EQ(test, t->readies, 0);
	KUNIT_EXPECT_EQ(test, t->controls, 0);
	/* Its STATUS did not start it over again and again. */
	KUNIT_EXPECT_EQ(test, t->statuses, 1);
	KUNIT_ASSERT_EQ(test, t->qcount, 0);
	t->fail_cmd = 0;
	gip_test_keepalive(t);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);
	KUNIT_EXPECT_EQ(test, t->readies, 1);
	KUNIT_EXPECT_EQ(test, t->controls, 1);
	KUNIT_EXPECT_EQ(test, t->keys, 0);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
}

/* The first class that has an input device decides. */
static void ruxc_gip_class_order(struct kunit *test)
{
	static const char * const names[] = {
		"Windows.Xbox.Input.ArcadeStick", "Windows.Xbox.Input.Gamepad",
	};
	static const char drums[] = "MadCatz.Xbox.Drums.Glam";
	struct gip_link_test *t;
	u8 d[160];
	int i, j, n;

	for (i = 0; i < 2; i++) {
		t = gip_test_new(test, false);
		/* Only the list of classes. */
		memset(d, 0, sizeof(d));
		put_unaligned_le16(16, d + 26);
		d[32] = 2 - i;
		n = 33;
		for (j = i; j < 2; j++) {
			put_unaligned_le16(strlen(names[j]), d + n);
			memcpy(d + n + 2, names[j], strlen(names[j]));
			n += 2 + strlen(names[j]);
		}
		ruxc_gip_identified(t->c, d, n);
		KUNIT_EXPECT_EQ(test, t->c->gamepad, i == 1);
		KUNIT_EXPECT_EQ(test, t->c->class, i ? RUXC_GP_CLASS_GAMEPAD :
				RUXC_GP_CLASS_ARCADE_STICK);
		KUNIT_EXPECT_EQ(test, !!t->c->query.class, i == 0);
	}
	/* Nothing counts after an empty name. */
	memset(d, 0, sizeof(d));
	put_unaligned_le16(16, d + 26);
	d[32] = 2;
	put_unaligned_le16(strlen(drums), d + 35);
	memcpy(d + 37, drums, strlen(drums));
	KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, 37 + strlen(drums)),
			RUXC_GP_CLASS_OTHER);
	KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, sizeof(d)), RUXC_GP_CLASS_OTHER);
	memmove(d + 33, d + 35, sizeof(d) - 35);
	KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, sizeof(d)), RUXC_GP_CLASS_DRUMS);
}

/*
 * A stick that does not answer is used with six buttons and a switched lever
 * and what it held; a late answer replaces that, once.
 */
static void ruxc_gip_stick_silent(struct kunit *test)
{
	static const u8 config[] = { 8, 0, 0, 10 };
	struct gip_link_test *t;
	u8 held[22] = { 0x10, [18] = 0x40 };
	int i;

	t = gip_test_query(test, RUXC_GP_CLASS_ARCADE_STICK);
	/* Asked again after ten reports, and at a keep-alive. */
	for (i = 0; i < 9; i++)
		gip_test_report(t, RUXC_GIP_INPUT, held, sizeof(held));
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 1);
	gip_test_report(t, RUXC_GIP_INPUT, held, sizeof(held));
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 2);
	/* A failed send counts too. */
	t->fail_cmd = RUXC_GIP_REPORT_REQUEST;
	gip_test_keepalive(t);
	t->fail_cmd = 0;
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 2);
	KUNIT_EXPECT_EQ(test, t->controls, 0);
	KUNIT_EXPECT_EQ(test, t->inputs, 0);
	gip_test_keepalive(t);
	KUNIT_ASSERT_EQ(test, t->controls, 1);
	KUNIT_EXPECT_EQ(test, t->k.n_keys, 9);
	KUNIT_EXPECT_EQ(test, t->k.n_axes, 2);
	KUNIT_EXPECT_EQ(test, t->inputs, 1);
	KUNIT_EXPECT_EQ(test, ctl_value(&t->k, &t->st, BTN_A), 1);

	/* Used, and not asked any more. */
	gip_test_keepalive(t);
	held[0] = 0x20;
	for (i = 0; i < 12; i++)
		gip_test_report(t, RUXC_GIP_INPUT, held, sizeof(held));
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 2);
	KUNIT_EXPECT_EQ(test, t->inputs, 13);
	/* A damaged report and one without byte 18 do not spoil what is kept. */
	gip_test_report(t, RUXC_GIP_INPUT, held, 5);
	KUNIT_EXPECT_EQ(test, t->refused, 1);
	gip_test_report(t, RUXC_GIP_INPUT, held, 6);
	KUNIT_EXPECT_EQ(test, t->inputs, 14);

	/* In the clear neither a report nor the answer counts. */
	t->clear = true;
	gip_test_report(t, RUXC_GIP_INPUT, ctl_wheel_state, 17);
	KUNIT_EXPECT_EQ(test, t->inputs, 14);
	gip_test_report(t, RUXC_GIP_STATIC_CONFIG, config, sizeof(config));
	KUNIT_EXPECT_EQ(test, t->controls, 1);
	t->clear = false;
	gip_test_report(t, RUXC_GIP_STATIC_CONFIG, config, 3);
	KUNIT_EXPECT_EQ(test, t->controls, 1);
	gip_test_report(t, RUXC_GIP_STATIC_CONFIG, config, sizeof(config));
	KUNIT_ASSERT_EQ(test, t->controls, 2);
	KUNIT_EXPECT_EQ(test, t->k.n_keys, 11);
	KUNIT_EXPECT_EQ(test, t->k.n_axes, 4);
	KUNIT_EXPECT_EQ(test, ctl_value(&t->k, &t->st, BTN_B), 1);
	KUNIT_EXPECT_EQ(test, ctl_value(&t->k, &t->st, BTN_TR2), 1);
	gip_test_report(t, RUXC_GIP_STATIC_CONFIG, config, sizeof(config));
	KUNIT_EXPECT_EQ(test, t->controls, 2);
	KUNIT_EXPECT_EQ(test, t->readies, 0);
}

/* A wheel gets no input device without its ranges, and is asked for them. */
static void ruxc_gip_wheel_silent(struct kunit *test)
{
	struct gip_link_test *t;
	int i;

	t = gip_test_query(test, RUXC_GP_CLASS_WHEEL);
	for (i = 0; i < 8; i++)
		gip_test_keepalive(t);
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 9);
	for (i = 0; i < 100; i++)
		gip_test_report(t, RUXC_GIP_INPUT, ctl_wheel_state, 17);
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 11);
	KUNIT_EXPECT_EQ(test, t->controls, 0);
	KUNIT_EXPECT_EQ(test, t->inputs, 0);
	gip_test_report(t, RUXC_GIP_STATIC_CONFIG, ctl_wheel_config, 11);
	KUNIT_ASSERT_EQ(test, t->controls, 1);
	gip_test_report(t, RUXC_GIP_INPUT, ctl_wheel_state, 17);
	KUNIT_EXPECT_EQ(test, t->inputs, 1);
	gip_test_keepalive(t);
	KUNIT_EXPECT_EQ(test, gip_test_asked(t), 11);
}

/* Nobody else says in the clear which controls a wheel has. */
static void ruxc_gip_wheel_clear(struct kunit *test)
{
	struct gip_link_test *t;
	u8 state[17];
	int i;

	memcpy(state, ctl_wheel_state, sizeof(state));
	state[11] = 0;		/* no shifter */
	for (i = 0; i < 2; i++) {
		t = gip_test_query(test, RUXC_GP_CLASS_WHEEL);
		if (i)
			gip_test_report(t, RUXC_GIP_STATIC_CONFIG,
					ctl_wheel_config, 11);
		t->clear = true;
		gip_test_report(t, RUXC_GIP_INPUT, state, sizeof(state));
		t->clear = false;
		if (!i)
			gip_test_report(t, RUXC_GIP_STATIC_CONFIG,
					ctl_wheel_config, 11);
		KUNIT_EXPECT_EQ(test, t->controls, 0);
		gip_test_report(t, RUXC_GIP_INPUT, ctl_wheel_state, 17);
		KUNIT_ASSERT_EQ(test, t->controls, 1);
		KUNIT_EXPECT_TRUE(test, t->k.shifter);
	}
}

static void ruxc_gip_sim_model_list(struct kunit *test)
{
	enum ruxc_sim_plugged plugged;

	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model(NULL, 0, &plugged), RUXC_SIM_SERIES_S);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model(NULL, 7, &plugged), RUXC_SIM_SERIES_S);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("", 0, &plugged), RUXC_SIM_SERIES_S);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one", 1, &plugged),
			RUXC_SIM_SERIES_S);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one,,elite\n", 1, &plugged),
			RUXC_SIM_SERIES_S);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one,,elite\n", 2, &plugged),
			RUXC_SIM_ELITE);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("elite2,one", 0, &plugged),
			RUXC_SIM_ELITE2);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("elite,two", 1, &plugged), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("elit", 0, &plugged), -EINVAL);

	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one+headset,+chatpad\n", 0,
						 &plugged), RUXC_SIM_ONE);
	KUNIT_EXPECT_EQ(test, plugged, RUXC_SIM_HEADSET);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one+headset,+chatpad\n", 1,
						 &plugged), RUXC_SIM_SERIES_S);
	KUNIT_EXPECT_EQ(test, plugged, RUXC_SIM_CHATPAD);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one,one+headset", 0,
						 &plugged), RUXC_SIM_ONE);
	KUNIT_EXPECT_EQ(test, plugged, RUXC_SIM_NOTHING);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one+", 0, &plugged), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_gip_sim_model("one+head", 0, &plugged),
			-EINVAL);
}

/* ---- accessories plugged into a controller ---- */

#define GIP_FEED(t, ...)						\
do {									\
	static const u8 feed_[] = { __VA_ARGS__ };			\
									\
	gip_test_feed(t, feed_, sizeof(feed_));				\
} while (0)

/* An announce of 045e:@product as GIP client @id. */
static void gip_test_plug(struct gip_link_test *t, u8 id, u8 product)
{
	u8 a[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x20 | id, 0x01, 28 };

	put_unaligned_le16(0x045e, a + 4 + 8);
	a[4 + 10] = product;
	a[4 + 12] = 1;
	a[4 + 14] = 2;
	gip_test_feed(t, a, sizeof(a));
}

static void ruxc_gip_accessory_plugs(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	static const u8 identify[] = { 0x04, 0x21, 0x06, 0x00 };
	int i;

	t->c->seq = 5;
	/* Not announced: nothing it sends makes it known. */
	GIP_FEED(t, 0x04, 0x21, 0x09, 2, 0xaa, 0xbb);
	KUNIT_EXPECT_EQ(test, t->plugs, 0);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);

	gip_test_plug(t, 1, 7);
	KUNIT_ASSERT_EQ(test, t->nsent, 1);
	KUNIT_EXPECT_EQ(test, t->sent_len[0], sizeof(identify));
	KUNIT_EXPECT_MEMEQ(test, t->sent[0], identify, sizeof(identify));
	KUNIT_EXPECT_EQ(test, t->plugs, 0);
	GIP_FEED(t, 0x04, 0x31, 0x09, 2, 0xaa, 0xbb);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	KUNIT_EXPECT_EQ(test, t->plug_id, 1);
	KUNIT_EXPECT_EQ(test, t->plug_dev.vendor, 0x045e);
	KUNIT_EXPECT_EQ(test, t->plug_dev.product, 7);
	KUNIT_EXPECT_EQ(test, t->plug_dev.version, 0x0102);
	KUNIT_EXPECT_EQ(test, t->plug_len, 2);
	KUNIT_EXPECT_EQ(test, t->plug_data[1], 0xbb);
	KUNIT_EXPECT_EQ(test, t->nsent, 2);		/* its ACK */
	KUNIT_EXPECT_NULL(test, t->c->accessories[0].rx.buf);

	/* The same one again stays, its reply is ignored; still connected. */
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, 3);
	GIP_FEED(t, 0x04, 0x21, 0x0a, 2, 0xaa, 0xbb);
	GIP_FEED(t, 0x03, 0x21, 0x0b, 4, 0x80, 0, 0, 0);
	/* Too short, or without the internal bit: no status. */
	GIP_FEED(t, 0x03, 0x21, 0x0b, 1, 0);
	GIP_FEED(t, 0x03, 0x01, 0x0b, 4, 0, 0, 0, 0);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	KUNIT_EXPECT_EQ(test, t->unplugs, 0);

	/* Another one replaces it. */
	gip_test_plug(t, 1, 8);
	KUNIT_EXPECT_EQ(test, t->unplugs, 1);
	GIP_FEED(t, 0x04, 0x21, 0x0c, 1, 0xcc);
	KUNIT_EXPECT_EQ(test, t->plugs, 2);
	KUNIT_EXPECT_EQ(test, t->plug_dev.product, 8);

	/* So does the same product with other firmware. */
	t->c->accessories[0].dev.version--;
	gip_test_plug(t, 1, 8);
	KUNIT_EXPECT_EQ(test, t->unplugs, 2);
	GIP_FEED(t, 0x04, 0x21, 0x0c, 1, 0xcc);
	KUNIT_EXPECT_EQ(test, t->plugs, 3);

	/* Unplugged: gone once. */
	for (i = 0; i < 2; i++)
		GIP_FEED(t, 0x03, 0x21, 0x0d, 4, 0, 0, 0, 0);
	KUNIT_EXPECT_EQ(test, t->unplugs, 3);
	KUNIT_EXPECT_FALSE(test, t->c->accessories[0].announced);

	/* The highest id. */
	gip_test_plug(t, 15, 7);
	GIP_FEED(t, 0x04, 0x2f, 0x0e, 1, 0xcc);
	KUNIT_EXPECT_EQ(test, t->plugs, 4);
	KUNIT_EXPECT_EQ(test, t->plug_id, 15);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_NEW);
}

/*
 * Nothing an accessory sends reaches the controller's own state. Each time
 * the controller is at a point where the same message from itself counts.
 */
static void ruxc_gip_accessory_isolated(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);
	u8 input[4 + 44] = { 0x20, 0x01, 0x06, 44, 0x10 };
	int refused, inputs, statuses, sent, i;

	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	ruxc_gip_protected(t->c);	/* its answer is not delivered yet */
	KUNIT_ASSERT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_ASKED);
	t->sim->plugged = RUXC_SIM_HEADSET;
	gip_test_plug(t, 1, 7);
	GIP_FEED(t, 0x04, 0x21, 0x09, 1, 0xaa);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	inputs = t->inputs;
	refused = t->refused;
	statuses = t->statuses;
	sent = t->nsent;
	gip_test_feed(t, input, sizeof(input));
	GIP_FEED(t, 0x07, 0x21, 0x07, 2, 1, 0x5b);
	GIP_FEED(t, 0x03, 0x21, 0x08, 4, 0x80, 0, 0, 0);
	GIP_FEED(t, 0x1e, 0x21, 0x0b, 14, 4, 0, '1', '1', '1', '1', '1', '1',
		 '1', '1', '1', '1', '1', '1');
	for (i = 0; i < 4; i++)
		GIP_FEED(t, 0x1f, 0x21, 0x0a, 1, 6);
	KUNIT_EXPECT_EQ(test, t->inputs, inputs);
	KUNIT_EXPECT_EQ(test, t->refused, refused);
	KUNIT_EXPECT_EQ(test, t->statuses, statuses);
	KUNIT_EXPECT_EQ(test, t->nsent, sent);
	KUNIT_EXPECT_EQ(test, t->st.keys, 0);
	KUNIT_EXPECT_EQ(test, t->serials, 0);
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_ASKED);
	KUNIT_EXPECT_FALSE(test, t->c->serial_keepalive);
	/* An announce after the key counts for the controller only. */
	KUNIT_EXPECT_EQ(test, t->c->announces_ignored, 0);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_KNOWN);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);

	/* While the controller authenticates. */
	t = gip_test_new(test, false);
	t->c->stage = RUXC_GIP_AUTHENTICATING;
	gip_test_plug(t, 1, 7);
	GIP_FEED(t, 0x04, 0x21, 0x09, 1, 0xaa);
	GIP_FEED(t, 0x06, 0x21, 0x09, 2, 1, 0);
	for (i = 0; i < 3; i++)
		GIP_FEED(t, 0x1f, 0x21, 0x0a, 1, 6);
	KUNIT_EXPECT_EQ(test, t->nsent, 1);	/* the identify request */
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTHENTICATING);
	KUNIT_EXPECT_EQ(test, t->c->last_auth_seq, -1);
	KUNIT_EXPECT_EQ(test, t->c->auth_progress, 0);
	KUNIT_EXPECT_FALSE(test, t->c->auth_progress_valid);
}

static void ruxc_gip_accessory_chunks(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	struct ruxc_gip_accessory *a = &t->c->accessories[0];
	static const u8 ack[] = { 0x01, 0x21, 0x05, 9,
				  0, 0x04, 0x21, 1, 0, 0, 0, 2, 0 };
	int sent;

	/* Before its announce: acknowledged, not kept. */
	GIP_FEED(t, 0x04, 0xf1, 0x05, 1, 3, 0xaa);
	KUNIT_ASSERT_EQ(test, t->nsent, 1);
	KUNIT_EXPECT_EQ(test, t->sent_len[0], sizeof(ack));
	KUNIT_EXPECT_MEMEQ(test, t->sent[0], ack, sizeof(ack));
	KUNIT_EXPECT_NULL(test, a->rx.buf);
	/* Such a transfer does not hide the announce. */
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, 2);
	KUNIT_EXPECT_NOT_NULL(test, a->rx.buf);
	KUNIT_EXPECT_FALSE(test, a->rx.active);

	GIP_FEED(t, 0x04, 0xf1, 0x06, 1, 3, 0xaa);
	/* Announced again while the reply moves: wait. */
	sent = t->nsent;
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, sent);
	/* A chunk that asks for no ACK is progress too. */
	GIP_FEED(t, 0x04, 0xa1, 0x06, 1, 1, 0xbb);
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, sent);
	KUNIT_EXPECT_TRUE(test, a->rx.active);
	/* Only a chunk it already has: stuck, asked again. */
	GIP_FEED(t, 0x04, 0xa1, 0x06, 1, 1, 0xbb);
	sent = t->nsent;
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 1);
	KUNIT_EXPECT_FALSE(test, a->rx.active);
	KUNIT_EXPECT_EQ(test, t->plugs, 0);

	GIP_FEED(t, 0x04, 0xf1, 0x07, 1, 2, 0xcc);
	GIP_FEED(t, 0x04, 0xb1, 0x07, 1, 1, 0xdd);
	/* The controller's own transfer is another one. */
	KUNIT_EXPECT_FALSE(test, t->c->rx.active);
	GIP_FEED(t, 0x04, 0xa1, 0x07, 0, 2);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	KUNIT_EXPECT_EQ(test, t->plug_len, 2);
	KUNIT_EXPECT_EQ(test, t->plug_data[0], 0xcc);
	KUNIT_EXPECT_EQ(test, t->plug_data[1], 0xdd);
	KUNIT_EXPECT_NULL(test, a->rx.buf);

	/* Attached: acknowledged, not kept; a repeated chunk too. */
	sent = t->nsent;
	GIP_FEED(t, 0x21, 0xd1, 0x08, 2, 4, 1, 2);
	GIP_FEED(t, 0x21, 0xd1, 0x08, 2, 4, 1, 2);
	GIP_FEED(t, 0x21, 0x91, 0x08, 2, 2, 3, 4);
	GIP_FEED(t, 0x21, 0x81, 0x08, 0, 4);
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 3);
	KUNIT_EXPECT_EQ(test, t->c->chunk_errors, 0);
	/* Out of order: dropped. */
	GIP_FEED(t, 0x21, 0x91, 0x09, 2, 2, 3, 4);
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 3);
	KUNIT_EXPECT_EQ(test, t->c->chunk_errors, 1);
	/* Starts in what was received and ends after it: no repeat. */
	GIP_FEED(t, 0x21, 0xd1, 0x0a, 2, 4, 1, 2);
	GIP_FEED(t, 0x21, 0x91, 0x0a, 2, 1, 2, 3);
	KUNIT_EXPECT_EQ(test, t->nsent, sent + 4);
	KUNIT_EXPECT_EQ(test, t->c->chunk_errors, 2);
	KUNIT_EXPECT_EQ(test, t->unplugs, 0);
}

static void ruxc_gip_accessory_first_messages(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	struct ruxc_gip_accessory *a = &t->c->accessories[0];
	u8 plain[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x01, 0x01, 28 };

	/* An announce without the internal bit is none. */
	gip_test_feed(t, plain, sizeof(plain));
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	KUNIT_EXPECT_FALSE(test, a->announced);
	/* A short one is, with unknown ids. */
	GIP_FEED(t, 0x02, 0x21, 0x01, 2, 1, 2);
	KUNIT_EXPECT_EQ(test, t->nsent, 1);
	/* Another chunked message first: the memory stays for the reply. */
	GIP_FEED(t, 0x21, 0xd1, 0x05, 2, 2, 1, 2);
	GIP_FEED(t, 0x21, 0x81, 0x05, 0, 2);
	KUNIT_EXPECT_EQ(test, t->plugs, 0);
	GIP_FEED(t, 0x04, 0xf1, 0x06, 2, 2, 0xaa, 0xbb);
	GIP_FEED(t, 0x04, 0xa1, 0x06, 0, 2);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	KUNIT_EXPECT_EQ(test, t->plug_len, 2);
	KUNIT_EXPECT_EQ(test, t->plug_data[0], 0xaa);
	KUNIT_EXPECT_EQ(test, t->plug_dev.vendor, 0);

	/* A reply larger than the memory is refused. */
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->unplugs, 1);
	GIP_FEED(t, 0x04, 0xf1, 0x07, 2, 0x81, 0x20, 1, 2);	/* 4097 */
	KUNIT_EXPECT_EQ(test, t->c->chunk_errors, 1);
	KUNIT_EXPECT_FALSE(test, a->rx.active);

	/* The controller goes: the memory too. */
	KUNIT_EXPECT_NOT_NULL(test, a->rx.buf);
	ruxc_gip_client_wipe(t->c);
	KUNIT_EXPECT_NULL(test, a->rx.buf);
}

static void ruxc_gip_accessory_failures(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	struct ruxc_gip_accessory *a = &t->c->accessories[0];

	/* The identify request fails: the next announce asks again. */
	t->fail_from = 1;
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	t->fail_from = 0;
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, 1);

	/* As if there had been no memory: not attached, asked again. */
	kfree(a->rx.buf);
	ruxc_gip_rx_init(&a->rx, 1, NULL, U16_MAX);
	GIP_FEED(t, 0x04, 0xf1, 0x06, 2, 2, 0xaa, 0xbb);
	GIP_FEED(t, 0x04, 0xa1, 0x06, 0, 2);
	KUNIT_EXPECT_EQ(test, t->plugs, 0);
	gip_test_plug(t, 1, 7);
	KUNIT_EXPECT_NOT_NULL(test, a->rx.buf);

	/* The reply's ACK fails: it counts all the same. */
	t->fail_from = 1;
	GIP_FEED(t, 0x04, 0x31, 0x09, 1, 0xaa);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
}

static void ruxc_gip_accessory_restarts(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, false);
	u8 a[4 + RUXC_GIP_ANNOUNCE_LEN] = { 0x02, 0x20, 0x05, 28 };
	int i;

	gip_test_feed(t, a, sizeof(a));
	gip_test_plug(t, 1, 7);
	GIP_FEED(t, 0x04, 0x21, 0x09, 1, 0xaa);
	gip_test_plug(t, 2, 7);			/* not identified */
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	/* The controller's identify reply is stuck: the accessories stay. */
	GIP_FEED(t, 0x04, 0xf0, 0x02, 0x02, 0x10, 1, 2);
	gip_test_feed(t, a, sizeof(a));
	gip_test_feed(t, a, sizeof(a));
	KUNIT_EXPECT_FALSE(test, t->c->rx.active);
	KUNIT_EXPECT_TRUE(test, t->c->accessories[0].attached);
	KUNIT_EXPECT_TRUE(test, t->c->accessories[1].announced);
	KUNIT_EXPECT_EQ(test, t->unplugs, 0);
	/* The controller restarts: gone with its session. */
	t->c->stage = RUXC_GIP_POWERED;
	gip_test_feed(t, a, sizeof(a));
	KUNIT_EXPECT_EQ(test, t->unplugs, 1);
	KUNIT_EXPECT_EQ(test, t->plug_id, 1);
	for (i = 0; i < RUXC_GIP_ACCESSORIES; i++) {
		KUNIT_EXPECT_FALSE(test, t->c->accessories[i].announced);
		KUNIT_EXPECT_NULL(test, t->c->accessories[i].rx.buf);
		KUNIT_EXPECT_EQ(test, t->c->accessories[i].rx.client, i + 1);
	}
}

/* A controller with accessory 2, a Chatpad; @plug: it has identified itself. */
static struct gip_link_test *gip_test_chatpad(struct kunit *test, bool plug)
{
	struct gip_link_test *t = gip_test_new(test, false);

	t->want = true;
	t->c->stage = RUXC_GIP_AUTHENTICATED;
	t->c->serial = RUXC_GIP_SERIAL_KNOWN;
	if (plug) {
		gip_test_plug(t, 2, 7);
		GIP_FEED(t, 0x04, 0x22, 0x09, 1, 0xaa);
		KUNIT_EXPECT_EQ(test, t->plugs, 1);
	}
	return t;
}

#define GIP_KEY(t)	GIP_FEED(t, 0x0b, 0x22, 5, 3, 2, 0, 4)

/* POWER-on packets to accessory 2. */
static int gip_test_powers(struct gip_link_test *t)
{
	int i, n = 0;

	for (i = 0; i < t->nsent && i < ARRAY_SIZE(t->sent); i++)
		n += t->sent[i][0] == RUXC_GIP_POWER && t->sent_len[i] == 5 &&
		     t->sent[i][1] == 0x22 && t->sent[i][3] == 1 &&
		     !t->sent[i][4];
	return n;
}

/* What the driver heard since the last time, and the POWER packets sent. */
static void gip_test_heard(struct kunit *test, struct gip_link_test *t,
			   const char *what, int powers)
{
	KUNIT_EXPECT_STREQ(test, t->heard, what);
	KUNIT_EXPECT_EQ(test, gip_test_powers(t), powers);
	memset(t->heard, 0, sizeof(t->heard));
	t->nsent = 0;
}

static void ruxc_gip_chatpad_types(struct kunit *test)
{
	struct gip_link_test *t = gip_test_chatpad(test, false);

	ruxc_gip_protected(t->c);
	gip_test_plug(t, 2, 7);
	GIP_KEY(t);
	gip_test_heard(test, t, "", 0);			/* not attached */
	GIP_FEED(t, 0x04, 0x22, 0x09, 1, 0xaa);
	gip_test_heard(test, t, "S", 1);
	GIP_KEY(t);
	KUNIT_EXPECT_EQ(test, t->plug_id, 2);
	KUNIT_EXPECT_MEMEQ(test, t->typed, ((const u8[]){ 2, 0, 4, 0 }), 4);
	GIP_FEED(t, 0x07, 0x22, 6, 2, 1, 0x5b);
	KUNIT_EXPECT_MEMEQ(test, t->typed, ((const u8[]){ 1, 0x5b, 0, 0 }), 4);
	gip_test_heard(test, t, "HV", 0);			/* powered on once */

	/* Not internal, from another one or the controller. */
	GIP_FEED(t, 0x0b, 0x02, 5, 3, 2, 0, 4);
	GIP_FEED(t, 0x0b, 0x23, 5, 3, 2, 0, 4);
	GIP_FEED(t, 0x0b, 0x20, 5, 3, 2, 0, 4);
	/* Another command, an empty report, or chunks (not kept). */
	GIP_FEED(t, 0x0c, 0x22, 5, 1, 2);
	GIP_FEED(t, 0x0b, 0x22, 5, 0);
	GIP_FEED(t, 0x0b, 0xe2, 7, 1, 1, 4);
	GIP_FEED(t, 0x0b, 0xa2, 7, 0, 1);
	gip_test_heard(test, t, "", 0);
	KUNIT_EXPECT_EQ(test, t->inputs, 0);

	GIP_FEED(t, 0x03, 0x22, 6, 4, 0, 0, 0, 0);
	KUNIT_EXPECT_EQ(test, t->unplugs, 1);
	GIP_KEY(t);
	gip_test_keepalive(t);
	gip_test_heard(test, t, "", 0);
}

/* Neither before the authentication nor in the clear. */
static void ruxc_gip_chatpad_waits(struct kunit *test)
{
	struct gip_link_test *t;
	int i;

	for (i = 0; i < 2; i++) {
		t = gip_test_chatpad(test, true);
		if (i) {
			t->c->stage = RUXC_GIP_IDENTIFIED;
			ruxc_gip_protected(t->c);
		}
		GIP_KEY(t);
		gip_test_keepalive(t);
		gip_test_heard(test, t, "", 0);
		t->c->stage = RUXC_GIP_AUTHENTICATED;
		ruxc_gip_protected(t->c);
		gip_test_heard(test, t, "S", 1);
		GIP_KEY(t);
		gip_test_heard(test, t, "H", 0);
	}
}

/* Once the link is protected, nobody else plugs in, unplugs or types. */
static void ruxc_gip_accessory_in_the_clear(struct kunit *test)
{
	struct gip_link_test *t = gip_test_chatpad(test, false);
	int others;

	t->clear = true;
	gip_test_plug(t, 2, 7);
	GIP_FEED(t, 0x04, 0x22, 0x09, 1, 0xaa);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	ruxc_gip_protected(t->c);
	gip_test_heard(test, t, "S", 1);

	others = t->c->other_clients;
	GIP_KEY(t);
	GIP_FEED(t, 0x0b, 0x32, 5, 3, 2, 0, 4);		/* wants an ACK */
	GIP_FEED(t, 0x03, 0x22, 6, 4, 0, 0, 0, 0);
	gip_test_plug(t, 2, 8);
	GIP_FEED(t, 0x04, 0x22, 0x09, 1, 0xaa);
	GIP_FEED(t, 0x04, 0xf2, 0x05, 1, 3, 0xaa);
	gip_test_plug(t, 3, 7);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	KUNIT_EXPECT_EQ(test, t->c->other_clients, others + 7);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
	KUNIT_EXPECT_EQ(test, t->unplugs, 0);
	KUNIT_EXPECT_FALSE(test, t->c->accessories[2].announced);
	gip_test_heard(test, t, "", 0);

	t->clear = false;
	GIP_KEY(t);
	gip_test_heard(test, t, "H", 0);
}

static void ruxc_gip_chatpad_later(struct kunit *test)
{
	struct gip_link_test *t = gip_test_chatpad(test, true);

	t->start = RUXC_GIP_START_LATER;
	ruxc_gip_protected(t->c);
	GIP_KEY(t);
	gip_test_keepalive(t);
	gip_test_heard(test, t, "SSS", 0);
	/* Not with every packet of the controller. */
	t->start = RUXC_GIP_START_NOW;
	GIP_FEED(t, 0x03, 0x20, 0x02, 4, 0x86, 0, 0, 0);
	GIP_FEED(t, 0x1f, 0x00, 1, 1, 6);
	gip_test_heard(test, t, "", 0);

	/* The POWER packet fails: again at the next keep-alive. */
	t->fail_cmd = RUXC_GIP_POWER;
	gip_test_keepalive(t);
	GIP_KEY(t);
	gip_test_heard(test, t, "SXSX", 0);
	t->fail_cmd = 0;
	gip_test_keepalive(t);
	gip_test_heard(test, t, "S", 1);

	/* Announced again: what it held is released before the new start. */
	t->start = RUXC_GIP_START_LATER;
	gip_test_plug(t, 2, 7);
	gip_test_heard(test, t, "XS", 0);
	KUNIT_EXPECT_EQ(test, t->unplugs, 0);
	t->start = RUXC_GIP_START_NEVER;
	GIP_KEY(t);
	gip_test_heard(test, t, "S", 0);
	t->start = RUXC_GIP_START_NOW;
	GIP_KEY(t);
	gip_test_keepalive(t);
	gip_test_heard(test, t, "", 0);

	/* Another send that fails does not hold it up. */
	t = gip_test_chatpad(test, true);
	t->c->serial = RUXC_GIP_SERIAL_WAIT;
	t->fail_cmd = RUXC_GIP_EXTENDED;
	ruxc_gip_protected(t->c);
	gip_test_heard(test, t, "S", 1);
}

/* Switched on and off for its controller while it is plugged in. */
static void ruxc_gip_chatpad_switched(struct kunit *test)
{
	struct gip_link_test *t = gip_test_chatpad(test, true);
	int i;

	t->start = RUXC_GIP_START_LATER;
	ruxc_gip_protected(t->c);
	/* One that is not on is not stopped. */
	ruxc_gip_accessories_stop(t->c);
	gip_test_heard(test, t, "S", 0);
	for (i = 0; i < 2; i++) {
		t->start = RUXC_GIP_START_NOW;
		ruxc_gip_accessories_allowed(t->c);
		gip_test_heard(test, t, "S", 1);
		GIP_KEY(t);
		ruxc_gip_accessories_stop(t->c);
		ruxc_gip_accessories_stop(t->c);
		gip_test_heard(test, t, "HX", 0);
		/* What it goes on sending is not typed. */
		t->start = RUXC_GIP_START_LATER;
		GIP_KEY(t);
		gip_test_heard(test, t, "S", 0);
	}
	/* Not on a link that is not protected. */
	t->c->protected = false;
	ruxc_gip_accessories_allowed(t->c);
	gip_test_heard(test, t, "", 0);
}

/* One that has to wait does not hold up another, whatever its id. */
static void ruxc_gip_accessories_two(struct kunit *test)
{
	struct gip_link_test *t = gip_test_chatpad(test, true);

	gip_test_plug(t, 15, 7);
	GIP_FEED(t, 0x04, 0x2f, 0x09, 1, 0xaa);
	KUNIT_EXPECT_EQ(test, t->plugs, 2);
	t->later_id = 2;
	ruxc_gip_protected(t->c);
	KUNIT_EXPECT_STREQ(test, t->heard, "SS");
	KUNIT_EXPECT_EQ(test, t->plug_id, 15);
	KUNIT_EXPECT_EQ(test, t->c->accessories[1].power, RUXC_GIP_WANTED);
	KUNIT_EXPECT_EQ(test, t->c->accessories[14].power, RUXC_GIP_ON);
	GIP_KEY(t);
	GIP_FEED(t, 0x0b, 0x2f, 5, 3, 2, 0, 4);
	KUNIT_EXPECT_STREQ(test, t->heard, "SSSHS");
}

/* An accessory the driver does not want is never started. */
static void ruxc_gip_accessory_unwanted(struct kunit *test)
{
	struct gip_link_test *t = gip_test_chatpad(test, false);

	t->want = false;
	ruxc_gip_protected(t->c);
	gip_test_plug(t, 2, 7);
	GIP_FEED(t, 0x04, 0x22, 0x09, 1, 0xaa);
	gip_test_keepalive(t);
	GIP_KEY(t);
	gip_test_plug(t, 2, 7);
	gip_test_heard(test, t, "", 0);
	KUNIT_EXPECT_EQ(test, t->plugs, 1);
}

/* What is plugged into the simulated controller, through its script. */
static void ruxc_gip_accessory_sim(struct kunit *test)
{
	static const struct {
		enum ruxc_sim_plugged plugged;
		enum ruxc_gp_class class;
	} k[] = {
		{ RUXC_SIM_HEADSET, RUXC_GP_CLASS_HEADSET },
		{ RUXC_SIM_CHATPAD, RUXC_GP_CLASS_CHATPAD },
	};
	struct gip_link_test *t;
	bool chatpad;
	int i;

	for (i = 0; i < ARRAY_SIZE(k); i++) {
		chatpad = k[i].plugged == RUXC_SIM_CHATPAD;
		t = gip_test_new_leave(test, true, RUXC_SIM_LEAVE_NEVER);
		t->want = chatpad;
		t->sim->plugged = k[i].plugged;
		ruxc_gip_sim_start(t->sim);
		gip_test_run(t);
		KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
		KUNIT_EXPECT_EQ(test, t->plugs, 1);
		KUNIT_EXPECT_EQ(test, t->unplugs, 0);
		KUNIT_EXPECT_EQ(test, t->plug_id, 1);
		KUNIT_EXPECT_EQ(test, t->plug_len, 291);
		KUNIT_EXPECT_EQ(test, t->plug_class, k[i].class);
		KUNIT_EXPECT_EQ(test, t->hid.len,
				chatpad ? sizeof(sim_keyboard) : 0);
		if (chatpad)
			KUNIT_EXPECT_MEMEQ(test, t->hid_descriptor, sim_keyboard,
					   sizeof(sim_keyboard));
		/* A Chatpad is powered on with the encryption. */
		KUNIT_EXPECT_EQ(test, t->sim->plugged_starts, 0);
		ruxc_gip_protected(t->c);
		gip_test_run(t);
		KUNIT_EXPECT_EQ(test, t->sim->plugged_starts, chatpad);
		KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
		gip_test_run(t);
		KUNIT_EXPECT_STREQ(test, t->heard, chatpad ? "SHHVVHS" : "");
		KUNIT_EXPECT_EQ(test, t->sim->plugged_starts, 2 * chatpad);
		KUNIT_EXPECT_EQ(test, t->plugs, 2);
		KUNIT_EXPECT_EQ(test, t->unplugs, 1);
		KUNIT_EXPECT_EQ(test, t->sim->plugged_asked, 2);
		KUNIT_EXPECT_EQ(test, t->sim->error, 0);
		KUNIT_EXPECT_EQ(test, t->inputs, 10);
		KUNIT_EXPECT_EQ(test, t->refused, 0);
		KUNIT_EXPECT_EQ(test, t->c->chunk_errors, 0);
	}
}

/* ---- headset (ruxc_headset.c) ---- */

/* Run the timed steps of the headset until @until, 10 ms apart. */
static void gip_test_headset(struct gip_link_test *t, u64 until)
{
	for (; t->now <= until; t->now += 10) {
		ruxc_gip_headset_step(t->c, t->now);
		gip_test_run(t);
	}
}

/* A simulated controller with a headset on its jack. */
static void ruxc_gip_headset_jack(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new_leave(test, true,
						     RUXC_SIM_LEAVE_NEVER);
	const struct ruxc_hs_want want = {
		.set = RUXC_HS_SET_SPEAKER, .speaker = 42,
	};
	int n;

	t->sim->plugged = RUXC_SIM_HEADSET;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->c->headset.id, 1);
	/* Nothing is sent to it in the clear. */
	gip_test_headset(t, 100);
	KUNIT_EXPECT_EQ(test, t->c->headset.state, RUXC_HS_WAITING);
	KUNIT_EXPECT_FALSE(test, t->sim->headset_slept);
	ruxc_gip_protected(t->c);
	KUNIT_EXPECT_TRUE(test, t->c->headset_due);
	/* No room yet. */
	t->no_room = true;
	gip_test_headset(t, 200);
	KUNIT_EXPECT_EQ(test, t->c->headset.state, RUXC_HS_WAITING);
	t->no_room = false;
	gip_test_headset(t, 1000);
	KUNIT_EXPECT_STREQ(test, t->heard, "OL");
	KUNIT_EXPECT_EQ(test, t->sim->headset_starts, 1);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);
	KUNIT_EXPECT_EQ(test, t->level.speaker, 0xe4);

	GIP_FEED(t, 0x60, 0x21, 1, 6, 0, 0, 1, 2, 3, 4);
	GIP_FEED(t, 0x60, 0x21, 2, 2, 0, 0);		/* no samples */
	GIP_FEED(t, 0x60, 0x21, 2, 1, 0);
	GIP_FEED(t, 0x60, 0x22, 1, 6, 0, 0, 1, 2, 3, 4);	/* another id */
	GIP_FEED(t, 0x60, 0x01, 1, 6, 0, 0, 1, 2, 3, 4);	/* not internal */
	KUNIT_EXPECT_STREQ(test, t->heard, "OLM");
	KUNIT_EXPECT_MEMEQ(test, t->typed, ((const u8[]){ 1, 2, 3, 4 }), 4);
	/* Somebody else in the clear. */
	t->clear = true;
	GIP_FEED(t, 0x60, 0x21, 1, 6, 0, 0, 1, 2, 3, 4);
	GIP_FEED(t, 0x08, 0x21, 1, 8, 3, 0x84, 0x80, 0xb2, 0xe4, 0x80, 0, 0);
	t->clear = false;
	gip_test_headset(t, 1100);
	KUNIT_EXPECT_STREQ(test, t->heard, "OLM");

	ruxc_gip_headset_want(t->c, &want);
	gip_test_headset(t, 1200);
	KUNIT_EXPECT_STREQ(test, t->heard, "OLML");
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 1);
	KUNIT_EXPECT_EQ(test, t->level.speaker, 0x80 | 42);

	/* Its script unplugs it and plugs it in again. */
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
	gip_test_run(t);
	KUNIT_EXPECT_STREQ(test, t->heard, "OLMLF");
	gip_test_headset(t, 2000);
	KUNIT_EXPECT_STREQ(test, t->heard, "OLMLFOL");
	KUNIT_EXPECT_EQ(test, t->level.speaker, 0xe4);

	/* An announce of the same one: it may have restarted. */
	ruxc_sim_plug_in(t->sim);
	gip_test_run(t);
	KUNIT_EXPECT_STREQ(test, t->heard, "OLMLFOLF");
	gip_test_headset(t, 3000);
	KUNIT_EXPECT_STREQ(test, t->heard, "OLMLFOLFOL");
	KUNIT_EXPECT_EQ(test, t->plugs, 2);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);

	/* A second one is not used, nor missed. */
	n = t->nsent;
	gip_test_plug(t, 2, 7);
	ruxc_gip_headset_found(t->c, 2, 0, 0, NULL, 0);
	GIP_FEED(t, 0x03, 0x22, 6, 4, 0, 0, 0, 0);
	KUNIT_EXPECT_EQ(test, t->nsent, n + 1);		/* identify request */
	KUNIT_EXPECT_STREQ(test, t->heard, "OLMLFOLFOL");
	KUNIT_EXPECT_EQ(test, t->c->headset.id, 1);
}

/* A headset that is paired itself: its format first, then the handshake. */
static void ruxc_gip_headset_own(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);
	int i, auth = -1, on = -1;

	t->sim->model = RUXC_SIM_OWN_HEADSET;
	t->sim->headset_mute = true;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_EXPECT_FALSE(test, t->c->gamepad);
	KUNIT_EXPECT_EQ(test, t->c->headset.state, RUXC_HS_WAITING);
	/* Keep-alive and STATUS do not start the handshake before that. */
	gip_test_keepalive(t);
	GIP_FEED(t, 0x03, 0x20, 1, 4, 0x80, 0, 0, 0);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFIED);

	gip_test_headset(t, 240);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_IDENTIFIED);
	KUNIT_EXPECT_EQ(test, t->sim->headset_starts, 1);
	gip_test_headset(t, 5000);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->keys, 1);
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 1);
	KUNIT_EXPECT_EQ(test, t->sim->headset_starts, 7);
	KUNIT_EXPECT_STREQ(test, t->heard, "");
	for (i = 0; i < t->nsent && i < ARRAY_SIZE(t->sent); i++) {
		KUNIT_EXPECT_NE(test, t->sent[i][0], RUXC_GIP_LED);
		if (auth < 0 && t->sent[i][0] == RUXC_GIP_AUTH)
			auth = i;
		if (on < 0 && t->sent[i][0] == RUXC_GIP_POWER &&
		    !t->sent[i][4])
			on = i;
	}
	KUNIT_EXPECT_GE(test, on, 0);
	KUNIT_EXPECT_GT(test, auth, on);

	ruxc_gip_protected(t->c);
	gip_test_headset(t, 5100);
	KUNIT_EXPECT_STREQ(test, t->heard, "O");
	/* It has controls of its own: no volume is set. */
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);
	GIP_FEED(t, 0x60, 0x20, 1, 6, 0, 0, 1, 2, 3, 4);
	t->clear = true;
	GIP_FEED(t, 0x60, 0x20, 1, 6, 0, 0, 1, 2, 3, 4);
	KUNIT_EXPECT_STREQ(test, t->heard, "OM");
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
}

/* One that is paired itself and fails every exchange until none is left. */
static struct gip_link_test *gip_test_headset_fails(struct kunit *test,
						    bool needs_key)
{
	struct gip_link_test *t = gip_test_new(test, true);
	int i;

	t->c->link.auth_must_fail = true;
	t->sim->model = RUXC_SIM_OWN_HEADSET;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	t->c->headset.needs_key = needs_key;
	gip_test_headset(t, 1000);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
	for (i = 0; i < 3; i++) {
		KUNIT_EXPECT_STREQ(test, t->heard, "");
		KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);
		KUNIT_EXPECT_GT(test, ruxc_gip_auth_step(t->c), 0);
		t->c->auth_moved -= msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS) + 1;
		ruxc_gip_auth_step(t->c);
		gip_test_run(t);
	}
	KUNIT_EXPECT_TRUE(test, t->c->auth_given_up);
	KUNIT_EXPECT_FALSE(test, t->c->auth_late);
	gip_test_headset(t, 1100);
	return t;
}

/* It plays in the clear then, with its microphone off. */
static void ruxc_gip_headset_keyless(struct kunit *test)
{
	struct gip_link_test *t = gip_test_headset_fails(test, false);
	const struct ruxc_hs_want want = {
		.set = 0xf, .speaker = 42, .mic = 100,
	};
	int i;

	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);
	KUNIT_EXPECT_EQ(test, t->heard[0], 'O');
	/* It was told once that its microphone is off, and says so. */
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 1);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volume.flags, 0x85);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volume.speaker, 0xe4);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volume.mic, 0x80);
	KUNIT_EXPECT_EQ(test, t->level.mic, 0);
	for (i = 0; i < t->nsent && i < ARRAY_SIZE(t->sent); i++)
		KUNIT_EXPECT_NE(test, t->sent[i][0], RUXC_GP_CMD_RUMBLE);

	/* What it sends all the same is dropped, as what programs want. */
	t->clear = true;
	GIP_FEED(t, 0x60, 0x20, 1, 6, 0, 0, 1, 2, 3, 4);
	ruxc_gip_headset_want(t->c, &want);
	gip_test_headset(t, 1200);
	KUNIT_EXPECT_NULL(test, strchr(t->heard, 'M'));
	KUNIT_EXPECT_EQ(test, t->sim->headset_volume.flags, 0x85);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volume.speaker, 0x80 | 42);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volume.mic, 0x80);
	KUNIT_EXPECT_EQ(test, t->keys, 0);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
}

/* One that is paired itself, given up while its last exchange stands still. */
static struct gip_link_test *gip_test_headset_stalls(struct kunit *test,
						     bool protected)
{
	struct gip_link_test *t = gip_test_new(test, true);
	int i;

	t->sim->model = RUXC_SIM_OWN_HEADSET;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	/* Up to its first exchange, whose answer is not handled. */
	for (i = 0; i < 1000 && !t->c->auth_attempts; i++, t->now += 10) {
		ruxc_gip_headset_step(t->c, t->now);
		if (!t->c->auth_attempts)
			gip_test_run(t);
	}
	KUNIT_ASSERT_EQ(test, t->c->auth_attempts, 1);
	if (protected)
		ruxc_gip_protected(t->c);
	for (i = 0; i < 3; i++) {
		/* The answers to the first two attempts are lost. */
		if (i < 2)
			t->qcount = 0;
		KUNIT_EXPECT_STREQ(test, t->heard, "");
		KUNIT_EXPECT_FALSE(test, t->c->auth_given_up);
		t->c->auth_moved -= msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS) + 1;
		ruxc_gip_auth_step(t->c);
	}
	KUNIT_ASSERT_TRUE(test, t->c->auth_given_up);
	return t;
}

/* Nothing starts before the last exchange has stood still long enough. */
static void ruxc_gip_headset_stalled(struct kunit *test)
{
	struct gip_link_test *t = gip_test_headset_stalls(test, false);

	KUNIT_ASSERT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);
	KUNIT_ASSERT_TRUE(test, t->c->auth_late);
	t->qcount = 0;
	gip_test_headset(t, t->now + 1000);
	KUNIT_EXPECT_STREQ(test, t->heard, "");
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);

	t->c->auth_moved -= msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS) + 1;
	ruxc_gip_auth_step(t->c);
	KUNIT_EXPECT_FALSE(test, t->c->auth_late);
	gip_test_headset(t, t->now + 100);
	KUNIT_EXPECT_EQ(test, t->heard[0], 'O');
	KUNIT_EXPECT_FALSE(test, t->c->headset.microphone);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 1);
	KUNIT_EXPECT_EQ(test, t->keys, 0);
}

/* It ends well after all: an ordinary headset, with its microphone. */
static void ruxc_gip_headset_late(struct kunit *test)
{
	struct gip_link_test *t = gip_test_headset_stalls(test, false);

	KUNIT_ASSERT_TRUE(test, t->c->auth_late);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->keys, 1);
	/* Not before the link is encrypted. */
	gip_test_headset(t, t->now + 100);
	KUNIT_EXPECT_STREQ(test, t->heard, "");
	ruxc_gip_protected(t->c);
	gip_test_headset(t, t->now + 1000);
	KUNIT_EXPECT_EQ(test, t->heard[0], 'O');
	KUNIT_EXPECT_TRUE(test, t->c->headset.microphone);
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);
	GIP_FEED(t, 0x60, 0x20, 1, 6, 0, 0, 1, 2, 3, 4);
	KUNIT_EXPECT_NOT_NULL(test, strchr(t->heard, 'M'));
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
}

/* A link that was encrypted before is not used in the clear. */
static void ruxc_gip_headset_encrypted(struct kunit *test)
{
	struct gip_link_test *t = gip_test_headset_stalls(test, true);

	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
	t->qcount = 0;
	gip_test_headset(t, t->now + 5000);
	KUNIT_EXPECT_STREQ(test, t->heard, "");
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);
}

/* One of those that play nothing without authentication stays off. */
static void ruxc_gip_headset_needs_key(struct kunit *test)
{
	struct gip_link_test *t = gip_test_headset_fails(test, true);

	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
	KUNIT_EXPECT_STREQ(test, t->heard, "");
	KUNIT_EXPECT_EQ(test, t->sim->headset_volumes, 0);
}

/* One without a usable format is still authenticated. */
static void ruxc_gip_headset_mismatch(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);

	t->sim->model = RUXC_SIM_OWN_HEADSET;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	t->c->headset.n_formats = 0;
	gip_test_headset(t, 10);
	KUNIT_EXPECT_EQ(test, t->c->headset.state, RUXC_HS_FAILED);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_authenticated(t->c));
	ruxc_gip_protected(t->c);
	gip_test_headset(t, 2000);
	KUNIT_EXPECT_STREQ(test, t->heard, "");
}

static void ruxc_gip_sample_frames(struct kunit *test)
{
	static const u8 two[] = {
		0x60, 0x21, 1, 4, 0, 0, 1, 2, 0x60, 0x21, 2, 2, 0, 0,
	};
	static const u8 mixed[] = {
		0x60, 0x21, 1, 4, 0, 0, 1, 2, 0x1f, 0x20, 2, 1, 6,
	};
	static const struct ruxc_hs_formats f = { .in = 9, .out = 0x10 };
	u8 *play, *out;
	const u8 *d;
	int i, n;

	KUNIT_EXPECT_TRUE(test, ruxc_gip_only_samples(two, sizeof(two), 1));
	KUNIT_EXPECT_FALSE(test, ruxc_gip_only_samples(two, sizeof(two), 2));
	KUNIT_EXPECT_FALSE(test, ruxc_gip_only_samples(two, 0, 1));
	KUNIT_EXPECT_FALSE(test, ruxc_gip_only_samples(two, sizeof(two) - 1,
						       1));
	KUNIT_EXPECT_FALSE(test, ruxc_gip_only_samples(mixed, sizeof(mixed),
						       1));

	/* A packet of 48 kHz stereo, and what the simulation records. */
	play = kunit_kzalloc(test, 1600, GFP_KERNEL);
	out = kunit_kzalloc(test, 1700, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, play);
	KUNIT_ASSERT_NOT_NULL(test, out);
	for (i = 0; i < 1536; i++)
		out[i] = i / 4;		/* the frame number, both channels */
	n = ruxc_gip_encode(play, 1600, RUXC_GIP_AUDIO, 0x21, 7, -1, out,
			    1536);
	KUNIT_ASSERT_EQ(test, n, 6 + 1536);
	n = ruxc_gip_sim_microphone(&f, 1, play, n, out, 400);
	KUNIT_ASSERT_EQ(test, n, 8 + 384);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_only_samples(out, n, 1));
	d = out + 8;
	for (i = 0; i < 192; i++)
		KUNIT_EXPECT_EQ(test, d[2 * i], (u8)(2 * i));
	KUNIT_EXPECT_LT(test, ruxc_gip_sim_microphone(&f, 0, play, 1542, out,
						      400), 0);

	n = ruxc_audio_frame(out, 3, out, true, play, 1542, out, 1700);
	KUNIT_EXPECT_EQ(test, n, 56 + 1542);
	KUNIT_EXPECT_EQ(test, out[2], 2);
	KUNIT_EXPECT_EQ(test, out[3], 2);
	KUNIT_EXPECT_EQ(test, out[29], 0x42);
}

/* An identify reply with these class names; returns its length. */
static size_t gp_test_classes(u8 *d, size_t size, const char *const *names,
			      int count)
{
	size_t n = 33;
	int i;

	memset(d, 0, size);
	d[16 + 10] = 16;
	d[32] = count;
	for (i = 0; i < count; i++) {
		put_unaligned_le16(strlen(names[i]), d + n);
		memcpy(d + n + 2, names[i], strlen(names[i]));
		n += 2 + strlen(names[i]);
	}
	return n;
}

static void ruxc_gp_classes(struct kunit *test)
{
	static const struct {
		const char *name;
		enum ruxc_gp_class class;
		const char *shown;
	} k[] = {
		{ "Windows.Xbox.Input.Gamepad", RUXC_GP_CLASS_GAMEPAD, "gamepad" },
		{ "Windows.Xbox.Input.Headset", RUXC_GP_CLASS_HEADSET, "headset" },
		{ "Windows.Xbox.Input.Chatpad", RUXC_GP_CLASS_CHATPAD, "Chatpad" },
		{ "MadCatz.Xbox.Guitar.Stratocaster",
		  RUXC_GP_CLASS_STRATOCASTER, "guitar" },
		{ "PDP.Xbox.Guitar.Jaguar", RUXC_GP_CLASS_JAGUAR, "guitar" },
		{ "MadCatz.Xbox.Drums.Glam", RUXC_GP_CLASS_DRUMS, "drum kit" },
		{ "Windows.Xbox.Input.ArcadeStick",
		  RUXC_GP_CLASS_ARCADE_STICK, "arcade stick" },
		{ "Microsoft.Xbox.Input.ArcadeStick",
		  RUXC_GP_CLASS_ARCADE_STICK, "arcade stick" },
		{ "Windows.Xbox.Input.Wheel", RUXC_GP_CLASS_WHEEL, "racing wheel" },
		{ "Microsoft.Xbox.Input.Wheel", RUXC_GP_CLASS_WHEEL, "racing wheel" },
		{ "Logi.Xbox.Input.TrueForceWheel",
		  RUXC_GP_CLASS_TRUEFORCE, "racing wheel" },
		{ "Windows.Xbox.Input.Game", RUXC_GP_CLASS_OTHER,
		  "unknown device class" },
	};
	const char *names[3];
	struct ruxc_gp_features f;
	u8 d[160];
	size_t n;
	int i;

	for (i = 0; i < ARRAY_SIZE(k); i++) {
		n = gp_test_classes(d, sizeof(d), &k[i].name, 1);
		KUNIT_EXPECT_EQ_MSG(test, ruxc_gp_class(d, n), k[i].class,
				    "%s", k[i].name);
		KUNIT_EXPECT_STREQ(test, ruxc_gp_class_name(k[i].class),
				   k[i].shown);
		/* Cut short. */
		KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, n - 1),
				RUXC_GP_CLASS_OTHER);
	}
	/* The first known one; for a gamepad, any. */
	names[0] = "Some.Other";
	names[1] = "Windows.Xbox.Input.Headset";
	names[2] = "Windows.Xbox.Input.Gamepad";
	n = gp_test_classes(d, sizeof(d), names, 3);
	KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, n), RUXC_GP_CLASS_HEADSET);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_identify(d, n, &f));
	/* Damage after a readable one does not matter. */
	KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, n - 5), RUXC_GP_CLASS_HEADSET);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_identify(d, n - 5, &f));
	KUNIT_EXPECT_EQ(test, ruxc_gp_class(d, 0), RUXC_GP_CLASS_OTHER);
}

/* ---- Chatpad ---- */

static void ruxc_gp_hid_cases(struct kunit *test)
{
	static const u8 good[] = { 11, 9, 0x21, 0x11, 1, 33, 1, 0x22, 2, 0,
				   0xaa, 0xbb };
	static const struct {
		u8 at, value;
	} bad[] = {
		{ 32, 9 },	/* no report descriptor */
		{ 32, 0 },
		{ 32, 12 },	/* longer than the reply */
		{ 33, 8 },	/* too small a descriptor */
		{ 38, 2 },	/* two class descriptors, or none */
		{ 38, 0 },
		{ 30, 0 },	/* no such field, or outside */
		{ 31, 0xff },
	};
	struct ruxc_gp_hid hid;
	u8 d[32 + sizeof(good)] = { };
	u8 *exact;
	int i;

	d[30] = 16;
	memcpy(d + 32, good, sizeof(good));
	KUNIT_ASSERT_EQ(test, ruxc_gp_hid(d, sizeof(d), &hid), 0);
	KUNIT_EXPECT_EQ(test, hid.country, 33);
	KUNIT_EXPECT_EQ(test, hid.len, 2);
	KUNIT_EXPECT_PTR_EQ(test, hid.descriptor, (const u8 *)d + 42);

	/* Cut short anywhere; a buffer of that size shows a read beyond it. */
	for (i = 0; i < sizeof(d); i++) {
		exact = kunit_kmalloc(test, max(i, 1), GFP_KERNEL);
		KUNIT_ASSERT_NOT_NULL(test, exact);
		memcpy(exact, d, i);
		KUNIT_EXPECT_EQ_MSG(test, ruxc_gp_hid(exact, i, &hid), -EINVAL,
				    "%d bytes", i);
	}
	for (i = 0; i < ARRAY_SIZE(bad); i++) {
		u8 was = d[bad[i].at];

		d[bad[i].at] = bad[i].value;
		KUNIT_EXPECT_EQ_MSG(test, ruxc_gp_hid(d, sizeof(d), &hid),
				    -EINVAL, "case %d", i);
		d[bad[i].at] = was;
	}
	KUNIT_EXPECT_EQ(test, ruxc_gp_hid(d, sizeof(d), &hid), 0);
}

/* One a second, after eight one a minute. */
static void ruxc_gp_keyboard_rate(struct kunit *test)
{
	struct ruxc_gp_keyboards k = { };
	u64 now = 5;
	int i;

	KUNIT_EXPECT_TRUE(test, ruxc_gp_keyboard_take(&k, now));
	for (i = 1; i < RUXC_GP_KEYBOARDS_QUICK; i++) {
		KUNIT_EXPECT_FALSE(test, ruxc_gp_keyboard_take(&k, now));
		KUNIT_EXPECT_FALSE(test, ruxc_gp_keyboard_take(&k, now + 999));
		now += 1000;
		KUNIT_EXPECT_TRUE(test, ruxc_gp_keyboard_take(&k, now));
	}
	/* One that keeps asking gets one a minute, for as long as it does. */
	for (i = 1; i <= 600; i++)
		KUNIT_EXPECT_EQ(test, ruxc_gp_keyboard_take(&k, now + i * 1000),
				i % 60 == 0);
	now += 600000;
	/* Nobody asked for a minute: quick again. */
	KUNIT_EXPECT_FALSE(test, ruxc_gp_keyboard_take(&k, now + 1));
	KUNIT_EXPECT_TRUE(test, ruxc_gp_keyboard_take(&k, now + 60001));
	KUNIT_EXPECT_FALSE(test, ruxc_gp_keyboard_take(&k, now + 61000));
	KUNIT_EXPECT_TRUE(test, ruxc_gp_keyboard_take(&k, now + 61001));
}

/* ---- rumble of one pad; times in ms ---- */

#define MOTORS(l, r, lt, rt)	((struct ruxc_gp_motors){ l, r, lt, rt })
#define RUMBLE_SENDS(t, f, p, at, l, r, lt, rt) \
	KUNIT_EXPECT_TRUE(test, \
			  rumble_sends(t, f, p, at, MOTORS(l, r, lt, rt)))
#define RUMBLE_QUIET(t, f, p, at) \
	KUNIT_EXPECT_EQ(test, rumble_waits(t, f, p, at), -1)
#define RUMBLE_WAITS(t, f, p, at, ms) \
	KUNIT_EXPECT_EQ(test, rumble_waits(t, f, p, at), ms)

static const struct ruxc_gp_rumble_files plain = { .strength = 100 };
static const struct ruxc_gp_rumble_files follow = {
	.strength = 100, .follow = true,
};

static const s32 rest[2];

/* Whether @m is due at @at; then it goes out. */
static bool rumble_sends(struct ruxc_gp_rumble *t,
			 const struct ruxc_gp_rumble_files *files,
			 const s32 *pulled, u64 at, struct ruxc_gp_motors m)
{
	struct ruxc_gp_motors motors;
	u64 wait;

	if (!ruxc_gp_rumble_poll(t, files, pulled, at * NSEC_PER_MSEC, &wait,
				 &motors) || wait ||
	    !ruxc_gp_motors_equal(&motors, &m))
		return false;
	ruxc_gp_rumble_sent(t, &motors, true, at * NSEC_PER_MSEC);
	return true;
}

/* How long to wait at @at: 0 for something due, -1 for nothing to do. */
static int rumble_waits(struct ruxc_gp_rumble *t,
			const struct ruxc_gp_rumble_files *files,
			const s32 *pulled, u64 at)
{
	struct ruxc_gp_motors motors;
	u64 wait;

	if (!ruxc_gp_rumble_poll(t, files, pulled, at * NSEC_PER_MSEC, &wait,
				 &motors))
		return -1;
	return div_u64(wait, NSEC_PER_MSEC);
}

static void ruxc_gp_rumble_rate(struct kunit *test)
{
	static const struct ruxc_gp_rumble_files weaker = { .strength = 30 };
	static const struct ruxc_gp_rumble_files mute = { .strength = 0 };
	struct ruxc_gp_rumble t = { };

	RUMBLE_QUIET(&t, &plain, rest, 0);
	ruxc_gp_rumble_request(&t, 0xffff, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_rumble_running(&t));
	RUMBLE_SENDS(&t, &plain, rest, 100, 100, 0, 0, 0);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_rumble_running(&t));
	RUMBLE_QUIET(&t, &plain, rest, 101);
	/* The same again: sent once. */
	ruxc_gp_rumble_request(&t, 0xffff, 0);
	RUMBLE_QUIET(&t, &plain, rest, 102);
	/* Two requests within the gap: only the last one, after it. */
	ruxc_gp_rumble_request(&t, 0, 0xffff);
	ruxc_gp_rumble_request(&t, 0, 0x8000);
	RUMBLE_WAITS(&t, &plain, rest, 104, 6);
	RUMBLE_SENDS(&t, &plain, rest, 110, 0, 50, 0, 0);
	/* Back to the sent levels before the gap: nothing to send. */
	ruxc_gp_rumble_request(&t, 0, 0xffff);
	ruxc_gp_rumble_request(&t, 0, 0x8000);
	RUMBLE_QUIET(&t, &plain, rest, 111);
	ruxc_gp_rumble_request(&t, 0, 0);
	RUMBLE_SENDS(&t, &plain, rest, 200, 0, 0, 0, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_rumble_running(&t));

	/* At a lower strength; a new one counts at once. */
	ruxc_gp_rumble_request(&t, 0xffff, 0x0300);
	RUMBLE_SENDS(&t, &weaker, rest, 300, 30, 1, 0, 0);
	RUMBLE_SENDS(&t, &plain, rest, 400, 100, 1, 0, 0);
	RUMBLE_SENDS(&t, &mute, rest, 500, 0, 0, 0, 0);
	KUNIT_EXPECT_EQ(test, ruxc_gp_scaled(100, 35), 35);
	KUNIT_EXPECT_EQ(test, ruxc_gp_scaled(1, 1), 1);
	KUNIT_EXPECT_EQ(test, ruxc_gp_scaled(0, 50), 0);
}

/* A failed send is tried again, but not for ever. */
static void ruxc_gp_rumble_failures(struct kunit *test)
{
	struct ruxc_gp_motors on = MOTORS(100, 0, 0, 0);
	struct ruxc_gp_rumble t = { };
	int i;

	ruxc_gp_rumble_request(&t, 0xffff, 0);
	for (i = 0; i < RUXC_GP_RUMBLE_TRIES; i++) {
		RUMBLE_WAITS(&t, &plain, rest, 10 + 10 * i, 0);
		ruxc_gp_rumble_sent(&t, &on, false,
				    (10 + 10 * i) * NSEC_PER_MSEC);
		/* The pad may have it, or run an earlier level. */
		KUNIT_EXPECT_TRUE(test, ruxc_gp_rumble_running(&t));
	}
	/* Slower then, but not given up: it may be the stop. */
	RUMBLE_WAITS(&t, &plain, rest, 31, 999);
	RUMBLE_WAITS(&t, &plain, rest, 1030, 0);
	ruxc_gp_rumble_sent(&t, &on, false, 1030 * NSEC_PER_MSEC);
	RUMBLE_WAITS(&t, &plain, rest, 1031, 999);

	/* Back to what it had before: it may not have that any more. */
	ruxc_gp_rumble_request(&t, 0, 0);
	RUMBLE_WAITS(&t, &plain, rest, 1040, 0);
	/* The same level asked for anew: tried at once. */
	ruxc_gp_rumble_request(&t, 0xffff, 0);
	RUMBLE_SENDS(&t, &plain, rest, 1040, 100, 0, 0, 0);
	RUMBLE_QUIET(&t, &plain, rest, 2000);

	/* The gap counts from the end of a failed send too. */
	ruxc_gp_rumble_request(&t, 0, 0);
	ruxc_gp_rumble_sent(&t, &MOTORS(0, 0, 0, 0), false,
			    3000 * NSEC_PER_MSEC);
	RUMBLE_WAITS(&t, &plain, rest, 3005, 5);
	RUMBLE_SENDS(&t, &plain, rest, 3010, 0, 0, 0, 0);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_rumble_running(&t));
}

/* The main motor test replaces the game until the game changes. */
static void ruxc_gp_rumble_test_main(struct kunit *test)
{
	static const struct ruxc_gp_rumble_files ask = {
		.strength = 100, .test = true,
	}, weaker = { .strength = 10 };
	struct ruxc_gp_rumble t = { };

	ruxc_gp_rumble_request(&t, 0xffff, 0xffff);
	RUMBLE_SENDS(&t, &plain, rest, 0, 100, 100, 0, 0);
	ruxc_gp_rumble_tests(&t, &ask, 100 * NSEC_PER_MSEC);
	/* Not scaled by the strength. */
	RUMBLE_SENDS(&t, &weaker, rest, 100, 50, 50, 0, 0);
	RUMBLE_WAITS(&t, &plain, rest, 101, RUXC_GP_TEST_MS - 1);
	RUMBLE_SENDS(&t, &plain, rest, 100 + RUXC_GP_TEST_MS, 0, 0, 0, 0);
	RUMBLE_QUIET(&t, &plain, rest, 5000);

	/* The game changes its rumble during the test: the test is over. */
	ruxc_gp_rumble_tests(&t, &ask, 6000 * NSEC_PER_MSEC);
	RUMBLE_SENDS(&t, &plain, rest, 6000, 50, 50, 0, 0);
	ruxc_gp_rumble_request(&t, 0x8000, 0);
	RUMBLE_SENDS(&t, &plain, rest, 6100, 50, 0, 0, 0);
	RUMBLE_QUIET(&t, &plain, rest, 6000 + RUXC_GP_TEST_MS);
	ruxc_gp_rumble_clear(&t);
	RUMBLE_SENDS(&t, &plain, rest, 7000, 0, 0, 0, 0);
	/* One that could not be sent in time is not sent late. */
	ruxc_gp_rumble_tests(&t, &ask, 8000 * NSEC_PER_MSEC);
	RUMBLE_QUIET(&t, &plain, rest, 8000 + RUXC_GP_TEST_MS);
}

/* The trigger motor test runs beside the game. */
static void ruxc_gp_rumble_test_triggers(struct kunit *test)
{
	struct ruxc_gp_rumble_files ask = {
		.strength = 100, .triggers = true, .left = 60, .ms = 1000,
	};
	static const s32 pulled[2] = { 1023, 1023 };
	struct ruxc_gp_rumble t = { };

	ruxc_gp_rumble_request(&t, 0xffff, 0);
	RUMBLE_SENDS(&t, &plain, rest, 0, 100, 0, 0, 0);
	/* Instead of following the triggers. */
	ruxc_gp_rumble_tests(&t, &ask, 100 * NSEC_PER_MSEC);
	RUMBLE_SENDS(&t, &follow, pulled, 100, 100, 0, 60, 0);
	/* A new one replaces it, with its own time. */
	ask.left = 0;
	ask.right = 30;
	ask.ms = 500;
	ruxc_gp_rumble_tests(&t, &ask, 900 * NSEC_PER_MSEC);
	RUMBLE_SENDS(&t, &follow, pulled, 900, 100, 0, 0, 30);
	RUMBLE_WAITS(&t, &follow, pulled, 1000, 400);
	RUMBLE_SENDS(&t, &plain, pulled, 1400, 100, 0, 0, 0);
	/* 0 and 0 stops at once. */
	ask.left = 10;
	ask.ms = 5000;
	ruxc_gp_rumble_tests(&t, &ask, 2000 * NSEC_PER_MSEC);
	RUMBLE_SENDS(&t, &plain, rest, 2000, 100, 0, 10, 30);
	ask.left = 0;
	ask.right = 0;
	ruxc_gp_rumble_tests(&t, &ask, 2100 * NSEC_PER_MSEC);
	RUMBLE_SENDS(&t, &plain, rest, 2100, 100, 0, 0, 0);

	/* Both tests: the one that ends first is waited for. */
	ask.left = 10;
	ask.ms = 100;
	ask.test = true;
	ruxc_gp_rumble_tests(&t, &ask, 3000 * NSEC_PER_MSEC);
	RUMBLE_SENDS(&t, &plain, rest, 3000, 50, 50, 10, 0);
	RUMBLE_WAITS(&t, &plain, rest, 3010, 90);
	RUMBLE_SENDS(&t, &plain, rest, 3100, 50, 50, 0, 0);
	RUMBLE_WAITS(&t, &plain, rest, 3100, RUXC_GP_TEST_MS - 100);
	ruxc_gp_rumble_clear(&t);
	RUMBLE_SENDS(&t, &plain, rest, 3200, 0, 0, 0, 0);
}

static void ruxc_gp_rumble_follow(struct kunit *test)
{
	struct ruxc_gp_rumble t = { };
	s32 pulled[2] = { 512, 1023 };

	ruxc_gp_rumble_request(&t, 0xffff, 0x8000);
	RUMBLE_SENDS(&t, &follow, pulled, 0, 100, 50, 50, 100);
	/* Small movements are not sent, a released trigger always is. */
	pulled[0] = 600;
	RUMBLE_QUIET(&t, &follow, pulled, 100);
	pulled[0] = 700;
	RUMBLE_SENDS(&t, &follow, pulled, 100, 100, 50, 68, 100);
	pulled[1] = 0;
	RUMBLE_SENDS(&t, &follow, pulled, 200, 100, 50, 68, 0);
	/* Turned off and on during the rumble. */
	RUMBLE_SENDS(&t, &plain, pulled, 300, 100, 50, 0, 0);
	RUMBLE_SENDS(&t, &follow, pulled, 400, 100, 50, 68, 0);
	/* The game stops: so do the trigger motors. */
	ruxc_gp_rumble_request(&t, 0, 0);
	RUMBLE_SENDS(&t, &follow, pulled, 500, 0, 0, 0, 0);
	pulled[0] = 1023;
	RUMBLE_QUIET(&t, &follow, pulled, 600);

	/* Weak rumble can still start on a trigger pulled later. */
	KUNIT_EXPECT_TRUE(test, ruxc_gp_trigger_moved(5, 0, 5));
	KUNIT_EXPECT_FALSE(test, ruxc_gp_trigger_moved(5, 5, 4));
	KUNIT_EXPECT_FALSE(test, ruxc_gp_trigger_moved(1, 0, 1));
	KUNIT_EXPECT_TRUE(test, ruxc_gp_trigger_moved(100, 3, 0));
}

/* The battery byte of STATUS: every level, charge state and kind. */
static void ruxc_gp_battery_cases(struct kunit *test)
{
	static const int levels[] = {
		POWER_SUPPLY_CAPACITY_LEVEL_LOW,
		POWER_SUPPLY_CAPACITY_LEVEL_NORMAL,
		POWER_SUPPLY_CAPACITY_LEVEL_HIGH,
		POWER_SUPPLY_CAPACITY_LEVEL_FULL,
	};
	static const struct { int status, health; } charge[] = {
		{ POWER_SUPPLY_STATUS_DISCHARGING, POWER_SUPPLY_HEALTH_GOOD },
		{ POWER_SUPPLY_STATUS_CHARGING, POWER_SUPPLY_HEALTH_GOOD },
		{ POWER_SUPPLY_STATUS_UNKNOWN,
		  POWER_SUPPLY_HEALTH_UNSPEC_FAILURE },
		{ POWER_SUPPLY_STATUS_UNKNOWN, POWER_SUPPLY_HEALTH_UNKNOWN },
	};
	struct ruxc_gp_battery b, before;
	u8 p[4] = { };
	int i;

	/* Standard and rechargeable: 4 charge states by 4 levels each. */
	for (i = 0; i < 32; i++) {
		p[0] = 0x80 | (i >> 2 & 3) << 4 | (i & 16 ? 2 : 1) << 2 |
		       (i & 3);
		KUNIT_ASSERT_EQ(test, ruxc_gp_battery(&b, p, sizeof(p)), 0);
		KUNIT_EXPECT_EQ_MSG(test, b.level, levels[i & 3], "%#x", p[0]);
		KUNIT_EXPECT_EQ_MSG(test, b.status, charge[i >> 2 & 3].status,
				    "%#x", p[0]);
		KUNIT_EXPECT_EQ_MSG(test, b.health, charge[i >> 2 & 3].health,
				    "%#x", p[0]);
		KUNIT_EXPECT_TRUE(test, b.present);
		KUNIT_EXPECT_EQ(test, b.kind, i & 16 ?
				RUXC_GP_BATTERY_RECHARGEABLE :
				RUXC_GP_BATTERY_STANDARD);
	}

	/* No battery (USB power): the level bits mean nothing. */
	p[0] = 0x83;
	KUNIT_EXPECT_EQ(test, ruxc_gp_battery(&b, p, sizeof(p)), 0);
	KUNIT_EXPECT_FALSE(test, b.present);
	KUNIT_EXPECT_EQ(test, b.kind, RUXC_GP_BATTERY_NONE);
	KUNIT_EXPECT_EQ(test, b.status, POWER_SUPPLY_STATUS_NOT_CHARGING);
	KUNIT_EXPECT_EQ(test, b.level, POWER_SUPPLY_CAPACITY_LEVEL_UNKNOWN);

	/* Unknown kind; not connected. */
	p[0] = 0x8e;
	KUNIT_EXPECT_EQ(test, ruxc_gp_battery(&b, p, sizeof(p)), 0);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_battery_equal(&b,
						      &ruxc_gp_battery_unknown));
	p[0] = 0x06;
	KUNIT_EXPECT_EQ(test, ruxc_gp_battery(&b, p, sizeof(p)), 0);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_battery_equal(&b,
						      &ruxc_gp_battery_unknown));

	/* Too short: the reading is left alone. */
	p[0] = 0x99;
	KUNIT_EXPECT_EQ(test, ruxc_gp_battery(&b, p, sizeof(p)), 0);
	before = b;
	p[0] = 0x86;
	KUNIT_EXPECT_EQ(test, ruxc_gp_battery(&b, p, 3), -EINVAL);
	KUNIT_EXPECT_EQ(test, ruxc_gp_battery(&b, p, 0), -EINVAL);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_battery_equal(&b, &before));

	/* A change of any one value counts as a new reading. */
	b.status = POWER_SUPPLY_STATUS_DISCHARGING;
	KUNIT_EXPECT_FALSE(test, ruxc_gp_battery_equal(&b, &before));
	b = before;
	b.level = POWER_SUPPLY_CAPACITY_LEVEL_LOW;
	KUNIT_EXPECT_FALSE(test, ruxc_gp_battery_equal(&b, &before));
	b = before;
	b.health = POWER_SUPPLY_HEALTH_UNKNOWN;
	KUNIT_EXPECT_FALSE(test, ruxc_gp_battery_equal(&b, &before));
	b = before;
	b.kind = RUXC_GP_BATTERY_STANDARD;
	KUNIT_EXPECT_FALSE(test, ruxc_gp_battery_equal(&b, &before));
	b = before;
	b.present = false;
	KUNIT_EXPECT_FALSE(test, ruxc_gp_battery_equal(&b, &before));
}

/* Both STATUS forms of the shared fixtures: standard, high, discharging. */
static void ruxc_gp_fixtures_status(struct kunit *test)
{
	static const struct fx_case *const cases[] = {
		&fx_gip_status_battery, &fx_gip_status_battery_long,
	};
	struct ruxc_gp_battery b;
	struct ruxc_gip_hdr h;
	const u8 *p;
	int i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		const struct fx_step *s = &cases[i]->steps[0];

		KUNIT_ASSERT_EQ(test, s->op, FX_DEVICE);
		KUNIT_ASSERT_EQ(test, ruxc_gip_parse(s->data, s->len, &h, &p),
				s->len);
		KUNIT_EXPECT_EQ(test, h.cmd, RUXC_GIP_STATUS);
		KUNIT_ASSERT_EQ(test, ruxc_gp_battery(&b, p, h.len), 0);
		KUNIT_EXPECT_EQ(test, b.status,
				POWER_SUPPLY_STATUS_DISCHARGING);
		KUNIT_EXPECT_EQ(test, b.level,
				POWER_SUPPLY_CAPACITY_LEVEL_HIGH);
		KUNIT_EXPECT_EQ(test, b.health, POWER_SUPPLY_HEALTH_GOOD);
		KUNIT_EXPECT_TRUE(test, b.present);
	}
}

/* Guide light: only changes, the latest one, the gap, three tries. */
static void ruxc_gp_light_timer_cases(struct kunit *test)
{
	static const struct ruxc_gp_light off = { RUXC_GP_LIGHT_OFF, 0 };
	static const struct ruxc_gp_light on = { RUXC_GP_LIGHT_SOLID, 20 };
	static const struct ruxc_gp_light blink = {
		RUXC_GP_LIGHT_SLOW_BLINK, 47,
	};
	const u64 gap = RUXC_GP_LIGHT_GAP_NS, t0 = 1000;
	struct ruxc_gp_light_timer t;
	u64 wait, now;
	int i;

	/* The handshake set the default: nothing to send. */
	ruxc_gp_light_init(&t);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_light_poll(&t, t0, &wait));
	ruxc_gp_light_request(&t, on);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_light_poll(&t, t0, &wait));

	/* The first change goes out at once, and once. */
	ruxc_gp_light_request(&t, blink);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, t0, &wait));
	KUNIT_EXPECT_EQ(test, wait, 0);
	ruxc_gp_light_sent(&t, blink, true, t0);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_light_poll(&t, t0, &wait));

	/* Two more within the gap: the latest one, after it. */
	ruxc_gp_light_request(&t, on);
	ruxc_gp_light_request(&t, off);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, t0 + 10, &wait));
	KUNIT_EXPECT_EQ(test, wait, gap - 10);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, t0 + gap, &wait));
	KUNIT_EXPECT_EQ(test, wait, 0);
	KUNIT_EXPECT_EQ(test, t.wanted.mode, RUXC_GP_LIGHT_OFF);
	/* Back to what is lit; then the same mode, another brightness. */
	ruxc_gp_light_request(&t, blink);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_light_poll(&t, t0 + gap, &wait));
	t.wanted.brightness--;
	KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, t0 + gap, &wait));

	/* Failed sends: three tries with the gap, until a new request. */
	ruxc_gp_light_request(&t, off);
	now = t0 + gap;
	for (i = 0; i < 3; i++) {
		KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, now, &wait));
		KUNIT_EXPECT_EQ(test, wait, 0);
		ruxc_gp_light_sent(&t, off, false, now);
		/* A failed try starts the gap too; the third is the last. */
		KUNIT_EXPECT_EQ(test, ruxc_gp_light_poll(&t, now, &wait),
				i < 2);
		KUNIT_EXPECT_EQ(test, wait, i < 2 ? gap : 0);
		now += gap;
	}
	ruxc_gp_light_request(&t, off);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, now, &wait));
	/* The pad may have got a failed one: the old light is sent again. */
	ruxc_gp_light_request(&t, blink);
	KUNIT_EXPECT_TRUE(test, ruxc_gp_light_poll(&t, now, &wait));
	ruxc_gp_light_sent(&t, blink, true, now);
	KUNIT_EXPECT_FALSE(test, ruxc_gp_light_poll(&t, now, &wait));
}

/* The Guide light packets of the shared fixtures. */
static void ruxc_gp_fixtures_light(struct kunit *test)
{
	static const struct {
		const char *id;
		u8 seq;
		struct ruxc_gp_light light;
	} cases[] = {
		{ "gip.led-on", 3, { RUXC_GP_LIGHT_SOLID, 20 } },
		{ "gip.led-off", 4, { RUXC_GP_LIGHT_OFF, 0 } },
		{ "gip.led-on-max", 5,
		  { RUXC_GP_LIGHT_SOLID, RUXC_GP_LIGHT_MAX } },
	};
	u8 p[RUXC_GP_LIGHT_LEN], out[16];
	int i, n;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		ruxc_gp_light_payload(p, cases[i].light);
		n = ruxc_gip_encode(out, sizeof(out), RUXC_GIP_LED,
				    RUXC_GIP_OPT_INTERNAL, cases[i].seq, -1,
				    p, sizeof(p));
		fx_expect_host(test, cases[i].id, out, n);
	}
}

/* The light reaches the simulated pad, and only once authenticated. */
static void ruxc_gip_light_sent(struct kunit *test)
{
	static const struct ruxc_gp_light blink = {
		RUXC_GP_LIGHT_SLOW_BLINK, 47,
	};
	struct gip_link_test *t = gip_test_new(test, true);

	KUNIT_EXPECT_EQ(test, ruxc_gip_send_light(t->c, blink), -EAGAIN);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->sim->lights, 1);
	KUNIT_EXPECT_EQ(test, t->sim->light.mode, RUXC_GP_LIGHT_SOLID);
	KUNIT_EXPECT_EQ(test, t->sim->light.brightness, RUXC_GP_LIGHT_DEFAULT);

	KUNIT_EXPECT_EQ(test, ruxc_gip_send_light(t->c, blink), 0);
	KUNIT_EXPECT_EQ(test, t->sim->lights, 2);
	KUNIT_EXPECT_EQ(test, t->sim->light.mode, RUXC_GP_LIGHT_SLOW_BLINK);
	KUNIT_EXPECT_EQ(test, t->sim->light.brightness, 47);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
	/* Only the first LED command is answered with a STATUS. */
	KUNIT_EXPECT_EQ(test, t->qcount, 0);
}

/* Sent once, then dropped after the grace time; failed sends tried again. */
static void ruxc_off_timer_cases(struct kunit *test)
{
	const u64 grace = RUXC_OFF_GRACE_MS, retry = RUXC_OFF_RETRY_MS;
	struct ruxc_off_timer t;
	u64 wait = 0, now = 0;
	int i;

	ruxc_off_init(&t, 1000);
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, 1000, &wait), RUXC_OFF_SEND);
	ruxc_off_sent(&t, true, 1002);
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, 1002, &wait), RUXC_OFF_WAIT);
	KUNIT_EXPECT_EQ(test, wait, grace - 2);
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, 1000 + grace - 1, &wait),
			RUXC_OFF_WAIT);
	KUNIT_EXPECT_EQ(test, wait, 1);
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, 1000 + grace, &wait),
			RUXC_OFF_DROP);

	ruxc_off_init(&t, 0);
	for (i = 1; i <= RUXC_OFF_TRIES; i++) {
		KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, now, &wait),
				RUXC_OFF_SEND);
		ruxc_off_sent(&t, false, now);
		if (i < RUXC_OFF_TRIES) {
			KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, now, &wait),
					RUXC_OFF_WAIT);
			KUNIT_EXPECT_EQ(test, wait, retry);
		}
		now += retry;
	}
	/* It was never told: no use in waiting for it. */
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, now, &wait), RUXC_OFF_DROP);

	/* A slow failing send does not extend the time. */
	ruxc_off_init(&t, 0);
	ruxc_off_sent(&t, false, grace - 10);
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, grace - 10, &wait),
			RUXC_OFF_WAIT);
	KUNIT_EXPECT_EQ(test, wait, 10);
	KUNIT_EXPECT_EQ(test, ruxc_off_poll(&t, grace, &wait), RUXC_OFF_DROP);
}

/* Off after the time and not before; use and a changed setting restart it. */
static void ruxc_idle_time(struct kunit *test)
{
	const u64 minute = 60 * MSEC_PER_SEC, quarter = 15 * minute;
	struct ruxc_idle t = { };
	u64 wait = 0, now = 1000;

	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 15, false, now, &wait),
			RUXC_IDLE_WAIT);
	KUNIT_EXPECT_EQ(test, wait, quarter);
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 15, false, now + quarter - 1,
					     &wait), RUXC_IDLE_WAIT);
	KUNIT_EXPECT_EQ(test, wait, 1);
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 15, false, now + quarter,
					     &wait), RUXC_IDLE_OFF);
	now += quarter;
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 15, true, now, &wait),
			RUXC_IDLE_WAIT);
	KUNIT_EXPECT_EQ(test, wait, quarter);
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 15, false, now + quarter + 5,
					     &wait), RUXC_IDLE_OFF);

	/* Never, then switched on or shortened: the time starts then. */
	now += quarter;
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 0, false, now, &wait),
			RUXC_IDLE_NEVER);
	now += 100 * quarter;
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 0, false, now, &wait),
			RUXC_IDLE_NEVER);
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 15, false, now, &wait),
			RUXC_IDLE_WAIT);
	KUNIT_EXPECT_EQ(test, wait, quarter);
	now += quarter - 1;
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 1, false, now, &wait),
			RUXC_IDLE_WAIT);
	KUNIT_EXPECT_EQ(test, wait, minute);
	KUNIT_EXPECT_EQ(test, ruxc_idle_poll(&t, 1, false, now + minute,
					     &wait), RUXC_IDLE_OFF);
}

/* An input report of a gamepad that left this state. */
static bool idle_gamepad(struct ruxc_idle_controls *k,
			 const struct ruxc_gp_state *st)
{
	ruxc_idle_state(k, ruxc_gp_axes, RUXC_GP_AXES, true, st, true);
	return ruxc_idle_take(k);
}

static void ruxc_idle_keys_and_dpad(struct kunit *test)
{
	struct ruxc_idle_controls k = { };
	struct ruxc_gp_state st = { };

	KUNIT_EXPECT_FALSE(test, idle_gamepad(&k, &st));
	st.keys = BIT(3);
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	/* While it is down, without another report. */
	KUNIT_EXPECT_TRUE(test, ruxc_idle_take(&k));
	st.keys = 0;
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	KUNIT_EXPECT_FALSE(test, ruxc_idle_take(&k));

	st.abs[6] = -1;
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	KUNIT_EXPECT_TRUE(test, ruxc_idle_take(&k));
	st.abs[6] = 0;
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	KUNIT_EXPECT_FALSE(test, ruxc_idle_take(&k));

	/* The Guide button before any report: the axes are not known yet. */
	k = (struct ruxc_idle_controls){ };
	st = (struct ruxc_gp_state){ .keys = BIT(0) };
	ruxc_idle_state(&k, ruxc_gp_axes, RUXC_GP_AXES, true, &st, false);
	KUNIT_EXPECT_TRUE(test, ruxc_idle_take(&k));
	st.keys = 0;
	ruxc_idle_state(&k, ruxc_gp_axes, RUXC_GP_AXES, true, &st, false);
	KUNIT_EXPECT_TRUE(test, ruxc_idle_take(&k));
	st.abs[0] = 5000;
	KUNIT_EXPECT_FALSE(test, idle_gamepad(&k, &st));
}

/* Drift does not count, small steps that add up do. */
static void ruxc_idle_drift(struct kunit *test)
{
	struct ruxc_idle_controls k = { };
	struct ruxc_gp_state st = { .abs[0] = 3000 };
	int i;

	KUNIT_EXPECT_FALSE(test, idle_gamepad(&k, &st));
	for (i = 0; i < 1000; i++) {
		st.abs[0] = 3000 + (i % 2 ? 4095 : -4095);
		KUNIT_ASSERT_FALSE(test, idle_gamepad(&k, &st));
	}
	st.abs[0] = 3000 + 4096;
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	st.abs[0] = 3001;
	KUNIT_EXPECT_FALSE(test, idle_gamepad(&k, &st));
	st.abs[0] = 3000;
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	/* Triggers have a smaller range. */
	st.abs[RUXC_GP_AXIS_TRIGGER] = 63;
	KUNIT_EXPECT_FALSE(test, idle_gamepad(&k, &st));
	st.abs[RUXC_GP_AXIS_TRIGGER] = 64;
	KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
	KUNIT_EXPECT_FALSE(test, ruxc_idle_take(&k));
}

/* A stick or trigger past the middle counts until it is let go. */
static void ruxc_idle_holds(struct kunit *test)
{
	static const struct {
		int axis;
		s32 held, not;
	} cases[] = {
		{ 0, 20000, 16000 },
		{ 0, -20000, -16000 },
		{ 3, -32768, -16384 },
		{ RUXC_GP_AXIS_TRIGGER + 1, 512, 511 },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		struct ruxc_idle_controls k = { };
		struct ruxc_gp_state st = { };

		st.abs[cases[i].axis] = cases[i].held;
		KUNIT_EXPECT_TRUE(test, idle_gamepad(&k, &st));
		KUNIT_EXPECT_TRUE(test, ruxc_idle_take(&k));
		st.abs[cases[i].axis] = cases[i].not;
		idle_gamepad(&k, &st);
		KUNIT_EXPECT_FALSE(test, ruxc_idle_take(&k));
	}
}

/* The tilt of a guitar counts when it changes, not while it lies there. */
static void ruxc_idle_stays_put(struct kunit *test)
{
	struct ruxc_idle_controls k = { };
	struct ruxc_gp_state st = { };
	struct ruxc_controls guitar;
	int i;

	ruxc_controls_instrument(&guitar, RUXC_GP_CLASS_JAGUAR);
	ruxc_idle_state(&k, guitar.axes, guitar.n_axes, false, &st, true);
	KUNIT_EXPECT_FALSE(test, ruxc_idle_take(&k));
	for (i = 0; i < guitar.n_axes; i++)
		if (guitar.axes[i].code == ABS_Z)
			st.abs[i] = guitar.axes[i].max;
	ruxc_idle_state(&k, guitar.axes, guitar.n_axes, false, &st, true);
	KUNIT_EXPECT_TRUE(test, ruxc_idle_take(&k));
	KUNIT_EXPECT_FALSE(test, ruxc_idle_take(&k));
}

/* The power-off message: the shared fixture, and at any stage. */
static void ruxc_gip_power_off_sent(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);

	/* Before the announce. */
	t->c->seq = 8;
	KUNIT_EXPECT_EQ(test, ruxc_gip_power_off(t->c), 0);
	KUNIT_ASSERT_EQ(test, t->nsent, 1);
	fx_expect_host(test, "gip.power-off", t->sent[0], t->sent_len[0]);
	KUNIT_EXPECT_EQ(test, t->sim->power_offs, 1);
	KUNIT_EXPECT_TRUE(test, t->sim->off);
	KUNIT_EXPECT_TRUE(test, t->sim->leaving);

	/* Authenticated; POWER on in the handshake does not count. */
	t = gip_test_new(test, true);
	t->sim->deaf = true;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->sim->power_offs, 0);
	KUNIT_EXPECT_EQ(test, ruxc_gip_power_off(t->c), 0);
	KUNIT_EXPECT_EQ(test, t->sim->power_offs, 1);
	KUNIT_EXPECT_FALSE(test, t->sim->off);
	KUNIT_EXPECT_FALSE(test, t->sim->leaving);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
	KUNIT_EXPECT_EQ(test, t->qcount, 0);

	/* A failed send is reported. */
	t->fail_from = 1;
	KUNIT_EXPECT_EQ(test, ruxc_gip_power_off(t->c), -EIO);
}

/* ---- serial number ---- */

/* An authenticated controller, asked because its link is encrypted now. */
static struct gip_link_test *gip_test_serial_asked(struct kunit *test)
{
	struct gip_link_test *t = gip_test_new(test, true);

	/* Not before authentication. */
	ruxc_gip_protected(t->c);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_ASSERT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_WAIT);
	KUNIT_EXPECT_EQ(test, t->sim->serial_asked, 0);
	return t;
}

/* ---- gamepads whose authentication fails ---- */

/*
 * The simulated controller up to its STATUS, which starts the first attempt;
 * what it sends then waits in the queue.
 */
static struct gip_link_test *gip_test_identified(struct kunit *test,
						 enum ruxc_sim_plugged plugged)
{
	struct gip_link_test *t = gip_test_new_leave(test, true,
						     RUXC_SIM_LEAVE_NEVER);
	int guard = 0;

	t->sim->plugged = plugged;
	t->want = true;
	ruxc_gip_sim_start(t->sim);
	while (t->qcount && !t->c->auth_attempts && guard++ < 1000) {
		int i = t->qhead;

		t->qhead = (t->qhead + 1) % ARRAY_SIZE(t->queue);
		t->qcount--;
		gip_test_deliver(t, t->queue[i], t->qlen[i], false);
	}
	KUNIT_ASSERT_EQ(test, t->c->stage, RUXC_GIP_AUTHENTICATING);
	return t;
}

/* Keep-alives until the exchange is given up. */
static void gip_test_stall(struct kunit *test, struct gip_link_test *t)
{
	int i;

	for (i = 0; i < 20 && !t->c->auth_given_up; i++) {
		KUNIT_EXPECT_EQ(test, t->readies, 0);
		t->nsent = 0;
		gip_test_keepalive(t);
	}
	KUNIT_ASSERT_TRUE(test, t->c->auth_given_up);
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 3);
}

/* It is used, and the first packet to it stopped the motors. */
static void gip_test_keyless(struct kunit *test, struct gip_link_test *t)
{
	static const u8 stop[] = { 0, 0x0f, 0, 0, 0, 0, 0xff, 0, 0xeb };

	KUNIT_ASSERT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_connected(t->c));
	KUNIT_EXPECT_FALSE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_NONE);
	KUNIT_EXPECT_EQ(test, t->readies, 1);
	KUNIT_EXPECT_EQ(test, t->keys, 0);
	KUNIT_ASSERT_EQ(test, t->nsent, 1);
	KUNIT_EXPECT_EQ(test, t->sent[0][0], RUXC_GP_CMD_RUMBLE);
	KUNIT_EXPECT_EQ(test, t->sent[0][1], 0);
	KUNIT_EXPECT_MEMEQ(test, t->sent[0] + 4, stop, sizeof(stop));
}

/* A test option lets every exchange fail: input, rumble and light work. */
static void ruxc_gip_keyless_gamepad(struct kunit *test)
{
	const struct ruxc_gp_light blink = { RUXC_GP_LIGHT_SLOW_BLINK, 47 };
	struct gip_link_test *t = gip_test_new_leave(test, true,
						     RUXC_SIM_LEAVE_NEVER);
	int i;

	t->c->link.auth_must_fail = true;
	t->sim->plugged = RUXC_SIM_CHATPAD;
	t->want = true;
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
	for (i = 0; i < 3; i++) {
		KUNIT_EXPECT_EQ(test, t->readies, 0);
		t->nsent = 0;
		gip_test_keepalive(t);
		gip_test_run(t);
	}
	gip_test_keyless(test, t);

	/* The stop did not start the simulated input, a rumble does. */
	KUNIT_EXPECT_FALSE(test, t->sim->script_sent);
	KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 100, 0), 0);
	gip_test_run(t);
	KUNIT_EXPECT_GT(test, t->inputs, 0);
	KUNIT_EXPECT_EQ(test, ruxc_gip_send_light(t->c, blink), 0);
	KUNIT_EXPECT_EQ(test, t->sim->light.brightness, 47);

	/* Nothing more is tried or asked; the Chatpad stays off. */
	t->nsent = 0;
	gip_test_keepalive(t);
	gip_test_keepalive(t);
	ruxc_gip_sim_start(t->sim);
	gip_test_run(t);
	for (i = 0; i < t->nsent && i < ARRAY_SIZE(t->sent); i++)
		KUNIT_EXPECT_TRUE(test, t->sent[i][0] == RUXC_GIP_ACK ||
				  (t->sent[i][1] & 0x0f));
	KUNIT_EXPECT_EQ(test, t->sim->plugged_starts, 0);
	KUNIT_EXPECT_NULL(test, strchr(t->heard, 'S'));
	KUNIT_EXPECT_EQ(test, t->readies, 1);
	KUNIT_EXPECT_EQ(test, t->keys, 0);
	KUNIT_EXPECT_EQ(test, ruxc_gip_auth_step(t->c), 0);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);
}

/* The last exchange ends well after all: a key, and no second input device. */
static void ruxc_gip_keyless_late(struct kunit *test)
{
	struct gip_link_test *t = gip_test_identified(test, RUXC_SIM_NOTHING);
	int i;

	/* The answers to the first two attempts are lost. */
	for (i = 0; i < 20 && t->c->auth_attempts < 3; i++) {
		t->qcount = 0;
		gip_test_keepalive(t);
	}
	gip_test_stall(test, t);
	gip_test_keyless(test, t);
	KUNIT_EXPECT_TRUE(test, t->c->auth_late);

	gip_test_run(t);
	KUNIT_EXPECT_TRUE(test, ruxc_gip_authenticated(t->c));
	KUNIT_EXPECT_TRUE(test, t->sim->done);
	KUNIT_EXPECT_EQ(test, t->keys, 1);
	KUNIT_EXPECT_MEMEQ(test, t->key, t->sim->key, 16);
	KUNIT_EXPECT_EQ(test, t->readies, 1);
	/* It is asked for its serial number now, motors as they are. */
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_WAIT);
	t->nsent = 0;
	ruxc_gip_protected(t->c);
	KUNIT_EXPECT_EQ(test, t->nsent, 1);
	KUNIT_EXPECT_EQ(test, t->sent[0][0], RUXC_GIP_EXTENDED);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_KNOWN);
}

/*
 * After the last attempt an error changes nothing any more. Frames in the clear
 * count until the link is protected.
 */
static void ruxc_gip_keyless_late_failure(struct kunit *test)
{
	static const u8 input[4 + 44] = { RUXC_GIP_INPUT, 0, 3, 44, 0x10 };
	static const u8 ack[] = { 0x06, 0x30, 99, 6, 0, 0xc1, 0, 1, 0, 0 };
	struct gip_link_test *t = gip_test_identified(test, RUXC_SIM_NOTHING);
	int inputs;

	gip_test_stall(test, t);
	gip_test_keyless(test, t);
	KUNIT_EXPECT_TRUE(test, t->c->auth_late);
	t->c->link.auth_must_fail = true;
	gip_test_deliver(t, ack, sizeof(ack), false);
	KUNIT_EXPECT_FALSE(test, t->c->auth_late);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);

	inputs = t->inputs;
	gip_test_deliver(t, input, sizeof(input), false);
	KUNIT_EXPECT_EQ(test, t->inputs, inputs + 1);
	/* As after a late success. */
	t->c->stage = RUXC_GIP_AUTHENTICATED;
	ruxc_gip_protected(t->c);
	gip_test_deliver(t, input, sizeof(input), false);
	KUNIT_EXPECT_EQ(test, t->inputs, inputs + 1);
	gip_test_deliver(t, input, sizeof(input), true);
	KUNIT_EXPECT_EQ(test, t->inputs, inputs + 2);
}

/* Errors instead of silence: an old controller answers as version 1. */
static void ruxc_gip_keyless_version_1(struct kunit *test)
{
	struct gip_link_test *t = gip_test_identified(test, RUXC_SIM_NOTHING);
	u8 ack[] = { 0x06, 0x30, 0, 6, 0x00, 0xc1, 0x00, 0x01, 0, 0 };
	u8 hello[4 + 90] = {
		0x06, 0x30, 0, 90, 0x00, 0xc2, 0x00, 0x02, 0, 84, 0x02, 1, 0, 80,
	};
	int i, j, failed = 0;
	u8 seq = 0;

	for (i = 0; i < 8 && !t->c->auth_given_up; i++) {
		t->qcount = 0;
		ack[2] = ++seq;
		hello[2] = ++seq;
		gip_test_feed(t, ack, sizeof(ack));
		t->nsent = 0;
		gip_test_feed(t, hello, sizeof(hello));
		failed += t->c->stage == RUXC_GIP_AUTH_FAILED;
		/* Not taken for a version 2 one, which is answered. */
		for (j = 0; j < t->nsent; j++)
			KUNIT_EXPECT_EQ(test, t->sent[j][0], RUXC_GIP_ACK);
		t->nsent = 0;
		gip_test_keepalive(t);
	}
	KUNIT_EXPECT_EQ(test, failed, 3);
	KUNIT_EXPECT_FALSE(test, t->c->auth_late);
	gip_test_keyless(test, t);
}

/* Without keep-alives the time does it. */
static void ruxc_gip_keyless_silent(struct kunit *test)
{
	struct gip_link_test *t = gip_test_identified(test, RUXC_SIM_NOTHING);
	int i;

	t->qcount = 0;
	KUNIT_EXPECT_GT(test, ruxc_gip_auth_step(t->c), 2000);
	KUNIT_EXPECT_EQ(test, t->c->auth_attempts, 1);
	for (i = 2; i <= 4; i++) {
		t->nsent = 0;
		t->c->auth_moved -= msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS) + 1;
		KUNIT_EXPECT_EQ(test, ruxc_gip_auth_step(t->c),
				RUXC_GIP_AUTH_WAIT_MS);
		KUNIT_EXPECT_EQ(test, t->c->auth_attempts, min(i, 3));
	}
	gip_test_keyless(test, t);
	/* The last exchange is over once it stopped moving for good. */
	KUNIT_EXPECT_TRUE(test, t->c->auth_late);
	KUNIT_EXPECT_GT(test, ruxc_gip_auth_step(t->c), 2000);
	KUNIT_EXPECT_TRUE(test, t->c->auth_late);
	t->nsent = 0;
	t->c->auth_moved -= msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS) + 1;
	KUNIT_EXPECT_EQ(test, ruxc_gip_auth_step(t->c), 0);
	KUNIT_EXPECT_FALSE(test, t->c->auth_late);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_KEYLESS);

	/* Before the identify reply it is only looked at. */
	t = gip_test_new(test, false);
	KUNIT_EXPECT_EQ(test, ruxc_gip_auth_step(t->c),
			RUXC_GIP_AUTH_WAIT_MS);
	KUNIT_EXPECT_EQ(test, t->nsent, 0);
}

/* Neither anything but a gamepad nor one whose link was protected. */
static void ruxc_gip_keyless_not(struct kunit *test)
{
	struct gip_link_test *t;
	int i;

	for (i = 0; i < 2; i++) {
		t = gip_test_identified(test, RUXC_SIM_NOTHING);
		t->qcount = 0;
		if (i)
			t->c->protected = true;
		else
			t->c->gamepad = false;
		gip_test_stall(test, t);
		KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
		KUNIT_EXPECT_EQ(test, t->readies, 0);
		KUNIT_EXPECT_EQ(test, gip_test_rumble(t, 1, 1), -EAGAIN);
		KUNIT_EXPECT_EQ(test, ruxc_gip_auth_step(t->c), 0);
	}
}

/* A stick that sends no keep-alives gets its three attempts, too. */
static void ruxc_gip_stick_stalled(struct kunit *test)
{
	struct gip_link_test *t = gip_test_identified(test, RUXC_SIM_NOTHING);
	int i;

	t->qcount = 0;
	t->c->gamepad = false;
	t->c->class = RUXC_GP_CLASS_ARCADE_STICK;
	t->c->stage = RUXC_GIP_POWERED;
	t->c->auth_attempts = 0;
	for (i = 0; i <= RUXC_GIP_AUTH_ATTEMPTS; i++) {
		KUNIT_EXPECT_EQ(test, t->c->auth_attempts, i);
		KUNIT_EXPECT_GT(test, ruxc_gip_auth_step(t->c), 0);
		t->c->auth_moved -= msecs_to_jiffies(RUXC_GIP_AUTH_WAIT_MS) + 1;
		ruxc_gip_auth_step(t->c);
	}
	KUNIT_EXPECT_EQ(test, t->c->stage, RUXC_GIP_AUTH_FAILED);
	KUNIT_EXPECT_EQ(test, ruxc_gip_auth_step(t->c), 0);
	KUNIT_EXPECT_EQ(test, t->readies, 0);
}

static void ruxc_gip_serial_known(struct kunit *test)
{
	struct gip_link_test *t = gip_test_serial_asked(test);
	int i;

	/* As in a Windows USB capture, on the data sequence; once. */
	t->nsent = 0;
	t->c->seq = 0;
	ruxc_gip_protected(t->c);
	ruxc_gip_protected(t->c);
	/* The motors are stopped first, as in xone. */
	KUNIT_EXPECT_EQ(test, t->nsent, 2);
	KUNIT_EXPECT_EQ(test, t->sent[0][0], RUXC_GP_CMD_RUMBLE);
	KUNIT_EXPECT_EQ(test, t->sim->rumble.left, 0);
	KUNIT_EXPECT_MEMEQ(test, t->sent[1],
			   ((const u8[]){ 0x1e, 0x30, 2, 1, 4 }), 5);
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_ASKED);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_KNOWN);
	KUNIT_EXPECT_EQ(test, t->serials, 1);
	KUNIT_ASSERT_EQ(test, t->serial_len, 14);
	KUNIT_EXPECT_MEMEQ(test, t->serial, "00000000000000", 14);
	/* The answer was acknowledged; nothing more is asked. */
	KUNIT_EXPECT_EQ(test, t->nsent, 3);
	KUNIT_EXPECT_EQ(test, t->sent[2][0], RUXC_GIP_ACK);
	for (i = 0; i < 4; i++)
		gip_test_keepalive(t);
	KUNIT_EXPECT_EQ(test, t->sim->serial_asked, 1);
	KUNIT_EXPECT_EQ(test, t->sim->error, 0);
}

static void ruxc_gip_serial_refused(struct kunit *test)
{
	struct gip_link_test *t = gip_test_serial_asked(test);
	int i;

	t->sim->no_serial = true;
	ruxc_gip_protected(t->c);
	gip_test_run(t);
	KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_NONE);
	for (i = 0; i < 4; i++)
		gip_test_keepalive(t);
	KUNIT_EXPECT_EQ(test, t->sim->serial_asked, 1);
	KUNIT_EXPECT_EQ(test, t->serials, 0);
}

/* No answer, "not ready", or a send that fails: three requests in all. */
static void ruxc_gip_serial_attempts(struct kunit *test)
{
	static const u8 not_ready[] = { 0x1e, 0x20, 9, 2, 4, 2 };
	u8 late[4 + 2 + 14] = { 0x1e, 0x20, 10, 16, 4, 0 };
	struct gip_link_test *t;
	int mode, i;

	memset(late + 6, '1', 14);
	for (mode = 0; mode < 3; mode++) {
		t = gip_test_serial_asked(test);
		ruxc_gip_sim_free(t->sim);
		t->sim = NULL;
		t->nsent = 0;
		t->fail_from = mode == 2 ? 1 : 0;
		ruxc_gip_protected(t->c);
		for (i = 0; i < 10; i++) {
			if (mode == 1)
				gip_test_deliver(t, not_ready,
						 sizeof(not_ready), true);
			/* The second one after each request repeats it. */
			KUNIT_EXPECT_EQ(test, t->c->serial_attempts,
					min(1 + i / 2, 3));
			gip_test_keepalive(t);
		}
		KUNIT_EXPECT_EQ(test, t->nsent, mode == 2 ? 0 : 4);
		KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_NONE);
		KUNIT_EXPECT_EQ(test, t->c->serial_not_ready, mode == 1);
		/* A late answer changes nothing. */
		gip_test_deliver(t, late, sizeof(late), true);
		KUNIT_EXPECT_EQ(test, t->c->serial, RUXC_GIP_SERIAL_NONE);
		KUNIT_EXPECT_EQ(test, t->serials, 0);
	}
}

static void ruxc_gip_serial_bounds(struct kunit *test)
{
	static const struct {
		u8 len, zeros;		/* digits, then padding */
		u8 at, bad;		/* this byte instead of a digit */
		bool known;
	} cases[] = {
		{ 12, 0, 0, '7', true }, { 32, 0, 0, '7', true },
		{ 14, 4, 0, '7', true },
		{ 0, 0, 0, 0, false }, { 0, 14, 0, 0, false },
		{ 11, 0, 0, '7', false }, { 33, 0, 0, '7', false },
		{ 14, 0, 3, 0, false }, { 14, 0, 13, '\n', false },
		{ 14, 0, 0, ' ', false }, { 14, 0, 5, 0x7f, false },
	};
	struct gip_link_test *t;
	u8 f[4 + 2 + 40];
	bool known;
	int i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		t = gip_test_serial_asked(test);
		ruxc_gip_sim_free(t->sim);
		t->sim = NULL;
		ruxc_gip_protected(t->c);
		memset(f, 0, sizeof(f));
		f[0] = 0x1e;
		f[1] = 0x20;
		f[2] = 9;
		f[3] = 2 + cases[i].len + cases[i].zeros;
		f[4] = 4;
		memset(f + 6, '7', cases[i].len);
		if (cases[i].len)
			f[6 + cases[i].at] = cases[i].bad;
		gip_test_deliver(t, f, 4 + f[3], true);
		known = cases[i].known;
		KUNIT_EXPECT_EQ_MSG(test, t->c->serial == RUXC_GIP_SERIAL_KNOWN,
				    known, "number %d", i);
		KUNIT_EXPECT_EQ_MSG(test, t->c->serial == RUXC_GIP_SERIAL_NONE,
				    !known, "number %d", i);
		KUNIT_EXPECT_EQ_MSG(test, t->serial_len, known * cases[i].len,
				    "number %d", i);
	}
}

static struct kunit_case ruxc_gamepad_cases[] = {
	KUNIT_CASE(ruxc_gp_fixtures_input),
	KUNIT_CASE(ruxc_gp_fixtures_rumble),
	KUNIT_CASE(ruxc_gp_features_and_setup),
	KUNIT_CASE(ruxc_gp_rejects_and_gap),
	KUNIT_CASE(ruxc_gp_rumble_rate),
	KUNIT_CASE(ruxc_gp_rumble_failures),
	KUNIT_CASE(ruxc_gp_rumble_test_main),
	KUNIT_CASE(ruxc_gp_rumble_test_triggers),
	KUNIT_CASE(ruxc_gp_rumble_follow),
	KUNIT_CASE(ruxc_gp_battery_cases),
	KUNIT_CASE(ruxc_gp_fixtures_status),
	KUNIT_CASE(ruxc_gp_light_timer_cases),
	KUNIT_CASE(ruxc_gp_hid_cases),
	KUNIT_CASE(ruxc_gp_keyboard_rate),
	KUNIT_CASE(ruxc_gp_fixtures_light),
	{}
};

static struct kunit_suite ruxc_gamepad_suite = {
	.name = "ruxc_gamepad",
	.test_cases = ruxc_gamepad_cases,
};

static struct kunit_case ruxc_gip_cases[] = {
	KUNIT_CASE(ruxc_gip_host_packets),
	KUNIT_CASE(ruxc_gip_parse_bounds),
	KUNIT_CASE(ruxc_gip_identify_capture),
	KUNIT_CASE(ruxc_gip_chunk_missing),
	KUNIT_CASE(ruxc_gip_chunk_stands),
	KUNIT_CASE(ruxc_gip_auth_chunks_capture),
	KUNIT_CASE(ruxc_gip_handshake),
	KUNIT_CASE(ruxc_gip_host_rules),
	KUNIT_CASE(ruxc_gip_identify_stall),
	KUNIT_CASE(ruxc_gip_announce_twice),
	KUNIT_CASE(ruxc_gip_handshake_loses),
	KUNIT_CASE(ruxc_gip_announce_before_key),
	KUNIT_CASE(ruxc_gip_sim_leave_moments),
	KUNIT_CASE(ruxc_gip_sim_models),
	KUNIT_CASE(ruxc_gip_sim_raw_request),
	KUNIT_CASE(ruxc_gip_sim_model_list),
	KUNIT_CASE(ruxc_gip_sim_others),
	KUNIT_CASE(ruxc_gip_keyless_retry),
	KUNIT_CASE(ruxc_gip_class_order),
	KUNIT_CASE(ruxc_gip_stick_silent),
	KUNIT_CASE(ruxc_gip_wheel_silent),
	KUNIT_CASE(ruxc_gip_wheel_clear),
	KUNIT_CASE(ruxc_gip_accessory_plugs),
	KUNIT_CASE(ruxc_gip_accessory_isolated),
	KUNIT_CASE(ruxc_gip_accessory_chunks),
	KUNIT_CASE(ruxc_gip_accessory_first_messages),
	KUNIT_CASE(ruxc_gip_accessory_failures),
	KUNIT_CASE(ruxc_gip_accessory_restarts),
	KUNIT_CASE(ruxc_gip_chatpad_types),
	KUNIT_CASE(ruxc_gip_chatpad_waits),
	KUNIT_CASE(ruxc_gip_chatpad_later),
	KUNIT_CASE(ruxc_gip_chatpad_switched),
	KUNIT_CASE(ruxc_gip_accessory_in_the_clear),
	KUNIT_CASE(ruxc_gip_accessories_two),
	KUNIT_CASE(ruxc_gip_accessory_unwanted),
	KUNIT_CASE(ruxc_gip_accessory_sim),
	KUNIT_CASE(ruxc_hs_formats_table),
	KUNIT_CASE(ruxc_hs_starts),
	KUNIT_CASE(ruxc_hs_never_allowed),
	KUNIT_CASE(ruxc_hs_silent_start),
	KUNIT_CASE(ruxc_hs_other_format),
	KUNIT_CASE(ruxc_hs_chat),
	KUNIT_CASE(ruxc_hs_volume_requests),
	KUNIT_CASE(ruxc_hs_microphone_off),
	KUNIT_CASE(ruxc_gip_headset_jack),
	KUNIT_CASE(ruxc_gip_headset_own),
	KUNIT_CASE(ruxc_gip_headset_keyless),
	KUNIT_CASE(ruxc_gip_headset_stalled),
	KUNIT_CASE(ruxc_gip_headset_late),
	KUNIT_CASE(ruxc_gip_headset_encrypted),
	KUNIT_CASE(ruxc_gip_headset_needs_key),
	KUNIT_CASE(ruxc_gip_headset_mismatch),
	KUNIT_CASE(ruxc_gip_sample_frames),
	KUNIT_CASE(ruxc_gp_classes),
	KUNIT_CASE(ruxc_gip_light_sent),
	KUNIT_CASE(ruxc_off_timer_cases),
	KUNIT_CASE(ruxc_idle_time),
	KUNIT_CASE(ruxc_idle_keys_and_dpad),
	KUNIT_CASE(ruxc_idle_drift),
	KUNIT_CASE(ruxc_idle_holds),
	KUNIT_CASE(ruxc_idle_stays_put),
	KUNIT_CASE(ruxc_gip_power_off_sent),
	KUNIT_CASE(ruxc_gip_keyless_gamepad),
	KUNIT_CASE(ruxc_gip_keyless_late),
	KUNIT_CASE(ruxc_gip_keyless_late_failure),
	KUNIT_CASE(ruxc_gip_keyless_version_1),
	KUNIT_CASE(ruxc_gip_keyless_silent),
	KUNIT_CASE(ruxc_gip_keyless_not),
	KUNIT_CASE(ruxc_gip_stick_stalled),
	KUNIT_CASE(ruxc_gip_serial_known),
	KUNIT_CASE(ruxc_gip_serial_refused),
	KUNIT_CASE(ruxc_gip_serial_attempts),
	KUNIT_CASE(ruxc_gip_serial_bounds),
	{}
};

static struct kunit_case ruxc_auth_cases[] = {
	KUNIT_CASE(ruxc_prf_vectors),
	KUNIT_CASE(ruxc_ecdh_known_answer),
	KUNIT_CASE(ruxc_auth_known_answer),
	KUNIT_CASE(ruxc_auth_errors),
	{}
};

static struct kunit_case ruxc_proto_cases[] = {
	KUNIT_CASE(ruxc_fw_parse_valid),
	KUNIT_CASE(ruxc_fw_parse_rejects),
	KUNIT_CASE(ruxc_fw_parse_destinations),
	KUNIT_CASE(ruxc_fw_chunks),
	KUNIT_CASE(ruxc_fw_chunks_02fe_sizes),
	KUNIT_CASE(ruxc_mcu_encode_layout),
	KUNIT_CASE(ruxc_mcu_encode_rejects),
	KUNIT_CASE(ruxc_mcu_classify_answers),
	KUNIT_CASE(ruxc_mcu_seq_wraps),
	KUNIT_CASE(ruxc_msg_encode_wlan),
	{ }
};

/* ---- ruxc_status.c ---- */

static void ruxc_status_retry(struct kunit *test)
{
	static const struct ruxc_failure missing = {
		.state = RUXC_RECEIVER_NO_FIRMWARE, .detail = "missing",
	}, damaged = {
		.state = RUXC_RECEIVER_NO_FIRMWARE, .detail = "damaged",
	}, radio = {
		.state = RUXC_RECEIVER_ERROR, .detail = "radio",
	}, setting = {
		.state = RUXC_RECEIVER_ERROR, .detail = "setting",
		.final = true,
	};
	static const unsigned int waits[] = { 5000, 10000, 20000, 40000 };
	struct ruxc_retry r = { };
	unsigned int wait;
	int i;

	/* A missing file: a steady pace, worth one log line. */
	for (i = 0; i < 20; i++) {
		KUNIT_EXPECT_EQ(test, ruxc_retry_failed(&r, &missing, &wait),
				i == 0);
		KUNIT_EXPECT_EQ(test, wait, 5000);
	}
	KUNIT_EXPECT_TRUE(test, ruxc_retry_failed(&r, &damaged, &wait));
	KUNIT_EXPECT_EQ(test, wait, 5000);

	/* Other failures: longer and longer, up to a minute. */
	for (i = 0; i < 40; i++) {
		KUNIT_EXPECT_EQ(test, ruxc_retry_failed(&r, &radio, &wait),
				i == 0);
		KUNIT_EXPECT_EQ(test, wait, i < ARRAY_SIZE(waits) ?
				waits[i] : 60000);
	}
	/* A missing file in between starts over. */
	ruxc_retry_failed(&r, &missing, &wait);
	KUNIT_EXPECT_TRUE(test, ruxc_retry_failed(&r, &radio, &wait));
	KUNIT_EXPECT_EQ(test, wait, 5000);

	/* A wrong setting stays wrong. */
	KUNIT_EXPECT_TRUE(test, ruxc_retry_failed(&r, &setting, &wait));
	KUNIT_EXPECT_EQ(test, wait, 0);
}

/* What the files say of a controller at each stage. */
static void ruxc_status_controller(struct kunit *test)
{
	static const struct {
		enum ruxc_gip_stage stage;
		bool given_up, announced;
		enum ruxc_controller_state state;
	} cases[] = {
		{ RUXC_GIP_NEW, false, false, RUXC_CONTROLLER_CONNECTING },
		{ RUXC_GIP_IDENTIFY_REQUESTED, false, true,
		  RUXC_CONTROLLER_CONNECTING },
		{ RUXC_GIP_IDENTIFIED, false, true,
		  RUXC_CONTROLLER_CONNECTING },
		{ RUXC_GIP_POWERED, false, true, RUXC_CONTROLLER_CONNECTING },
		{ RUXC_GIP_AUTHENTICATING, false, true,
		  RUXC_CONTROLLER_AUTHENTICATING },
		{ RUXC_GIP_AUTH_FAILED, false, true,
		  RUXC_CONTROLLER_AUTHENTICATING },
		{ RUXC_GIP_AUTH_FAILED, true, true, RUXC_CONTROLLER_FAILED },
		{ RUXC_GIP_AUTHENTICATED, false, true,
		  RUXC_CONTROLLER_CONNECTED },
		{ RUXC_GIP_KEYLESS, false, true, RUXC_CONTROLLER_CONNECTED },
		{ RUXC_GIP_KEYLESS, true, true, RUXC_CONTROLLER_CONNECTED },
	};
	static const u16 fw[4] = { 5, 23, 6, 0 }, hw[4] = { 8, 2, 1, 1 };
	static const u16 none[4] = { };
	struct ruxc_controller_status s;
	struct ruxc_gip_client *c;
	bool known;
	int i;

	c = kunit_kzalloc(test, sizeof(*c), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, c);
	c->vendor = 0x045e;
	c->product = 0x0b12;
	memcpy(c->fw, fw, sizeof(fw));
	memcpy(c->hw, hw, sizeof(hw));
	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		c->stage = cases[i].stage;
		c->auth_given_up = cases[i].given_up;
		ruxc_controller_status(&s, c, RUXC_GP_BATTERY_STANDARD);
		KUNIT_EXPECT_EQ_MSG(test, s.state, cases[i].state, "%d", i);
		KUNIT_EXPECT_EQ_MSG(test, s.announced, cases[i].announced,
				    "%d", i);
		known = cases[i].announced;
		KUNIT_EXPECT_EQ(test, s.vendor, known ? 0x045e : 0);
		KUNIT_EXPECT_EQ(test, s.product, known ? 0x0b12 : 0);
		KUNIT_EXPECT_MEMEQ(test, s.firmware, known ? fw : none,
				   sizeof(fw));
		KUNIT_EXPECT_MEMEQ(test, s.hardware, known ? hw : none,
				   sizeof(hw));
		KUNIT_EXPECT_EQ(test, s.battery, RUXC_GP_BATTERY_STANDARD);
		KUNIT_EXPECT_EQ(test, s.authenticated,
				cases[i].stage == RUXC_GIP_AUTHENTICATED);
	}
	/* Without GIP state nothing more comes of it. */
	ruxc_controller_status(&s, NULL, RUXC_GP_BATTERY_UNKNOWN);
	KUNIT_EXPECT_EQ(test, s.state, RUXC_CONTROLLER_FAILED);
	KUNIT_EXPECT_FALSE(test, s.announced);
}

static void ruxc_status_paired(struct kunit *test)
{
	struct ruxc_pair_answers a = { };
	u8 addr[RUXC_ADDR_LEN] = { };
	int i;

	/* Nobody was answered, also not the address of a free entry. */
	KUNIT_EXPECT_FALSE(test, ruxc_paired_now(&a, addr, 5));
	ruxc_pair_answered(&a, addr, 2000);
	KUNIT_EXPECT_TRUE(test, ruxc_paired_now(&a, addr, 2000));
	/* Again after a response it missed, until the time is over. */
	KUNIT_EXPECT_TRUE(test, ruxc_paired_now(&a, addr,
						2000 + RUXC_PAIRED_MS - 1));
	KUNIT_EXPECT_FALSE(test, ruxc_paired_now(&a, addr,
						 2000 + RUXC_PAIRED_MS));
	/* A new answer counts from its own time, in the same entry. */
	ruxc_pair_answered(&a, addr, 11000);
	KUNIT_EXPECT_TRUE(test, ruxc_paired_now(&a, addr, 20000));
	KUNIT_EXPECT_EQ(test, a.answer[1].at_ms, 0);

	/* The oldest one goes. */
	for (i = 1; i <= RUXC_PAIR_ANSWERS; i++) {
		addr[5] = i;
		ruxc_pair_answered(&a, addr, 11000 + i);
	}
	for (i = 0; i <= RUXC_PAIR_ANSWERS; i++) {
		addr[5] = i;
		KUNIT_EXPECT_EQ(test, ruxc_paired_now(&a, addr, 12000), i > 0);
	}
}

/* ---- silent controllers and the slots they leave (ruxc_slot.c) ---- */

static void ruxc_slot_silent(struct kunit *test)
{
	const u64 joined = 5000, end = joined + RUXC_SILENT_MS;
	u64 wait = 0;

	KUNIT_EXPECT_FALSE(test, ruxc_silent_due(joined, joined, &wait));
	KUNIT_EXPECT_EQ(test, wait, RUXC_SILENT_MS);
	KUNIT_EXPECT_FALSE(test, ruxc_silent_due(joined, end - 1, &wait));
	KUNIT_EXPECT_EQ(test, wait, 1);
	KUNIT_EXPECT_TRUE(test, ruxc_silent_due(joined, end, &wait));
	KUNIT_EXPECT_TRUE(test, ruxc_silent_due(joined, end + 100000, &wait));
}

static void ruxc_slot_rest(struct kunit *test)
{
	struct ruxc_slots s = { };
	const u64 now = 5000;

	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0, 0), 0);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0x0005, 0), 1);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0x7fff, 0), 15);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0xffff, 0), -1);

	/* One that left by itself is free at once. */
	ruxc_slot_freed(&s, 0, now);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0, now), 0);

	/* One that was given up rests from its removal on. */
	s.given_up = BIT(0);
	ruxc_slot_freed(&s, 0, now);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0, now), 1);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0x0002, now), 2);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0,
					     now + RUXC_SLOT_REST_MS - 1), 1);
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0,
					     now + RUXC_SLOT_REST_MS), 0);
	/* It is better than none. */
	KUNIT_EXPECT_EQ(test, ruxc_slot_free(&s, 0xfffe, now), 0);
}

static void ruxc_slot_sender(struct kunit *test)
{
	static const enum ruxc_rx_kind of_a_client[] = {
		RUXC_RX_DATA, RUXC_RX_DISASSOC, RUXC_RX_ENCRYPT,
		RUXC_RX_SWITCHED, RUXC_RX_SURVEY,
	};
	static const u8 pad_a[RUXC_ADDR_LEN] = { 0x02, 0, 0, 0, 0, 0xa1 };
	static const u8 pad_b[RUXC_ADDR_LEN] = { 0x02, 0, 0, 0, 0, 0xa2 };
	struct ruxc_rx_event ev = { .wcid = 1 };
	int i;

	memcpy(ev.addr, pad_a, RUXC_ADDR_LEN);
	for (i = 0; i < ARRAY_SIZE(of_a_client); i++) {
		ev.kind = of_a_client[i];
		KUNIT_EXPECT_FALSE(test, ruxc_slot_stranger(&ev, pad_a));
		KUNIT_EXPECT_TRUE(test, ruxc_slot_stranger(&ev, pad_b));
	}
	/* The receiver's own report names nobody. */
	ev.kind = RUXC_RX_LOST;
	KUNIT_EXPECT_FALSE(test, ruxc_slot_stranger(&ev, pad_b));
}

static struct kunit_case ruxc_slot_cases[] = {
	KUNIT_CASE(ruxc_slot_silent),
	KUNIT_CASE(ruxc_slot_rest),
	KUNIT_CASE(ruxc_slot_sender),
	{ }
};

static struct kunit_suite ruxc_slot_suite = {
	.name = "ruxc_slot",
	.test_cases = ruxc_slot_cases,
};

static struct kunit_case ruxc_status_cases[] = {
	KUNIT_CASE(ruxc_status_retry),
	KUNIT_CASE(ruxc_status_controller),
	KUNIT_CASE(ruxc_status_paired),
	{ }
};

static struct kunit_suite ruxc_status_suite = {
	.name = "ruxc_status",
	.test_cases = ruxc_status_cases,
};

static struct kunit_case ruxc_wlan_cases[] = {
	KUNIT_CASE(ruxc_channel_table),
	KUNIT_CASE(ruxc_switch_layout),
	KUNIT_CASE(ruxc_key_tables),
	KUNIT_CASE(ruxc_power_offsets),
	KUNIT_CASE(ruxc_crystal_fallbacks),
	KUNIT_CASE(ruxc_address_prefix),
	KUNIT_CASE(ruxc_candidates_layout),
	KUNIT_CASE(ruxc_load_counts),
	KUNIT_CASE(ruxc_load_recorded),
	KUNIT_CASE(ruxc_load_ties),
	KUNIT_CASE(ruxc_load_others),
	KUNIT_CASE(ruxc_switch_frames),
	KUNIT_CASE(ruxc_beacon_layout),
	KUNIT_CASE(ruxc_template_layout),
	KUNIT_CASE(ruxc_responses),
	KUNIT_CASE(ruxc_rx_frames),
	KUNIT_CASE(ruxc_rx_channel),
	KUNIT_CASE(ruxc_address_ports),
	KUNIT_CASE(ruxc_address_refused),
	KUNIT_CASE(ruxc_address_digest),
	KUNIT_CASE(ruxc_rx_edges),
	KUNIT_CASE(ruxc_rx_events),
	KUNIT_CASE(ruxc_gip_frame_layout),
	{ }
};

static struct kunit_suite ruxc_proto_suite = {
	.name = "ruxc_proto",
	.test_cases = ruxc_proto_cases,
};

static struct kunit_suite ruxc_wlan_suite = {
	.name = "ruxc_wlan",
	.test_cases = ruxc_wlan_cases,
};

static struct kunit_suite ruxc_gip_suite = {
	.name = "ruxc_gip",
	.test_cases = ruxc_gip_cases,
};

static struct kunit_suite ruxc_auth_suite = {
	.name = "ruxc_auth",
	.test_cases = ruxc_auth_cases,
};

kunit_test_suites(&ruxc_proto_suite, &ruxc_wlan_suite, &ruxc_gip_suite,
		  &ruxc_auth_suite, &ruxc_gamepad_suite,
		  &ruxc_channel_suite, &ruxc_status_suite,
		  &ruxc_controls_suite, &ruxc_slot_suite);

MODULE_DESCRIPTION("KUnit tests for the ruxone-c protocol, radio, GIP, authentication and gamepad helpers");
MODULE_LICENSE("GPL");
