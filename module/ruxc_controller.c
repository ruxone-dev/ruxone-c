// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Controller devices: one device rx<R>gip<N> in /sys/class/ruxone_c per
 * associated controller, below its receiver's. Its input device, battery and
 * Guide light are its children. The ruxone module has the same files in a
 * class of its own, from where this code comes.
 *
 * The status changes under the session lock. A write to "disconnect", "chatpad"
 * or a rumble file stores the wish and queues the session's work that takes it,
 * with ruxc_controller_take_disconnect(), ruxc_controller_chatpad() or
 * ruxc_controller_take_rumble().
 * The files never take the session lock: the device is removed under it and
 * that waits for them.
 *
 * The serial number identifies somebody's controller: only root may read it,
 * and it must not appear in a log line or uevent.
 */
#include <linux/array_size.h>
#include <linux/atomic.h>
#include <linux/bits.h>
#include <linux/device.h>
#include <linux/kstrtox.h>
#include <linux/minmax.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/timekeeping.h>

#include "ruxc.h"
#include "ruxc_sysfs.h"

enum ruxc_controller_change {
	RUXC_CHANGED_STATE = BIT(0),
	RUXC_CHANGED_IDS = BIT(1),
	RUXC_CHANGED_FIRMWARE_VERSION = BIT(2),
	RUXC_CHANGED_BATTERY_TYPE = BIT(3),
	RUXC_CHANGED_SERIAL = BIT(4),
	RUXC_CHANGED_TRIGGER_RUMBLE = BIT(5),
	RUXC_CHANGED_AUTHENTICATED = BIT(6),
	RUXC_CHANGED_CHATPAD = BIT(7),
};

/* In the order of the bits above. */
static const char * const ruxc_controller_changes[] = {
	"state", "ids", "firmware_version", "battery_type", "serial",
	"trigger_rumble", "authenticated", "chatpad",
};

struct ruxc_controller {
	struct device dev;
	struct ruxc_dev *xd;
	/* Fixed while the device exists. */
	u8 slot;
	bool paired;
	u64 connected_since;
	/* Protects the status, the serial number, chatpad and the rumble files. */
	struct mutex lock;
	struct ruxc_controller_status status;
	char serial[RUXC_GIP_SERIAL_MAX + 1];
	/* A Chatpad on it may type. Never without a known serial number. */
	bool chatpad;
	struct ruxc_gp_rumble_files rumble;
	/* Switching off was asked for and not taken yet. */
	atomic_t disconnect;
	struct ruxc_notify notify;
};

static const char * const ruxc_controller_states[] = {
	[RUXC_CONTROLLER_CONNECTING] = "connecting",
	[RUXC_CONTROLLER_AUTHENTICATING] = "authenticating",
	[RUXC_CONTROLLER_CONNECTED] = "connected",
	[RUXC_CONTROLLER_FAILED] = "failed",
};

static const char * const ruxc_battery_types[] = {
	[RUXC_GP_BATTERY_UNKNOWN] = "unknown",
	[RUXC_GP_BATTERY_NONE] = "none",
	[RUXC_GP_BATTERY_STANDARD] = "standard",
	[RUXC_GP_BATTERY_RECHARGEABLE] = "rechargeable",
};

static const char * const ruxc_serial_states[] = {
	[RUXC_GIP_SERIAL_WAIT] = "pending",
	[RUXC_GIP_SERIAL_ASKED] = "pending",
	[RUXC_GIP_SERIAL_KNOWN] = "known",
	[RUXC_GIP_SERIAL_NONE] = "none",
};

static struct ruxc_controller *to_controller(struct device *dev)
{
	return container_of(dev, struct ruxc_controller, dev);
}

static ssize_t state_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%s\n",
			  ruxc_controller_states[ctl->status.state]);
}
static DEVICE_ATTR_RO(state);

static ssize_t authenticated_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%d\n", ctl->status.authenticated);
}
static DEVICE_ATTR_RO(authenticated);

static ssize_t vendor_id_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%04x\n", ctl->status.vendor);
}
static DEVICE_ATTR_RO(vendor_id);

static ssize_t product_id_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%04x\n", ctl->status.product);
}
static DEVICE_ATTR_RO(product_id);

/* Empty until the controller announced itself. */
static ssize_t firmware_version_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	if (!ctl->status.announced)
		return sysfs_emit(buf, "\n");
	return sysfs_emit(buf, "%u.%u\n", ctl->status.firmware[0],
			  ctl->status.firmware[1]);
}
static DEVICE_ATTR_RO(firmware_version);

/* All four numbers of a version from the announce, empty before it. */
static ssize_t ruxc_controller_version_show(struct ruxc_controller *ctl,
					    const u16 *version, char *buf)
{
	guard(mutex)(&ctl->lock);
	if (!ctl->status.announced)
		return sysfs_emit(buf, "\n");
	return sysfs_emit(buf, "%u.%u.%u.%u\n", version[0], version[1],
			  version[2], version[3]);
}

static ssize_t firmware_version_full_show(struct device *dev,
					  struct device_attribute *attr,
					  char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	return ruxc_controller_version_show(ctl,
					    ctl->status.firmware, buf);
}
static DEVICE_ATTR_RO(firmware_version_full);

static ssize_t hardware_version_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	return ruxc_controller_version_show(ctl,
					    ctl->status.hardware, buf);
}
static DEVICE_ATTR_RO(hardware_version);

static ssize_t battery_type_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%s\n",
			  ruxc_battery_types[ctl->status.battery]);
}
static DEVICE_ATTR_RO(battery_type);

static ssize_t slot_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	return sysfs_emit(buf, "%u\n", to_controller(dev)->slot);
}
static DEVICE_ATTR_RO(slot);

static ssize_t connected_since_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%llu\n", to_controller(dev)->connected_since);
}
static DEVICE_ATTR_RO(connected_since);

static ssize_t paired_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	return sysfs_emit(buf, "%d\n", to_controller(dev)->paired);
}
static DEVICE_ATTR_RO(paired);

static ssize_t serial_state_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%s\n",
			  ruxc_serial_states[ctl->status.serial]);
}
static DEVICE_ATTR_RO(serial_state);

/* Empty unless serial_state is "known". */
static ssize_t serial_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	if (ctl->status.serial != RUXC_GIP_SERIAL_KNOWN)
		return sysfs_emit(buf, "\n");
	return sysfs_emit(buf, "%s\n", ctl->serial);
}
static DEVICE_ATTR_ADMIN_RO(serial);

/*
 * Whether a Chatpad on this controller may type. The handshake does not prove
 * who a controller is, so anybody in radio range could offer one: it takes a
 * serial number by which the writer knows the controller.
 */
static ssize_t chatpad_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%d\n", ctl->chatpad);
}

static ssize_t chatpad_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct ruxc_controller *ctl = to_controller(dev);
	u8 value;

	if (kstrtou8(buf, 10, &value) || value > 1)
		return -EINVAL;

	scoped_guard(mutex, &ctl->lock) {
		if (value && ctl->status.serial != RUXC_GIP_SERIAL_KNOWN)
			return -EAGAIN;
		if (value == ctl->chatpad)
			return count;
		ctl->chatpad = value;
		ruxc_notify_changed(&ctl->notify, RUXC_CHANGED_CHATPAD);
	}
	ruxc_chatpads_kick(ctl->xd);
	return count;
}
static DEVICE_ATTR_RW(chatpad);

/* Whether a game's rumble plays on the trigger motors too. */
static ssize_t trigger_rumble_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%d\n", ctl->rumble.follow);
}

static ssize_t trigger_rumble_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct ruxc_controller *ctl = to_controller(dev);
	u8 value;

	if (kstrtou8(buf, 10, &value) || value > 1)
		return -EINVAL;

	scoped_guard(mutex, &ctl->lock) {
		if (value == ctl->rumble.follow)
			return count;
		ctl->rumble.follow = value;
		ruxc_notify_changed(&ctl->notify,
				    RUXC_CHANGED_TRIGGER_RUMBLE);
	}
	ruxc_rumble_kick(ctl->xd);
	return count;
}
static DEVICE_ATTR_RW(trigger_rumble);

/* Strength of a game's rumble in percent. */
static ssize_t rumble_strength_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct ruxc_controller *ctl = to_controller(dev);

	guard(mutex)(&ctl->lock);
	return sysfs_emit(buf, "%u\n", ctl->rumble.strength);
}

static ssize_t rumble_strength_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct ruxc_controller *ctl = to_controller(dev);
	u8 strength;

	if (kstrtou8(buf, 10, &strength) || strength > 100)
		return -EINVAL;

	scoped_guard(mutex, &ctl->lock)
		ctl->rumble.strength = strength;
	ruxc_rumble_kick(ctl->xd);
	return count;
}
static DEVICE_ATTR_RW(rumble_strength);

/* Run both main motors for a moment. */
static ssize_t test_rumble_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct ruxc_controller *ctl = to_controller(dev);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;

	scoped_guard(mutex, &ctl->lock) {
		if (ctl->status.state != RUXC_CONTROLLER_CONNECTED)
			return -EAGAIN;
		ctl->rumble.test = true;
	}
	ruxc_rumble_kick(ctl->xd);
	return count;
}
static DEVICE_ATTR_WO(test_rumble);

/* Read exactly @count numbers separated by single spaces. */
static int parse_numbers(const char *buf, u16 *values, unsigned int count)
{
	char copy[32];
	char *rest = copy;
	unsigned int n = 0;
	char *word;

	if (strscpy(copy, buf) < 0)
		return -EINVAL;
	while ((word = strsep(&rest, " "))) {
		if (n == count || kstrtou16(word, 10, &values[n++]))
			return -EINVAL;
	}
	return n == count ? 0 : -EINVAL;
}

/* Run the trigger motors: "<left> <right> <milliseconds>". */
static ssize_t rumble_triggers_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct ruxc_controller *ctl = to_controller(dev);
	u16 values[3];

	if (parse_numbers(buf, values, ARRAY_SIZE(values)))
		return -EINVAL;
	if (values[0] > 100 || values[1] > 100 || !values[2] ||
	    values[2] > 5000)
		return -EINVAL;

	scoped_guard(mutex, &ctl->lock) {
		if (ctl->status.state != RUXC_CONTROLLER_CONNECTED)
			return -EAGAIN;
		ctl->rumble.left = values[0];
		ctl->rumble.right = values[1];
		ctl->rumble.ms = values[2];
		ctl->rumble.triggers = true;
	}
	ruxc_rumble_kick(ctl->xd);
	return count;
}
static DEVICE_ATTR_WO(rumble_triggers);

/* Switch the controller off. */
static ssize_t disconnect_store(struct device *dev,
				struct device_attribute *attr, const char *buf,
				size_t count)
{
	struct ruxc_controller *ctl = to_controller(dev);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;

	atomic_set(&ctl->disconnect, 1);
	ruxc_disconnect_kick(ctl->xd);
	return count;
}
static DEVICE_ATTR_WO(disconnect);

static struct attribute *ruxc_controller_attrs[] = {
	&dev_attr_state.attr,
	&dev_attr_authenticated.attr,
	&dev_attr_vendor_id.attr,
	&dev_attr_product_id.attr,
	&dev_attr_firmware_version.attr,
	&dev_attr_firmware_version_full.attr,
	&dev_attr_hardware_version.attr,
	&dev_attr_battery_type.attr,
	&dev_attr_slot.attr,
	&dev_attr_connected_since.attr,
	&dev_attr_paired.attr,
	&dev_attr_serial_state.attr,
	&dev_attr_serial.attr,
	&dev_attr_chatpad.attr,
	&dev_attr_trigger_rumble.attr,
	&dev_attr_rumble_strength.attr,
	&dev_attr_test_rumble.attr,
	&dev_attr_rumble_triggers.attr,
	&dev_attr_disconnect.attr,
	NULL,
};
ATTRIBUTE_GROUPS(ruxc_controller);

static void ruxc_controller_release(struct device *dev)
{
	kfree(to_controller(dev));
}

static const struct device_type ruxc_controller_type = {
	/* DEVTYPE in the uevents. */
	.name = "controller",
	.groups = ruxc_controller_groups,
	.release = ruxc_controller_release,
};

/**
 * ruxc_controller_add() - the device of a controller that just associated
 * @xd: device
 * @c: client, under the session lock
 * @paired: it was paired right before
 *
 * Its state is "connecting". Without the device (out of memory) the
 * controller still works.
 */
void ruxc_controller_add(struct ruxc_dev *xd, struct ruxc_client *c,
			 bool paired)
{
	struct ruxc_controller *ctl;
	int err;

	ctl = kzalloc_obj(*ctl, GFP_KERNEL);
	if (!ctl) {
		err = -ENOMEM;
		goto fail;
	}
	ctl->xd = xd;
	ctl->slot = c->wcid;
	ctl->paired = paired;
	ctl->connected_since = ktime_to_ms(ktime_get_boottime());
	ctl->rumble.strength = 100;
	mutex_init(&ctl->lock);
	device_initialize(&ctl->dev);
	ruxc_notify_init(&ctl->notify, &ctl->dev, ruxc_controller_changes,
			 ARRAY_SIZE(ruxc_controller_changes));
	ctl->dev.class = &ruxc_class;
	ctl->dev.type = &ruxc_controller_type;
	ctl->dev.parent = ruxc_receiver_device(xd->rx);
	err = dev_set_name(&ctl->dev, "rx%dgip%u", xd->index, c->wcid);
	if (!err)
		err = device_add(&ctl->dev);
	if (err) {
		put_device(&ctl->dev);
		goto fail;
	}
	c->controller = ctl;
	return;
fail:
	dev_err_ratelimited(&xd->intf->dev, "client %d: no controller device (%d)\n",
			    c->wcid, err);
}

/* Parent of the input device, battery and light of client @c. */
struct device *ruxc_controller_parent(struct ruxc_client *c)
{
	return c->controller ? &c->controller->dev : &c->xd->intf->dev;
}

/* Take over @status, if @ctl is not NULL, and announce what changed. */
void ruxc_controller_update(struct ruxc_controller *ctl,
			    const struct ruxc_controller_status *status)
{
	const struct ruxc_controller_status *old;
	unsigned int what = 0;

	if (!ctl)
		return;

	guard(mutex)(&ctl->lock);
	old = &ctl->status;
	if (status->state != old->state)
		what |= RUXC_CHANGED_STATE;
	if (status->vendor != old->vendor || status->product != old->product)
		what |= RUXC_CHANGED_IDS;
	if (status->announced != old->announced ||
	    memcmp(status->firmware, old->firmware, sizeof(old->firmware)) ||
	    memcmp(status->hardware, old->hardware, sizeof(old->hardware)))
		what |= RUXC_CHANGED_FIRMWARE_VERSION;
	if (status->battery != old->battery)
		what |= RUXC_CHANGED_BATTERY_TYPE;
	if (ruxc_serial_states[status->serial] !=
	    ruxc_serial_states[old->serial])
		what |= RUXC_CHANGED_SERIAL;
	if (status->authenticated != old->authenticated)
		what |= RUXC_CHANGED_AUTHENTICATED;
	/* It was switched on for the controller with that number. */
	if (status->serial != RUXC_GIP_SERIAL_KNOWN && ctl->chatpad) {
		ctl->chatpad = false;
		what |= RUXC_CHANGED_CHATPAD;
	}
	ctl->status = *status;
	ruxc_notify_changed(&ctl->notify, what);
}

/*
 * Keep the serial number, which is shown once the status says "known".
 * @serial is printable ASCII without a terminating NUL.
 */
void ruxc_controller_set_serial(struct ruxc_controller *ctl,
				const u8 *serial, size_t len)
{
	if (!ctl)
		return;
	len = min(len, RUXC_GIP_SERIAL_MAX);

	guard(mutex)(&ctl->lock);
	/* Also if it was never seen without a number in between. */
	if (ctl->chatpad && (strlen(ctl->serial) != len ||
			     memcmp(ctl->serial, serial, len))) {
		ctl->chatpad = false;
		ruxc_notify_changed(&ctl->notify, RUXC_CHANGED_CHATPAD);
	}
	memcpy(ctl->serial, serial, len);
	ctl->serial[len] = '\0';
}

/* The rumble settings, and the tests asked for since the last call. */
void ruxc_controller_take_rumble(struct ruxc_controller *ctl,
				 struct ruxc_gp_rumble_files *files)
{
	if (!ctl) {
		*files = (struct ruxc_gp_rumble_files){ .strength = 100 };
		return;
	}

	guard(mutex)(&ctl->lock);
	*files = ctl->rumble;
	ctl->rumble.test = false;
	ctl->rumble.triggers = false;
}

/* Whether a Chatpad on it may type. */
bool ruxc_controller_chatpad(struct ruxc_controller *ctl)
{
	if (!ctl)
		return false;

	guard(mutex)(&ctl->lock);
	return ctl->chatpad;
}

/* Whether switching off was asked for since the last call. */
bool ruxc_controller_take_disconnect(struct ruxc_controller *ctl)
{
	return ctl && atomic_xchg(&ctl->disconnect, 0);
}

/**
 * ruxc_controller_remove() - remove a client's device, after its children
 * @c: client, under the session lock (or after ruxc_session_stop())
 */
void ruxc_controller_remove(struct ruxc_client *c)
{
	struct ruxc_controller *ctl = c->controller;

	if (!ctl)
		return;
	c->controller = NULL;
	ruxc_notify_stop(&ctl->notify);
	/* Waits for reads and writes of the files that are in progress. */
	device_unregister(&ctl->dev);
}
