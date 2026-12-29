// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The Guide light (the lit Xbox button) of each authenticated gamepad as an
 * LED class device, as xone registers it (driver/common.c), with a "mode"
 * attribute for the controller's own blink modes. Which message to send
 * when is decided in ruxc_gamepad.c.
 *
 * The LED core may set the brightness in atomic context (triggers), so
 * setting only stores the wanted light and queues the session's light work,
 * which sends it under the session lock, only once the link is encrypted.
 */
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/leds.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/timer.h>

#include "ruxc.h"

struct ruxc_light {
	struct led_classdev cdev;
	char name[40];

	/* Under ruxc_light_lock. */
	struct ruxc_dev *xd;		/* NULL once it is being removed */
	struct ruxc_gp_light want;
	bool pending;			/* want is new to the light work */

	/* Under the session lock. */
	struct ruxc_gp_light_timer timer;
	unsigned int sends, failed;
};

/* Also protects ruxc_session.light_on; taken in atomic context. */
static DEFINE_SPINLOCK(ruxc_light_lock);

static const char * const ruxc_light_names[] = {
	"off", "solid", "fast-blink", "slow-blink", "charging-blink", "ramp",
};

/* The GIP mode of each name. */
static const u8 ruxc_light_modes[] = {
	RUXC_GP_LIGHT_OFF, RUXC_GP_LIGHT_SOLID, RUXC_GP_LIGHT_FAST_BLINK,
	RUXC_GP_LIGHT_SLOW_BLINK, RUXC_GP_LIGHT_CHARGING_BLINK,
	RUXC_GP_LIGHT_RAMP,
};

static_assert(ARRAY_SIZE(ruxc_light_names) == ARRAY_SIZE(ruxc_light_modes));

static struct device *ruxc_dev_of(struct ruxc_dev *xd)
{
	return &xd->intf->dev;
}

static struct ruxc_light *ruxc_light_of(struct led_classdev *cdev)
{
	return container_of(cdev, struct ruxc_light, cdev);
}

static void ruxc_light_want(struct ruxc_light *l, u8 mode, u8 brightness)
{
	unsigned long flags;

	spin_lock_irqsave(&ruxc_light_lock, flags);
	if (l->xd) {
		l->want.mode = mode;
		l->want.brightness = brightness;
		l->pending = true;
		if (l->xd->s.light_on)
			mod_delayed_work(system_percpu_wq, &l->xd->s.light, 0);
	}
	spin_unlock_irqrestore(&ruxc_light_lock, flags);
}

static void ruxc_light_set(struct led_classdev *cdev,
			   enum led_brightness brightness)
{
	ruxc_light_want(ruxc_light_of(cdev), brightness ?
			RUXC_GP_LIGHT_SOLID : RUXC_GP_LIGHT_OFF,
			min_t(unsigned int, brightness, RUXC_GP_LIGHT_MAX));
}

static ssize_t mode_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct ruxc_light *l = ruxc_light_of(dev_get_drvdata(dev));
	u8 mode = READ_ONCE(l->want.mode);
	int i;

	for (i = 0; i < ARRAY_SIZE(ruxc_light_modes); i++)
		if (ruxc_light_modes[i] == mode)
			return sysfs_emit(buf, "%s\n", ruxc_light_names[i]);
	return -EIO;
}

/* A mode other than off keeps the brightness; a dark light gets the default. */
static ssize_t mode_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	unsigned int brightness;
	int i;

	i = sysfs_match_string(ruxc_light_names, buf);
	if (i < 0)
		return i;

	mutex_lock(&cdev->led_access);
	if (led_sysfs_is_disabled(cdev)) {
		mutex_unlock(&cdev->led_access);
		return -EBUSY;
	}
	brightness = cdev->brightness;
	/* As writing brightness 0 does: the user takes over from a trigger. */
	led_trigger_remove(cdev);
	/*
	 * Blink delays written meanwhile can leave the blink timer running
	 * or the LED core's "off" waiting in its work: end both first.
	 */
	timer_delete_sync(&cdev->blink_timer);
	flush_work(&cdev->set_brightness_work);
	if (ruxc_light_modes[i] == RUXC_GP_LIGHT_OFF) {
		led_set_brightness(cdev, LED_OFF);
	} else {
		if (!brightness)
			brightness = RUXC_GP_LIGHT_DEFAULT;
		cdev->brightness = brightness;
		ruxc_light_want(ruxc_light_of(cdev), ruxc_light_modes[i],
				brightness);
	}
	mutex_unlock(&cdev->led_access);
	return count;
}
static DEVICE_ATTR_RW(mode);

static struct attribute *ruxc_light_attrs[] = {
	&dev_attr_mode.attr,
	NULL,
};
ATTRIBUTE_GROUPS(ruxc_light);

/**
 * ruxc_light_add() - LED device of an authenticated gamepad
 * @xd: device
 * @c: client, under the session lock
 *
 * It starts with what the GIP layer sent at connect.
 */
void ruxc_light_add(struct ruxc_dev *xd, struct ruxc_client *c)
{
	struct ruxc_light *l;
	int err;

	if (c->light || !c->gip || !c->gip->gamepad)
		return;
	l = kzalloc_obj(*l, GFP_KERNEL);
	if (!l) {
		err = -ENOMEM;
		goto fail;
	}
	snprintf(l->name, sizeof(l->name), "ruxone_c-rx%dgip%d:white:status",
		 xd->index, c->wcid);
	ruxc_gp_light_init(&l->timer);
	l->want = l->timer.wanted;
	l->xd = xd;
	l->cdev.name = l->name;
	l->cdev.max_brightness = RUXC_GP_LIGHT_MAX;
	l->cdev.brightness = RUXC_GP_LIGHT_DEFAULT;
	l->cdev.brightness_set = ruxc_light_set;
	l->cdev.groups = ruxc_light_groups;
	/* Removing the device leaves the light as it is. */
	l->cdev.flags = LED_RETAIN_AT_SHUTDOWN;
	err = led_classdev_register(ruxc_controller_parent(c), &l->cdev);
	if (err)
		goto fail;
	c->light = l;
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: Guide light %s registered\n",
			     c->wcid, l->name);
	return;
fail:
	kfree(l);
	dev_err_ratelimited(ruxc_dev_of(xd), "client %d: no Guide light (%d)\n", c->wcid,
			    err);
}

/**
 * ruxc_light_remove() - unregister a client's LED device
 * @xd: device
 * @c: client, under the session lock (or after ruxc_session_stop())
 *
 * Waits for sysfs writers; they never take the session lock.
 */
void ruxc_light_remove(struct ruxc_dev *xd, struct ruxc_client *c)
{
	struct ruxc_light *l = c->light;

	if (!l)
		return;
	c->light = NULL;
	/*
	 * The LED core still takes sysfs writes while it unregisters: a
	 * trigger set then would keep its blink timer running in freed
	 * memory. Refuse them first; this also waits for one in progress.
	 */
	mutex_lock(&l->cdev.led_access);
	led_sysfs_disable(&l->cdev);
	mutex_unlock(&l->cdev.led_access);

	/* A trigger turns the light off as it is removed: ignore that. */
	spin_lock_irq(&ruxc_light_lock);
	l->xd = NULL;
	spin_unlock_irq(&ruxc_light_lock);
	led_classdev_unregister(&l->cdev);
	dev_info_ratelimited(ruxc_dev_of(xd), "client %d: Guide light removed (%u messages, %u failed)\n",
			     c->wcid, l->sends, l->failed);
	kfree(l);
}

/* Send a client's light if it changed, keeping the gap; @wait: next run. */
static void ruxc_light_send(struct ruxc_client *c, u64 *wait)
{
	struct ruxc_light *l = c->light;
	struct ruxc_gp_light want;
	bool pending;
	u64 w;
	int err;

	spin_lock_irq(&ruxc_light_lock);
	pending = l->pending;
	want = l->want;
	l->pending = false;
	spin_unlock_irq(&ruxc_light_lock);
	if (pending)
		ruxc_gp_light_request(&l->timer, want);
	/*
	 * Waits for the encryption request, which queues the work again. A
	 * gamepad used without authentication never sends one.
	 */
	if (!c->protected_tx && ruxc_gip_authenticated(c->gip))
		return;

	if (ruxc_gp_light_poll(&l->timer, ktime_get_ns(), &w) && !w) {
		want = l->timer.wanted;
		err = ruxc_gip_send_light(c->gip, want);
		ruxc_gp_light_sent(&l->timer, want, !err, ktime_get_ns());
		if (err) {
			l->failed++;
			dev_err_ratelimited(ruxc_dev_of(c->xd), "client %d: Guide light not sent (%d)\n",
					    c->wcid, err);
		} else {
			l->sends++;
		}
	}
	/* Waiting for the gap, or a failed send to try again. */
	if (ruxc_gp_light_poll(&l->timer, ktime_get_ns(), &w))
		*wait = *wait ? min(*wait, max(w, 1)) : max(w, 1);
}

void ruxc_light_work(struct work_struct *work)
{
	struct ruxc_session *s = container_of(to_delayed_work(work),
					      struct ruxc_session, light);
	struct ruxc_dev *xd = container_of(s, struct ruxc_dev, s);
	u64 hold, wait = 0;
	int i;

	mutex_lock(&s->lock);
	for (i = 0; i < RUXC_MAX_CLIENTS; i++) {
		/* Not around a channel switch; a send takes time. */
		hold = ruxc_channel_hold(xd);
		if (hold) {
			wait = hold * NSEC_PER_MSEC;
			break;
		}
		if (s->clients[i].used && s->clients[i].light &&
		    s->clients[i].gip && !s->clients[i].off)
			ruxc_light_send(&s->clients[i], &wait);
	}
	mutex_unlock(&s->lock);
	if (wait)
		schedule_delayed_work(&s->light,
				      usecs_to_jiffies(div_u64(wait, 1000) + 1));
}

/* Look at the lights again: a client's link is encrypted now. */
void ruxc_light_kick(struct ruxc_dev *xd)
{
	spin_lock_irq(&ruxc_light_lock);
	if (xd->s.light_on)
		mod_delayed_work(system_percpu_wq, &xd->s.light, 0);
	spin_unlock_irq(&ruxc_light_lock);
}

void ruxc_light_start(struct ruxc_dev *xd)
{
	spin_lock_irq(&ruxc_light_lock);
	xd->s.light_on = true;
	spin_unlock_irq(&ruxc_light_lock);
}

/* Nothing queues the work any more; then it is stopped. */
void ruxc_light_stop(struct ruxc_dev *xd)
{
	spin_lock_irq(&ruxc_light_lock);
	xd->s.light_on = false;
	spin_unlock_irq(&ruxc_light_lock);
	cancel_delayed_work_sync(&xd->s.light);
}
