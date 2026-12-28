// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Switching a controller off that nobody uses, to save its batteries: what
 * counts as use of its controls, and when its time is over. Without I/O;
 * covered by ruxc_kunit.c.
 *
 * As xone's idle_timeout, an axis is compared with where it was when it last
 * counted, so that a drifting stick does not keep a controller on. Unlike
 * there, a held control counts, and so do running motors, headset sound and
 * the Chatpad (ruxc_client.c).
 */
#include <linux/input-event-codes.h>
#include <linux/math.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <linux/time64.h>

#include "ruxc_idle.h"

/*
 * An axis counts once it moved by this part of its range (xone: 4096 of 65536
 * for a stick, 64 of 1024 for a trigger); a D-pad with any change.
 */
#define RUXC_IDLE_STEP		16

/**
 * ruxc_idle_poll() - how long a controller may stay on
 * @t: its time
 * @minutes: the setting, 0 for never; the time starts again when that
 *	changes, so that no controller goes off at once
 * @used: it was used since the last call, or is right now
 * @now_ms: current time
 * @wait_ms: for RUXC_IDLE_WAIT, when to ask again (never 0)
 *
 * Return: what to do with it now.
 */
enum ruxc_idle_step ruxc_idle_poll(struct ruxc_idle *t, unsigned int minutes,
				   bool used, u64 now_ms, u64 *wait_ms)
{
	u64 end;

	if (used || !t->started || t->minutes != minutes) {
		t->started = true;
		t->minutes = minutes;
		t->used_ms = now_ms;
	}
	if (!minutes)
		return RUXC_IDLE_NEVER;
	end = t->used_ms + (u64)minutes * 60 * MSEC_PER_SEC;
	if (now_ms >= end)
		return RUXC_IDLE_OFF;
	*wait_ms = end - now_ms;
	return RUXC_IDLE_WAIT;
}

static bool ruxc_idle_held(const struct ruxc_gp_axis *axis, bool holds,
			   s32 value)
{
	switch (axis->code) {
	case ABS_HAT0X:
	case ABS_HAT0Y:
		return value;
	case ABS_X:
	case ABS_Y:
	case ABS_RX:
	case ABS_RY:
		return holds && (value < axis->min / 2 || value > axis->max / 2);
	case ABS_Z:
	case ABS_RZ:
		return holds && value > axis->max / 2;
	default:
		return false;
	}
}

/**
 * ruxc_idle_state() - a message changed the state of an input device
 * @k: its controls
 * @axes: its axes
 * @n_axes: how many
 * @holds: a stick or trigger counts while it is held. Not for a wheel or an
 *	instrument: a gear lever or a guitar on its side stays where it is for
 *	hours.
 * @st: the state now, before anything else judges it
 * @report: it is from an input report, so the axes are known. The first one
 *	only says where they are: an untouched controller may send that long
 *	after it connected.
 */
void ruxc_idle_state(struct ruxc_idle_controls *k,
		     const struct ruxc_gp_axis *axes, int n_axes, bool holds,
		     const struct ruxc_gp_state *st, bool report)
{
	int i;

	if (st->keys != k->keys)
		k->used = true;
	k->keys = st->keys;
	k->held = st->keys;
	if (!k->known && !report)
		return;
	if (!k->known)
		memcpy(k->from, st->abs, sizeof(k->from));
	k->known = true;
	for (i = 0; i < min(n_axes, RUXC_GP_AXES); i++) {
		s32 step = max((axes[i].max - axes[i].min + 1) / RUXC_IDLE_STEP,
			       1);

		if (abs(st->abs[i] - k->from[i]) >= step) {
			k->from[i] = st->abs[i];
			k->used = true;
		}
		k->held |= ruxc_idle_held(&axes[i], holds, st->abs[i]);
	}
}

/* Whether a control was used since the last call or is held. */
bool ruxc_idle_take(struct ruxc_idle_controls *k)
{
	bool used = k->used || k->held;

	k->used = false;
	return used;
}
