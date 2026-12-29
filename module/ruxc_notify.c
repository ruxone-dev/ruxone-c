// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The "change" uevents of the devices in /sys/class/ruxone_c. A burst of
 * changes becomes one event that names each changed attribute once. The
 * variable is called the same in the ruxone module, so that one program can
 * follow both.
 */
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/workqueue.h>

#include "ruxc_sysfs.h"

#define RUXC_NOTIFY_MS 100

static void ruxc_notify_work(struct work_struct *work)
{
	struct ruxc_notify *notify = container_of(to_delayed_work(work),
						  struct ruxc_notify, work);
	char changed[128];
	char *envp[2] = { changed };
	const char *sep = "";
	unsigned int what;
	unsigned int i;
	int len;

	spin_lock(&notify->lock);
	what = notify->changed;
	notify->changed = 0;
	notify->next = jiffies + msecs_to_jiffies(RUXC_NOTIFY_MS);
	spin_unlock(&notify->lock);
	if (!what)
		return;

	len = scnprintf(changed, sizeof(changed), "RUXONE_CHANGED=");
	for (i = 0; i < notify->count; i++) {
		if (!(what & BIT(i)))
			continue;
		len += scnprintf(changed + len, sizeof(changed) - len, "%s%s",
				 sep, notify->names[i]);
		sep = " ";
	}
	kobject_uevent_env(&notify->dev->kobj, KOBJ_CHANGE, envp);
}

void ruxc_notify_init(struct ruxc_notify *notify, struct device *dev,
		      const char * const *names, unsigned int count)
{
	notify->dev = dev;
	notify->names = names;
	notify->count = count;
	spin_lock_init(&notify->lock);
	notify->next = jiffies;
	INIT_DELAYED_WORK(&notify->work, ruxc_notify_work);
}

/* Announce @what (one bit per name) soon. Process context. */
void ruxc_notify_changed(struct ruxc_notify *notify, unsigned int what)
{
	unsigned long now = jiffies;
	unsigned long delay = 0;

	if (!what)
		return;

	spin_lock(&notify->lock);
	if (!notify->stopped) {
		notify->changed |= what;
		/* Bounded: after a long quiet time jiffies may have wrapped. */
		if (time_before(now, notify->next))
			delay = min(notify->next - now,
				    msecs_to_jiffies(RUXC_NOTIFY_MS));
		/* Does nothing if one is already on its way. */
		queue_delayed_work(system_percpu_wq, &notify->work, delay);
	}
	spin_unlock(&notify->lock);
}

/* Announce nothing any more; waits for an event being sent. */
void ruxc_notify_stop(struct ruxc_notify *notify)
{
	spin_lock(&notify->lock);
	notify->stopped = true;
	spin_unlock(&notify->lock);
	cancel_delayed_work_sync(&notify->work);
}
