// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Controllers that associate and never send a GIP message, and which slot of
 * the receiver a new controller gets (after xone's transport/dongle.c).
 * Without I/O; covered by ruxc_kunit.c.
 */
#include <linux/bits.h>
#include <linux/string.h>

#include "ruxc_slot.h"

/**
 * ruxc_silent_due() - whether a controller was silent for too long
 * @since_ms: when it associated; it has sent no GIP message
 * @now_ms: current time
 * @wait_ms: if not, when to ask again (never 0)
 */
bool ruxc_silent_due(u64 since_ms, u64 now_ms, u64 *wait_ms)
{
	if (now_ms >= since_ms + RUXC_SILENT_MS)
		return true;
	*wait_ms = since_ms + RUXC_SILENT_MS - now_ms;
	return false;
}

/**
 * ruxc_slot_freed() - the client of a slot is removed
 * @s: the slots
 * @slot: which one, from 0; it rests if it was given up
 * @now_ms: current time
 */
void ruxc_slot_freed(struct ruxc_slots *s, int slot, u64 now_ms)
{
	if (s->given_up & BIT(slot))
		s->freed_ms[slot] = now_ms;
}

/**
 * ruxc_slot_free() - find a slot for a new controller
 * @s: the slots
 * @used: BIT(slot) for those with a client
 * @now_ms: current time
 *
 * Return: the first free one that does not rest, else the first free one, or
 * -1 if there is none.
 */
int ruxc_slot_free(const struct ruxc_slots *s, u16 used, u64 now_ms)
{
	int i, resting = -1;

	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		if (used & BIT(i))
			continue;
		if (!(s->given_up & BIT(i)) ||
		    now_ms >= s->freed_ms[i] + RUXC_SLOT_REST_MS)
			return i;
		if (resting < 0)
			resting = i;
	}
	return resting;
}

/**
 * ruxc_slot_stranger() - whether somebody else sent a client's frame
 * @ev: what was received
 * @addr: the client in the event's slot
 *
 * The receiver may still deliver a frame of the controller that had the slot
 * before.
 */
bool ruxc_slot_stranger(const struct ruxc_rx_event *ev, const u8 *addr)
{
	switch (ev->kind) {
	case RUXC_RX_DATA:
	case RUXC_RX_DISASSOC:
	case RUXC_RX_ENCRYPT:
	case RUXC_RX_SWITCHED:
	case RUXC_RX_SURVEY:
		return memcmp(ev->addr, addr, RUXC_ADDR_LEN);
	default:
		return false;
	}
}
