// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * One power supply device per connected gamepad, instrument, arcade stick or
 * wheel, as xone registers it (driver/common.c): type Battery, scope Device,
 * the level the controller reports (it reports no percentage). The values are
 * decoded in ruxc_gamepad.c.
 *
 * Updates come under the session lock; the properties are read from any
 * process context, each on its own, so the fields need no lock.
 */
#include <linux/err.h>
#include <linux/power_supply.h>
#include <linux/slab.h>

#include "ruxc.h"

struct ruxc_battery {
	struct power_supply *psy;
	struct power_supply_desc desc;
	struct ruxc_gp_battery state;
	char name[32];
	const char *model;		/* constant */
};

static const enum power_supply_property ruxc_battery_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_SCOPE,
	POWER_SUPPLY_PROP_MODEL_NAME,
};

static struct device *ruxc_dev_of(struct ruxc_dev *xd)
{
	return &xd->intf->dev;
}

static int ruxc_battery_get(struct power_supply *psy,
			    enum power_supply_property prop,
			    union power_supply_propval *val)
{
	struct ruxc_battery *b = power_supply_get_drvdata(psy);

	switch (prop) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = READ_ONCE(b->state.status);
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = READ_ONCE(b->state.health);
		return 0;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = READ_ONCE(b->state.present);
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		val->intval = READ_ONCE(b->state.level);
		return 0;
	case POWER_SUPPLY_PROP_SCOPE:
		val->intval = POWER_SUPPLY_SCOPE_DEVICE;
		return 0;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = b->model;
		return 0;
	default:
		return -EINVAL;
	}
}

/**
 * ruxc_battery_add() - battery of a controller with an input device
 * @xd: device
 * @c: client, under the session lock
 *
 * Starts with the last reading, which may be from before authentication.
 */
void ruxc_battery_add(struct ruxc_dev *xd, struct ruxc_client *c)
{
	struct power_supply_config config = {};
	struct ruxc_battery *b;
	const char *model;
	int err;

	if (c->battery || !c->gip)
		return;
	model = c->gip->driver ? c->gip->driver->name : NULL;
	if (!model)
		return;
	b = kzalloc_obj(*b, GFP_KERNEL);
	if (!b) {
		err = -ENOMEM;
		goto fail;
	}
	snprintf(b->name, sizeof(b->name), "ruxone_c-rx%dgip%d-battery",
		 xd->index, c->wcid);
	b->model = model;
	b->state = c->reading;
	b->desc.name = b->name;
	b->desc.type = POWER_SUPPLY_TYPE_BATTERY;
	b->desc.properties = ruxc_battery_props;
	b->desc.num_properties = ARRAY_SIZE(ruxc_battery_props);
	b->desc.get_property = ruxc_battery_get;
	config.drv_data = b;
	b->psy = power_supply_register(ruxc_controller_parent(c), &b->desc, &config);
	if (IS_ERR(b->psy)) {
		err = PTR_ERR(b->psy);
		goto fail;
	}
	c->battery = b;
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: battery %s registered\n",
			     c->wcid, b->name);
	return;
fail:
	kfree(b);
	dev_err_ratelimited(ruxc_dev_of(xd), "client %d: no battery (%d)\n", c->wcid, err);
}

/**
 * ruxc_battery_status() - a STATUS message, also before authentication
 * @c: client, under the session lock
 * @data: payload
 * @len: its length
 *
 * Userspace hears of it only when the reading changed.
 */
void ruxc_battery_status(struct ruxc_client *c, const u8 *data, size_t len)
{
	struct ruxc_battery *b = c->battery;
	struct ruxc_gp_battery r;

	if (ruxc_gp_battery(&r, data, len) ||
	    ruxc_gp_battery_equal(&r, &c->reading))
		return;
	c->reading = r;
	if (!b)
		return;
	WRITE_ONCE(b->state.status, r.status);
	WRITE_ONCE(b->state.level, r.level);
	WRITE_ONCE(b->state.health, r.health);
	WRITE_ONCE(b->state.present, r.present);
	power_supply_changed(b->psy);
}

/**
 * ruxc_battery_remove() - unregister a client's battery
 * @xd: device
 * @c: client, under the session lock (or after ruxc_session_stop())
 *
 * Waits for readers of the properties; they never take the session lock.
 */
void ruxc_battery_remove(struct ruxc_dev *xd, struct ruxc_client *c)
{
	struct ruxc_battery *b = c->battery;

	if (!b)
		return;
	c->battery = NULL;
	power_supply_unregister(b->psy);
	kfree(b);
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: battery removed\n", c->wcid);
}
