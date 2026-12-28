/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What the files behind /sys/class/ruxone_c share (ruxc_receiver.c,
 * ruxc_controller.c): the class and the "change" uevents.
 */
#ifndef RUXC_SYSFS_H
#define RUXC_SYSFS_H

#include <linux/device/class.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/workqueue.h>

struct device;

extern const struct class ruxc_class;

/*
 * Announces changes of a device's attributes with "change" uevents that name
 * them in RUXONE_CHANGED, at most one per 100 ms (ruxc_notify.c).
 */
struct ruxc_notify {
	struct device *dev;
	/* What bit N of a change is called. */
	const char * const *names;
	unsigned int count;
	/* Protects the fields below. */
	spinlock_t lock;
	/* Not announced yet. */
	unsigned int changed;
	/* Earliest time of the next announcement (jiffies). */
	unsigned long next;
	bool stopped;
	struct delayed_work work;
};

void ruxc_notify_init(struct ruxc_notify *notify, struct device *dev,
		      const char * const *names, unsigned int count);
void ruxc_notify_changed(struct ruxc_notify *notify, unsigned int what);
void ruxc_notify_stop(struct ruxc_notify *notify);

#endif /* RUXC_SYSFS_H */
