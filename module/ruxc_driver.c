// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The device drivers of ruxc_driver.h. How reports are read is in
 * ruxc_gamepad.c and ruxc_controls.c, which know no input device; here
 * their controls go to one. Class names from xone and the xbox_gip patches,
 * see NOTICE.md. Covered by ruxc_kunit.c.
 */
#include <linux/array_size.h>
#include <linux/errno.h>
#include <linux/input.h>
#include <linux/string.h>

#include "ruxc_driver.h"
#include "ruxc_gip.h"

/* ---- gamepads ---- */

static int gamepad_start(struct ruxc_gip_client *a)
{
	if (a->feat.paddles != RUXC_GP_PADDLES_ELITE2_RAW)
		return 0;
	return ruxc_gip_raw_request(a);
}

static int gamepad_setup_input(struct ruxc_gip_client *a,
			       struct input_dev *input)
{
	const struct ruxc_gip_input *d = a->driver_data;
	const struct ruxc_gp_axis *x;
	int i;

	for (i = 0; i < RUXC_GP_KEYS; i++)
		if (ruxc_gp_has_key(&d->feat, i))
			input_set_capability(input, EV_KEY, ruxc_gp_keys[i]);
	for (i = 0; i < RUXC_GP_AXES; i++) {
		if (!ruxc_gp_has_axis(&d->feat, i))
			continue;
		x = &ruxc_gp_axes[i];
		input_set_abs_params(input, x->code, x->min,
				     i == RUXC_GP_AXIS_PROFILE ?
				     ruxc_gp_profile_max(&d->feat) : x->max,
				     x->fuzz, x->flat);
	}
	return 0;
}

static void gamepad_show(const struct ruxc_gip_input *d,
			 struct input_dev *input)
{
	int i;

	for (i = 0; i < RUXC_GP_KEYS; i++)
		if (ruxc_gp_has_key(&d->feat, i))
			input_report_key(input, ruxc_gp_keys[i],
					 d->st.keys & BIT(i));
	for (i = 0; i < RUXC_GP_AXES; i++)
		if (ruxc_gp_has_axis(&d->feat, i))
			input_report_abs(input, ruxc_gp_axes[i].code,
					 d->st.abs[i]);
}

static int gamepad_handle_input_report(struct ruxc_gip_client *a,
				       struct input_dev *input,
				       const u8 *bytes, int num_bytes)
{
	struct ruxc_gip_input *d = a->driver_data;
	int err = ruxc_gp_input(&d->feat, &d->st, bytes, num_bytes);

	if (!err)
		gamepad_show(d, input);
	return err;
}

static int gamepad_handle_raw_report(struct ruxc_gip_client *a,
				     struct input_dev *input,
				     const u8 *bytes, int num_bytes)
{
	struct ruxc_gip_input *d = a->driver_data;
	int err = ruxc_gp_raw_report(&d->feat, &d->st, bytes, num_bytes);

	if (!err)
		gamepad_show(d, input);
	return err;
}

const struct ruxc_gip_driver ruxc_driver_gamepad = {
	.types = (const char *const[]) { "Windows.Xbox.Input.Gamepad", NULL },
	.class = RUXC_GP_CLASS_GAMEPAD,
	.name = RUXC_GP_NAME,
	.start = gamepad_start,
	.setup_input = gamepad_setup_input,
	.handle_input_report = gamepad_handle_input_report,
	.handle_raw_report = gamepad_handle_raw_report,
};

/* ---- instruments, arcade sticks and wheels: struct ruxc_controls ---- */

static int controls_setup_input(struct ruxc_gip_client *a,
				struct input_dev *input)
{
	const struct ruxc_gip_input *d = a->driver_data;
	const struct ruxc_controls *k = &d->controls;
	int i;

	for (i = 0; i < k->n_keys; i++)
		input_set_capability(input, EV_KEY, k->keys[i]);
	for (i = 0; i < k->n_axes; i++)
		input_set_abs_params(input, k->axes[i].code, k->axes[i].min,
				     k->axes[i].max, k->axes[i].fuzz,
				     k->axes[i].flat);
	return 0;
}

static void controls_show(const struct ruxc_gip_input *d,
			  struct input_dev *input)
{
	const struct ruxc_controls *k = &d->controls;
	int i;

	for (i = 0; i < k->n_keys; i++)
		input_report_key(input, k->keys[i], d->st.keys & BIT(i));
	for (i = 0; i < k->n_axes; i++)
		input_report_abs(input, k->axes[i].code, d->st.abs[i]);
}

static int controls_handle_input_report(struct ruxc_gip_client *a,
					struct input_dev *input,
					const u8 *bytes, int num_bytes)
{
	struct ruxc_gip_input *d = a->driver_data;
	int err = ruxc_controls_input(&d->controls, &d->st, bytes, num_bytes);

	if (!err)
		controls_show(d, input);
	return err;
}

/*
 * xone: the Mad Catz instruments wait for an acknowledgment they do not ask
 * for, and work without the handshake once told that it is complete.
 */
static const struct ruxc_gip_driver driver_stratocaster = {
	.types = (const char *const[]) {
		"MadCatz.Xbox.Guitar.Stratocaster", NULL
	},
	.class = RUXC_GP_CLASS_STRATOCASTER,
	.name = "Mad Catz Rock Band 4 Stratocaster",
	.start = ruxc_gip_skip_security,
	.setup_input = controls_setup_input,
	.handle_input_report = controls_handle_input_report,
};

static const struct ruxc_gip_driver driver_jaguar = {
	.types = (const char *const[]) { "PDP.Xbox.Guitar.Jaguar", NULL },
	.class = RUXC_GP_CLASS_JAGUAR,
	.name = "PDP Rock Band 4 Jaguar",
	.start = ruxc_gip_start_security,
	.setup_input = controls_setup_input,
	.handle_input_report = controls_handle_input_report,
};

static const struct ruxc_gip_driver driver_drums = {
	.types = (const char *const[]) { "MadCatz.Xbox.Drums.Glam", NULL },
	.class = RUXC_GP_CLASS_DRUMS,
	.name = "Mad Catz Rock Band 4 Drum Kit",
	.start = ruxc_gip_skip_security,
	.setup_input = controls_setup_input,
	.handle_input_report = controls_handle_input_report,
};

/*
 * Sticks and wheels are asked which controls they have by the GIP layer
 * (struct ruxc_query), where xbox_gip has init() and a handler of the
 * answer: ours are asked only on a protected link, and again if they are
 * silent.
 */
static const struct ruxc_gip_driver driver_arcade_stick = {
	.types = (const char *const[]) {
		"Windows.Xbox.Input.ArcadeStick",
		"Microsoft.Xbox.Input.ArcadeStick",
		NULL
	},
	.class = RUXC_GP_CLASS_ARCADE_STICK,
	.name = "Xbox Arcade Stick",
	.setup_input = controls_setup_input,
	.handle_input_report = controls_handle_input_report,
};

static const struct ruxc_gip_driver driver_wheel = {
	.types = (const char *const[]) {
		"Windows.Xbox.Input.Wheel",
		"Microsoft.Xbox.Input.Wheel",
		NULL
	},
	.class = RUXC_GP_CLASS_WHEEL,
	.name = "Xbox Racing Wheel",
	.setup_input = controls_setup_input,
	.handle_input_report = controls_handle_input_report,
};

static const struct ruxc_gip_driver driver_trueforce_wheel = {
	.types = (const char *const[]) {
		"Logi.Xbox.Input.TrueForceWheel", NULL
	},
	.class = RUXC_GP_CLASS_TRUEFORCE,
	.name = "Xbox Racing Wheel",
	.setup_input = controls_setup_input,
	.handle_input_report = controls_handle_input_report,
};

/* ---- no input device: ruxc_headset.c, ruxc_chatpad.c ---- */

static const struct ruxc_gip_driver driver_headset = {
	.types = (const char *const[]) { "Windows.Xbox.Input.Headset", NULL },
	.class = RUXC_GP_CLASS_HEADSET,
};

static const struct ruxc_gip_driver driver_chatpad = {
	.types = (const char *const[]) { "Windows.Xbox.Input.Chatpad", NULL },
	.class = RUXC_GP_CLASS_CHATPAD,
};

static const struct ruxc_gip_driver *const drivers[] = {
	&ruxc_driver_gamepad,
	&driver_headset,
	&driver_chatpad,
	&driver_stratocaster,
	&driver_jaguar,
	&driver_drums,
	&driver_arcade_stick,
	&driver_wheel,
	&driver_trueforce_wheel,
};

/**
 * ruxc_gip_find_driver() - the driver of a class
 * @class: what the device is
 *
 * Return: the driver, or NULL for RUXC_GP_CLASS_OTHER.
 */
const struct ruxc_gip_driver *ruxc_gip_find_driver(enum ruxc_gp_class class)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(drivers); i++)
		if (drivers[i]->class == class)
			return drivers[i];
	return NULL;
}

/**
 * ruxc_gip_class_of_type() - the class that a name stands for
 * @type: class name from an identify reply, not terminated
 * @len: its length
 *
 * Return: the class of the driver that lists it, or RUXC_GP_CLASS_OTHER.
 */
enum ruxc_gp_class ruxc_gip_class_of_type(const u8 *type, size_t len)
{
	const char *const *t;
	int i;

	for (i = 0; i < ARRAY_SIZE(drivers); i++)
		for (t = drivers[i]->types; *t; t++)
			if (strlen(*t) == len && !memcmp(type, *t, len))
				return drivers[i]->class;
	return RUXC_GP_CLASS_OTHER;
}

/**
 * ruxc_gip_release() - let go of every control
 * @d: state of @input
 * @input: an input device whose controller reports nothing any more
 *
 * Zero is the rest position on every axis. The profile of an Elite is no
 * control and stays. The caller does input_sync().
 */
void ruxc_gip_release(struct ruxc_gip_input *d, struct input_dev *input)
{
	s32 profile = d->st.abs[RUXC_GP_AXIS_PROFILE];

	memset(&d->st, 0, sizeof(d->st));
	if (d->controls.class) {
		controls_show(d, input);
		return;
	}
	d->st.abs[RUXC_GP_AXIS_PROFILE] = profile;
	gamepad_show(d, input);
}

/**
 * ruxc_gip_guide_button() - a virtual key (0x07), the same for every device
 * @a: client; its driver_data is that of @input
 * @input: its input device
 * @bytes: payload
 * @num_bytes: its length
 *
 * Every control is reported; the input core drops unchanged values.
 *
 * Return: 0, or a negative error for one that cannot be read.
 */
int ruxc_gip_guide_button(struct ruxc_gip_client *a, struct input_dev *input,
			  const u8 *bytes, int num_bytes)
{
	struct ruxc_gip_input *d = a->driver_data;
	int err = ruxc_gp_virtual_key(&d->st, bytes, num_bytes);

	if (err)
		return err;
	if (d->controls.class)
		controls_show(d, input);
	else
		gamepad_show(d, input);
	return 0;
}
