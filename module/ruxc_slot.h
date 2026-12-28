/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controllers that never say anything, and the slots they leave; ruxc_slot.c. */
#ifndef RUXC_SLOT_H
#define RUXC_SLOT_H

#include <linux/types.h>

#include "ruxc_wlan.h"

/*
 * A controller that has sent no GIP message this long after it associated is
 * removed (xone XONE_DONGLE_HANDSHAKE_TIMEOUT).
 */
#define RUXC_SILENT_MS		30000
/*
 * A slot given up without the receiver reporting a loss is not used again for
 * this long if another is free: a late report of the old controller's loss
 * would remove the new one.
 */
#define RUXC_SLOT_REST_MS	1000

/* Slots given up that way. Zeroed: none. */
struct ruxc_slots {
	u16 given_up;			/* BIT(slot); until it is used again */
	u64 freed_ms[RUXC_MAX_CLIENTS];
};

bool ruxc_silent_due(u64 since_ms, u64 now_ms, u64 *wait_ms);
void ruxc_slot_freed(struct ruxc_slots *s, int slot, u64 now_ms);
int ruxc_slot_free(const struct ruxc_slots *s, u16 used, u64 now_ms);
bool ruxc_slot_stranger(const struct ruxc_rx_event *ev, const u8 *addr);

#endif /* RUXC_SLOT_H */
