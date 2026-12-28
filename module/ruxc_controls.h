/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Devices that are no gamepads but have an input device like one, without
 * I/O: Rock Band 4 instruments, arcade sticks and racing wheels. Which
 * controls one has, the state that its input report leaves and, for sticks
 * and wheels, when to ask which controls they have. Covered by ruxc_kunit.c;
 * the input device itself is ruxc_input.c.
 */
#ifndef RUXC_CONTROLS_H
#define RUXC_CONTROLS_H

#include <linux/types.h>

#include "ruxc_gamepad.h"

/* Clutch, handbrake, gear: proposed with xbox_gip v7, in no released kernel. */
#define RUXC_ABS_CLUTCH	0x0b
#define RUXC_ABS_HANDBRAKE	0x0c
#define RUXC_ABS_SHIFTER	0x0d

enum ruxc_wheel_model {
	RUXC_WHEEL_STANDARD,
	/*
	 * Thrustmaster T128X: stick buttons where a gamepad has them, and a
	 * handbrake whatever its connection bit says.
	 */
	RUXC_WHEEL_T128X,
	/*
	 * Logitech TrueForce: one more byte with the stick buttons. (xbox_gip
	 * reads its dial and its plus, minus and enter keys too.)
	 */
	RUXC_WHEEL_TRUEFORCE,
};

enum { RUXC_THROTTLE, RUXC_BRAKE, RUXC_CLUTCH, RUXC_HANDBRAKE, RUXC_PEDALS };

/*
 * The controls of one device. Its struct ruxc_gp_state has a bit for each
 * key and a value for each axis in the order of these two lists.
 */
struct ruxc_controls {
	enum ruxc_gp_class class;	/* 0: none of these devices */
	u8 n_keys, n_axes;
	const u16 *keys;		/* BTN_MODE first */
	struct ruxc_gp_axis axes[RUXC_GP_AXES];

	/* For reading reports. */
	s32 centre;			/* lever or wheel; 0: a switched lever */
	enum ruxc_wheel_model model;
	s32 limits[RUXC_PEDALS];	/* highest reading; 0: not there */
	bool shifter;
};

bool ruxc_is_instrument(enum ruxc_gp_class class);

void ruxc_controls_instrument(struct ruxc_controls *k,
			      enum ruxc_gp_class class);
int ruxc_controls_input(const struct ruxc_controls *k,
			struct ruxc_gp_state *st, const u8 *p, size_t len);

#define RUXC_STICK_REPORT	19	/* what is read of a stick's report */
#define RUXC_QUERY_MAX		3	/* longest request */

/*
 * A stick or wheel that did not say yet which controls it has, or a stick in
 * use without having said it. Zeroed for any other device.
 */
struct ruxc_query {
	enum ruxc_gp_class class;	/* 0: nothing to ask */
	u8 attempts;
	u8 reports;			/* since the last request */
	bool used;			/* a stick that has its input device */
	/*
	 * The latest report of a stick, which reports only changes: a new
	 * input device starts with this one.
	 */
	u8 last[RUXC_STICK_REPORT];
	u8 last_len;

	/* What a wheel said so far. */
	enum ruxc_wheel_model model;
	bool configured, seen;
	s32 centre;
	s32 limits[RUXC_PEDALS];
	s8 gears;			/* -1: no shifter */
	u8 skip;			/* states still to pass over */
};

/* What to do when it is time to ask (again). */
enum ruxc_query_step {
	RUXC_QUERY_NOTHING,
	RUXC_QUERY_SEND,		/* the request */
	RUXC_QUERY_ASSUME,		/* use it as this; it may still answer */
};

/* What an input report means to the query. */
enum ruxc_query_report {
	RUXC_QUERY_INPUT,		/* it is for the input device */
	RUXC_QUERY_READY,		/* all is known: the first one to show */
	RUXC_QUERY_WAIT,
	RUXC_QUERY_ASK,		/* it is time to ask */
};

void ruxc_query_init(struct ruxc_query *q, enum ruxc_gp_class class,
		     u16 vendor, u16 product);
enum ruxc_query_step ruxc_query_ask(struct ruxc_query *q, u8 *request,
				    size_t *len, bool *silent,
				    struct ruxc_controls *k);
enum ruxc_query_report ruxc_query_report(struct ruxc_query *q, const u8 *p,
					 size_t len, struct ruxc_controls *k);
bool ruxc_query_config(struct ruxc_query *q, const u8 *p, size_t len,
		       struct ruxc_controls *k);

#endif /* RUXC_CONTROLS_H */
