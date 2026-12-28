/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Switching off controllers that nobody uses; ruxc_idle.c. */
#ifndef RUXC_IDLE_H
#define RUXC_IDLE_H

#include <linux/types.h>

#include "ruxc_gamepad.h"

#define RUXC_IDLE_MINUTES	15	/* default of idle_timeout */
#define RUXC_IDLE_MINUTES_MAX	1440	/* a day */

enum ruxc_idle_step {
	RUXC_IDLE_NEVER,		/* it stays on however long */
	RUXC_IDLE_WAIT,
	RUXC_IDLE_OFF,			/* its time is over */
};

/* The time of one controller. Zeroed: it starts with the first poll. */
struct ruxc_idle {
	bool started;
	unsigned int minutes;
	u64 used_ms;
};

enum ruxc_idle_step ruxc_idle_poll(struct ruxc_idle *t, unsigned int minutes,
				   bool used, u64 now_ms, u64 *wait_ms);

/* What was done with the controls of an input device. Zeroed at first. */
struct ruxc_idle_controls {
	u32 keys;
	s32 from[RUXC_GP_AXES];	/* where each axis last counted */
	bool known;			/* from is set */
	bool used;			/* since the last take */
	bool held;
};

void ruxc_idle_state(struct ruxc_idle_controls *k,
		     const struct ruxc_gp_axis *axes, int n_axes, bool holds,
		     const struct ruxc_gp_state *st, bool report);
bool ruxc_idle_take(struct ruxc_idle_controls *k);

#endif /* RUXC_IDLE_H */
