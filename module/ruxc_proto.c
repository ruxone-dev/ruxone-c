// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Receiver protocol helpers without USB access.
 *
 * The firmware layout and the MCU envelope follow xone's transport/mt76.c
 * (GPL-2.0-or-later); the numbered-command answers follow the xonedo fork of
 * xone (commit 746ad79) and mainline mt76x02u. See NOTICE.md.
 */
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_proto.h"

#define RUXC_MCU_PORT_CPU_TX	2
#define RUXC_MCU_PORT_CPU_RX	1

static size_t ruxc_pad4(size_t len)
{
	return (len + 3) & ~(size_t)3;
}

/**
 * ruxc_fw_parse() - check a firmware image and locate its segments
 * @data: the image as loaded by request_firmware()
 * @size: its size in bytes
 * @img: filled on success; points into @data
 *
 * Checks the whole size before exposing a segment, and that each padded
 * segment fits its destination window, so that no later DMA write can leave
 * the known ILM and DLM ranges.
 *
 * Return: 0, or -EINVAL for a malformed image.
 */
int ruxc_fw_parse(const u8 *data, size_t size, struct ruxc_fw_image *img)
{
	u64 ilm_len, dlm_len;

	if (size < RUXC_FW_HEADER_SIZE || size > RUXC_FW_MAX_SIZE)
		return -EINVAL;

	ilm_len = get_unaligned_le32(data);
	dlm_len = get_unaligned_le32(data + 4);
	if (!ilm_len || !dlm_len)
		return -EINVAL;
	if (RUXC_FW_HEADER_SIZE + ilm_len + dlm_len != size)
		return -EINVAL;
	/* ILM_END < DLM_BASE, so the two windows cannot overlap. */
	if (RUXC_FW_ILM_BASE + ruxc_pad4(ilm_len) > RUXC_FW_ILM_END ||
	    RUXC_FW_DLM_BASE + ruxc_pad4(dlm_len) > RUXC_FW_DLM_END)
		return -EINVAL;

	img->ilm = data + RUXC_FW_HEADER_SIZE;
	img->ilm_len = ilm_len;
	img->dlm = img->ilm + ilm_len;
	img->dlm_len = dlm_len;
	img->build_version = get_unaligned_le16(data + 8);
	img->fw_version = get_unaligned_le16(data + 10);
	return 0;
}

void ruxc_fw_iter_init(struct ruxc_fw_iter *it, const struct ruxc_fw_image *img)
{
	it->img = img;
	it->dlm = false;
	it->pos = 0;
}

/**
 * ruxc_fw_iter_next() - next DMA block of the image
 * @it: iterator from ruxc_fw_iter_init()
 * @chunk: filled with the block's destination and bytes
 *
 * Return: false after the last DLM block.
 */
bool ruxc_fw_iter_next(struct ruxc_fw_iter *it, struct ruxc_fw_chunk *chunk)
{
	const u8 *data;
	size_t len;
	u32 base;

	if (!it->dlm && it->pos >= it->img->ilm_len) {
		it->dlm = true;
		it->pos = 0;
	}

	if (it->dlm) {
		data = it->img->dlm;
		len = it->img->dlm_len;
		base = RUXC_FW_DLM_BASE;
	} else {
		data = it->img->ilm;
		len = it->img->ilm_len;
		base = RUXC_FW_ILM_BASE;
	}

	if (it->pos >= len)
		return false;

	chunk->addr = base + it->pos;
	chunk->data = data + it->pos;
	chunk->len = min_t(size_t, RUXC_FW_CHUNK_SIZE, len - it->pos);
	chunk->padded_len = ruxc_pad4(chunk->len);
	it->pos += chunk->len;
	return true;
}

/* Bytes of an MCU message carrying @payload_len payload bytes. */
size_t ruxc_mcu_msg_len(size_t payload_len)
{
	return ruxc_pad4(payload_len) + RUXC_MCU_OVERHEAD;
}

/**
 * ruxc_msg_encode() - frame a bulk OUT message
 * @buf: output buffer
 * @buf_len: its size, at least ruxc_mcu_msg_len(@payload_len)
 * @info: header word without the length (port, queue or command fields)
 * @payload: message payload
 * @payload_len: its length, at most RUXC_MCU_MAX_PAYLOAD
 *
 * Header word with the padded length, payload zero-padded to 4 bytes,
 * 4-byte zero trailer.
 *
 * Return: the message length, or -EINVAL / -ENOSPC.
 */
int ruxc_msg_encode(u8 *buf, size_t buf_len, u32 info, const void *payload,
		    size_t payload_len)
{
	size_t padded = ruxc_pad4(payload_len);
	size_t len = padded + RUXC_MCU_OVERHEAD;

	if (payload_len > RUXC_MCU_MAX_PAYLOAD || (info & 0xffff))
		return -EINVAL;
	if (buf_len < len)
		return -ENOSPC;

	memset(buf, 0, len);
	put_unaligned_le32(info | padded, buf);
	if (payload_len)
		memcpy(buf + 4, payload, payload_len);
	return len;
}

/**
 * ruxc_mcu_encode() - build an MCU command for bulk OUT
 * @buf: output buffer
 * @buf_len: its size, at least ruxc_mcu_msg_len(@payload_len)
 * @cmd: command id (0 for a firmware block)
 * @seq: 1..15 for a command the firmware answers, 0 for none
 * @payload: command payload
 * @payload_len: its length, at most RUXC_MCU_MAX_PAYLOAD
 *
 * Return: the message length, or -EINVAL / -ENOSPC.
 */
int ruxc_mcu_encode(u8 *buf, size_t buf_len, u8 cmd, u8 seq,
		    const void *payload, size_t payload_len)
{
	if (cmd > 0x7f || seq > 0x0f)
		return -EINVAL;
	return ruxc_msg_encode(buf, buf_len,
			       BIT(30) | RUXC_MCU_PORT_CPU_TX << 27 |
			       (u32)cmd << 20 | (u32)seq << 16,
			       payload, payload_len);
}

/**
 * ruxc_mcu_classify() - recognise the answer to a numbered MCU command
 * @msg: a message from the command endpoint
 * @len: its length
 * @seq: the answered sequence number, on success
 * @answer: done, error or retry, on success
 *
 * An answer comes from the CPU port with a nonzero sequence and event type
 * 0 (done), 1 (error) or 2 (retry). Other events are not answers.
 *
 * Return: true for an answer.
 */
bool ruxc_mcu_classify(const u8 *msg, size_t len, u8 *seq,
		       enum ruxc_mcu_answer *answer)
{
	u32 info;
	u8 s;

	if (len < 4)
		return false;

	info = get_unaligned_le32(msg);
	s = (info >> 16) & 0x0f;
	if (((info >> 27) & 0x07) != RUXC_MCU_PORT_CPU_RX || !s)
		return false;

	switch ((info >> 20) & 0x0f) {
	case 0:
		*answer = RUXC_MCU_DONE;
		break;
	case 1:
		*answer = RUXC_MCU_ERROR;
		break;
	case 2:
		*answer = RUXC_MCU_RETRY;
		break;
	default:
		return false;
	}

	*seq = s;
	return true;
}

/* Rolling sequence 1..15; 0 means "not answered" and is skipped. */
u8 ruxc_mcu_next_seq(u8 seq)
{
	return seq % 15 + 1;
}
