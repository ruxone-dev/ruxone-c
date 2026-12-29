// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * A Chatpad plugged into a controller, as xone's driver/chatpad.c: its
 * identify reply carries a HID report descriptor, so a HID device with that
 * descriptor and the Chatpad's reports makes the keyboard, and an input device
 * of its own has its Guide button.
 *
 * Unlike xone's, the HID device is on the virtual bus, so that no driver made
 * for USB devices takes it, and it exists only while the Chatpad is powered on
 * (ruxc_gip.c: an authenticated controller on an encrypted link). Removing it
 * releases its keys. What is typed is never logged.
 *
 * Everything here runs under the session lock or after ruxc_session_stop().
 */
#include <linux/hid.h>
#include <linux/input.h>
#include <linux/slab.h>
#include <linux/usb.h>

#include "ruxc.h"

#define CHATPAD_NAME	"Microsoft Xbox Chatpad"

/* The HID layer fills short reports up to this size in our buffer. */
#define CHATPAD_BUFFER	4096

struct ruxc_chatpad {
	u8 id;				/* GIP client id behind the controller */
	struct ruxc_gip_id dev;
	/* While it is powered on. */
	struct hid_device *hdev;
	struct input_dev *guide;
	u8 *buffer;
	char phys[64];

	u8 country;
	u32 descriptor_len;
	u8 descriptor[] __counted_by(descriptor_len);
};

static struct device *ruxc_dev_of(struct ruxc_client *c)
{
	return &c->xd->intf->dev;
}

static int ruxc_hid_parse(struct hid_device *hdev)
{
	struct ruxc_chatpad *cp = hdev->driver_data;

	return hid_parse_report(hdev, cp->descriptor, cp->descriptor_len);
}

static int ruxc_hid_start(struct hid_device *hdev)
{
	return 0;
}

static void ruxc_hid_stop(struct hid_device *hdev)
{
}

static int ruxc_hid_open(struct hid_device *hdev)
{
	return 0;
}

static void ruxc_hid_close(struct hid_device *hdev)
{
}

/* Nothing can be read; what is set (keyboard LEDs) is ignored, as in xone. */
static int ruxc_hid_raw_request(struct hid_device *hdev,
				unsigned char reportnum, u8 *buf, size_t len,
				unsigned char rtype, int reqtype)
{
	return reqtype == HID_REQ_SET_REPORT ? len : -EIO;
}

static const struct hid_ll_driver ruxc_hid_driver = {
	.parse = ruxc_hid_parse,
	.start = ruxc_hid_start,
	.stop = ruxc_hid_stop,
	.open = ruxc_hid_open,
	.close = ruxc_hid_close,
	.raw_request = ruxc_hid_raw_request,
	.max_buffer_size = CHATPAD_BUFFER,
};

/* The input device of its Guide button; @phys: path of the controller. */
static int ruxc_chatpad_new_guide(struct ruxc_client *c, const char *phys)
{
	struct ruxc_chatpad *cp = c->chatpad;
	struct input_dev *in = input_allocate_device();
	int err;

	if (!in)
		return -ENOMEM;
	in->name = CHATPAD_NAME;
	in->phys = phys;
	in->id.bustype = BUS_VIRTUAL;
	in->id.vendor = cp->dev.vendor;
	in->id.product = cp->dev.product;
	in->id.version = cp->dev.version;
	in->dev.parent = ruxc_controller_parent(c);
	input_set_capability(in, EV_KEY, BTN_MODE);
	err = input_register_device(in);
	if (err) {
		input_free_device(in);
		return err;
	}
	cp->guide = in;
	return 0;
}

/*
 * The keyboard. Success does not mean that a HID driver took the device: the
 * HID layer logs a descriptor it cannot use.
 */
static int ruxc_chatpad_new_hid(struct ruxc_client *c, const char *phys)
{
	struct ruxc_chatpad *cp = c->chatpad;
	struct hid_device *hdev;
	int err;

	cp->buffer = kzalloc(CHATPAD_BUFFER, GFP_KERNEL);
	if (!cp->buffer)
		return -ENOMEM;
	hdev = hid_allocate_device();
	if (IS_ERR(hdev))
		return PTR_ERR(hdev);

	strscpy(hdev->name, CHATPAD_NAME, sizeof(hdev->name));
	strscpy(hdev->phys, phys, sizeof(hdev->phys));
	hdev->bus = BUS_VIRTUAL;
	hdev->vendor = cp->dev.vendor;
	hdev->product = cp->dev.product;
	hdev->version = cp->dev.version;
	hdev->country = cp->country;
	hdev->driver_data = cp;
	hdev->ll_driver = &ruxc_hid_driver;
	hdev->dev.parent = ruxc_controller_parent(c);
	err = hid_add_device(hdev);
	if (err) {
		hid_destroy_device(hdev);
		return err;
	}
	cp->hdev = hdev;
	return 0;
}

/**
 * ruxc_chatpad_stop() - remove the devices of a client's Chatpad, if any
 * @c: client
 *
 * The Chatpad itself stays known. Keys held are released.
 */
void ruxc_chatpad_stop(struct ruxc_client *c)
{
	struct ruxc_chatpad *cp = c->chatpad;

	if (!cp)
		return;
	if (cp->hdev)
		hid_destroy_device(cp->hdev);
	cp->hdev = NULL;
	kfree_sensitive(cp->buffer);
	cp->buffer = NULL;
	if (cp->guide)
		input_unregister_device(cp->guide);
	cp->guide = NULL;
}

/**
 * ruxc_chatpad_start() - a Chatpad is about to be powered on: its devices
 * @c: client
 * @id: GIP client id of the accessory
 *
 * Return: whether to power it on.
 */
enum ruxc_gip_start ruxc_chatpad_start(struct ruxc_client *c, u8 id)
{
	struct ruxc_chatpad *cp = c->chatpad;
	int n, err;

	if (!ruxc_chatpad_is(c, id))
		return RUXC_GIP_START_NEVER;
	/*
	 * Off unless the user allows it for this controller: the handshake
	 * does not prove who is on the link, so anybody in radio range could
	 * offer a Chatpad and type.
	 */
	if (!ruxc_controller_chatpad(c->controller))
		return RUXC_GIP_START_LATER;
	/* Not one that was told to switch off: its frames are ignored. */
	if (c->off || !ruxc_gp_keyboard_take(&c->keyboards,
					     ruxc_now_ms(c->xd)))
		return RUXC_GIP_START_LATER;

	n = usb_make_path(c->xd->udev, cp->phys, sizeof(cp->phys));
	if (n > 0)
		snprintf(cp->phys + n, sizeof(cp->phys) - n,
			 "/client%d/accessory%u", c->wcid, id);
	ruxc_chatpad_stop(c);
	err = ruxc_chatpad_new_guide(c, cp->phys);
	if (!err)
		err = ruxc_chatpad_new_hid(c, cp->phys);
	if (!err)
		return RUXC_GIP_START_NOW;
	ruxc_chatpad_stop(c);
	dev_warn_ratelimited(ruxc_dev_of(c), "client %d: no keyboard for the Chatpad (%d)\n",
			     c->wcid, err);
	return RUXC_GIP_START_LATER;
}

/**
 * ruxc_chatpad_input() - a message of a Chatpad that is on
 * @c: client
 * @id: GIP client id of the accessory
 * @cmd: GIP command: HID report or virtual key
 * @data: payload, never logged
 * @len: its length
 */
void ruxc_chatpad_input(struct ruxc_client *c, u8 id, u8 cmd, const u8 *data,
			size_t len)
{
	struct ruxc_chatpad *cp = c->chatpad;
	struct ruxc_gp_state st = { };

	if (!ruxc_chatpad_is(c, id) || !cp->hdev)
		return;
	if (cmd == RUXC_GIP_HID_REPORT) {
		if (!len || len > CHATPAD_BUFFER)
			return;
		memcpy(cp->buffer, data, len);
		hid_safe_input_report(cp->hdev, HID_INPUT_REPORT, cp->buffer,
				      CHATPAD_BUFFER, len, 1);
		memzero_explicit(cp->buffer, len);
	} else if (!ruxc_gp_virtual_key(&st, data, len)) {
		input_report_key(cp->guide, BTN_MODE, st.keys);
		input_sync(cp->guide);
	}
}

/* Whether accessory @id is the Chatpad in use. */
bool ruxc_chatpad_is(const struct ruxc_client *c, u8 id)
{
	return c->chatpad && c->chatpad->id == id;
}

/**
 * ruxc_chatpad_add() - a Chatpad was plugged in and identified itself
 * @c: client
 * @id: GIP client id of the accessory
 * @dev: who it is
 * @identify: its identify reply
 * @len: its length
 *
 * Return: whether it is used. Not a second one, nor one that describes no
 * keyboard.
 */
bool ruxc_chatpad_add(struct ruxc_client *c, u8 id,
		      const struct ruxc_gip_id *dev, const u8 *identify,
		      size_t len)
{
	struct ruxc_chatpad *cp;
	struct ruxc_gp_hid hid;

	if (c->chatpad || ruxc_gp_hid(identify, len, &hid))
		return false;
	cp = kzalloc_flex(*cp, descriptor, hid.len, GFP_KERNEL);
	if (!cp)
		return false;
	cp->descriptor_len = hid.len;
	memcpy(cp->descriptor, hid.descriptor, hid.len);
	cp->country = hid.country;
	cp->id = id;
	cp->dev = *dev;
	c->chatpad = cp;
	return true;
}

/* It was unplugged, or its controller leaves. */
void ruxc_chatpad_remove(struct ruxc_client *c)
{
	ruxc_chatpad_stop(c);
	kfree(c->chatpad);
	c->chatpad = NULL;
}
