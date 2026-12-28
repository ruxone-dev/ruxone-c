/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Receiver protocol helpers without USB access: firmware image layout,
 * MCU command envelope and MCU answers. Covered by ruxc_kunit.c.
 */
#ifndef RUXC_PROTO_H
#define RUXC_PROTO_H

#include <linux/types.h>

/* Firmware container (xone_dongle_*.bin): header, ILM, DLM. */
#define RUXC_FW_HEADER_SIZE	32
#define RUXC_FW_MAX_SIZE		(2 * 1024 * 1024)
#define RUXC_FW_CHUNK_SIZE	0x3800
#define RUXC_FW_ILM_BASE		0x080000
#define RUXC_FW_ILM_END		0x090000
#define RUXC_FW_DLM_BASE		0x110800
#define RUXC_FW_DLM_END		0x114000

/* MCU command envelope: header word, payload padded to 4, zero trailer. */
#define RUXC_MCU_MAX_PAYLOAD	0x3800
#define RUXC_MCU_OVERHEAD	8

/* Header word of an 802.11 frame for the WLAN queue (DPORT WLAN, EDCA). */
#define RUXC_TXD_WLAN		0x05080000

struct ruxc_fw_image {
	const u8 *ilm;
	size_t ilm_len;
	const u8 *dlm;
	size_t dlm_len;
	u16 build_version;
	u16 fw_version;
};

struct ruxc_fw_chunk {
	u32 addr;
	const u8 *data;
	size_t len;		/* bytes from the image */
	size_t padded_len;	/* len rounded up to 4: bytes written */
};

/* Iterator over the image in RUXC_FW_CHUNK_SIZE blocks, ILM first. */
struct ruxc_fw_iter {
	const struct ruxc_fw_image *img;
	bool dlm;
	size_t pos;
};

enum ruxc_mcu_answer {
	RUXC_MCU_DONE,
	RUXC_MCU_ERROR,
	RUXC_MCU_RETRY,
};

int ruxc_fw_parse(const u8 *data, size_t size, struct ruxc_fw_image *img);
void ruxc_fw_iter_init(struct ruxc_fw_iter *it, const struct ruxc_fw_image *img);
bool ruxc_fw_iter_next(struct ruxc_fw_iter *it, struct ruxc_fw_chunk *chunk);

size_t ruxc_mcu_msg_len(size_t payload_len);
int ruxc_msg_encode(u8 *buf, size_t buf_len, u32 info, const void *payload,
		    size_t payload_len);
int ruxc_mcu_encode(u8 *buf, size_t buf_len, u8 cmd, u8 seq,
		    const void *payload, size_t payload_len);
bool ruxc_mcu_classify(const u8 *msg, size_t len, u8 *seq,
		       enum ruxc_mcu_answer *answer);
u8 ruxc_mcu_next_seq(u8 seq);

#endif /* RUXC_PROTO_H */
