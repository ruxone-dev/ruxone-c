/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Device drivers above the GIP layer: one struct ruxc_gip_driver for each
 * kind of device, picked by the class names in its identify reply. The table
 * has the shape of struct gip_driver in the proposed in-kernel xbox_gip
 * driver, to make it easier to move a device from one to the other: struct
 * ruxc_gip_client stands in the place of its struct gip_attachment. What
 * differs is said at the members and in docs/architecture.md "Interfaces".
 */
#ifndef RUXC_DRIVER_H
#define RUXC_DRIVER_H

#include <linux/types.h>

#include "ruxc_controls.h"
#include "ruxc_gamepad.h"

struct ruxc_gip_client;
struct input_dev;

struct ruxc_gip_driver {
	const char *const *types;	/* class names, NULL at the end */
	enum ruxc_gp_class class;	/* the same for our own code */
	const char *name;		/* of the input device and battery */

	/*
	 * After POWER on. A gamepad's asks for raw reports where needed, and
	 * the LED follows. An instrument's starts or skips the authentication;
	 * skipping makes it ready, so its input device exists before this
	 * returns. A failed one is called again. Not init() of xbox_gip, whose
	 * core does all this itself.
	 */
	int (*start)(struct ruxc_gip_client *a);
	/*
	 * Tell a new input device what it has. a->driver_data is its struct
	 * ruxc_gip_input. Without this one there is no input device.
	 */
	int (*setup_input)(struct ruxc_gip_client *a, struct input_dev *input);
	/*
	 * An input report (0x20). The caller does input_sync(). An error is a
	 * report that cannot be read; it changed nothing then.
	 */
	int (*handle_input_report)(struct ruxc_gip_client *a,
				   struct input_dev *input, const u8 *bytes,
				   int num_bytes);
	/* The same for a raw report (0x0c), which only an Elite 2 sends. */
	int (*handle_raw_report)(struct ruxc_gip_client *a,
				 struct input_dev *input, const u8 *bytes,
				 int num_bytes);
};

/* What belongs to one input device, for its driver. */
struct ruxc_gip_input {
	const struct ruxc_gip_driver *driver;
	struct ruxc_gp_features feat;	/* of a gamepad */
	struct ruxc_controls controls;	/* of any other; class 0: a gamepad */
	struct ruxc_gp_state st;
};

extern const struct ruxc_gip_driver ruxc_driver_gamepad;

const struct ruxc_gip_driver *ruxc_gip_find_driver(enum ruxc_gp_class class);
enum ruxc_gp_class ruxc_gip_class_of_type(const u8 *type, size_t len);
void ruxc_gip_release(struct ruxc_gip_input *d, struct input_dev *input);
int ruxc_gip_guide_button(struct ruxc_gip_client *a, struct input_dev *input,
			  const u8 *bytes, int num_bytes);

#endif /* RUXC_DRIVER_H */
