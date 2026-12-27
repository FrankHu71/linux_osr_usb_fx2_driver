// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#define FX2_READ_SEVEN_SEG  0xd4
#define FX2_WRITE_SEVEN_SEG 0xdb
#define FX2_TIMEOUT_MS      2000
#define LAB10_MIN_MS        100
#define LAB10_MAX_MS        2000

/*
 * Segment wiring measured on the OSR FX2 board (not the common a-g order):
 * bit 0 = a (top), 1 = b (upper right), 2 = c (lower right), 3 = dp,
 * bit 4 = e (lower left), 5 = g (middle), 6 = f (upper left), 7 = d (bottom).
 */
static const u8 digits[10] = {
	0xd7, 0x06, 0xb3, 0xa7, 0x66, 0xe5, 0xf5, 0x07, 0xf7, 0xe7,
};

struct lab10 {
	struct usb_interface *interface;
	struct delayed_work tick;
	struct mutex lock;	/* protects digit, shown, and interval_ms */
	unsigned int digit;	/* next digit to show */
	int shown;		/* digit on the display, or -1 before the first write */
	unsigned int interval_ms;
	u8 original;
};

static int fx2_read_display(struct usb_device *usb, u8 *mask)
{
	return usb_control_msg_recv(usb, 0, FX2_READ_SEVEN_SEG,
				    USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				    0, 0, mask, sizeof(*mask), FX2_TIMEOUT_MS,
				    GFP_KERNEL);
}

static int fx2_write_display(struct usb_device *usb, u8 mask)
{
	return usb_control_msg_send(usb, 0, FX2_WRITE_SEVEN_SEG,
				    USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				    0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				    GFP_KERNEL);
}

static void lab10_tick(struct work_struct *work)
{
	struct lab10 *lab = container_of(to_delayed_work(work), struct lab10, tick);
	unsigned int digit, interval_ms;
	int ret;

	mutex_lock(&lab->lock);
	digit = lab->digit;
	interval_ms = lab->interval_ms;
	mutex_unlock(&lab->lock);

	ret = fx2_write_display(interface_to_usbdev(lab->interface), digits[digit]);
	if (ret) {
		dev_warn_ratelimited(&lab->interface->dev, "display write failed: %d\n", ret);
	} else {
		mutex_lock(&lab->lock);
		lab->shown = digit;
		lab->digit = (digit + 1) % ARRAY_SIZE(digits);
		mutex_unlock(&lab->lock);
	}

	schedule_delayed_work(&lab->tick, msecs_to_jiffies(interval_ms));
}

static ssize_t interval_ms_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct lab10 *lab = usb_get_intfdata(to_usb_interface(dev));
	unsigned int interval_ms;

	mutex_lock(&lab->lock);
	interval_ms = lab->interval_ms;
	mutex_unlock(&lab->lock);

	return sysfs_emit(buf, "%u\n", interval_ms);
}

static ssize_t interval_ms_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct lab10 *lab = usb_get_intfdata(to_usb_interface(dev));
	unsigned int interval_ms;
	int ret;

	ret = kstrtouint(buf, 10, &interval_ms);
	if (ret)
		return ret;
	if (interval_ms < LAB10_MIN_MS || interval_ms > LAB10_MAX_MS)
		return -EINVAL;

	mutex_lock(&lab->lock);
	lab->interval_ms = interval_ms;
	mutex_unlock(&lab->lock);

	/* Apply the new speed now instead of after the current wait. */
	mod_delayed_work(system_wq, &lab->tick, 0);
	dev_info(dev, "counting every %u ms\n", interval_ms);
	return count;
}
static DEVICE_ATTR_RW(interval_ms);

static ssize_t digit_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct lab10 *lab = usb_get_intfdata(to_usb_interface(dev));
	int shown;

	mutex_lock(&lab->lock);
	shown = lab->shown;
	mutex_unlock(&lab->lock);

	if (shown < 0)
		return -ENODATA;
	return sysfs_emit(buf, "%d\n", shown);
}
static DEVICE_ATTR_RO(digit);

static ssize_t segments_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	u8 mask;
	int ret;

	ret = fx2_read_display(interface_to_usbdev(to_usb_interface(dev)), &mask);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", (unsigned int)mask);
}
static DEVICE_ATTR_RO(segments);

static struct attribute *lab10_attrs[] = {
	&dev_attr_interval_ms.attr,
	&dev_attr_digit.attr,
	&dev_attr_segments.attr,
	NULL
};
static const struct attribute_group lab10_group = {
	.attrs = lab10_attrs,
};

static int lab10_probe(struct usb_interface *interface,
		       const struct usb_device_id *id)
{
	struct lab10 *lab;
	unsigned int interval_ms;
	int ret;

	lab = kzalloc(sizeof(*lab), GFP_KERNEL);
	if (!lab)
		return -ENOMEM;

	lab->interface = interface;
	lab->interval_ms = 1000;
	lab->shown = -1;
	mutex_init(&lab->lock);
	INIT_DELAYED_WORK(&lab->tick, lab10_tick);
	ret = fx2_read_display(interface_to_usbdev(interface), &lab->original);
	if (ret)
		goto err_free;

	usb_set_intfdata(interface, lab);
	ret = sysfs_create_group(&interface->dev.kobj, &lab10_group);
	if (ret) {
		/* A write to interval_ms may have queued the work before a later file failed. */
		cancel_delayed_work_sync(&lab->tick);
		if (lab->shown >= 0)
			fx2_write_display(interface_to_usbdev(interface), lab->original);
		goto err_free;
	}

	mutex_lock(&lab->lock);
	interval_ms = lab->interval_ms;	/* a sysfs write may already have changed it */
	mutex_unlock(&lab->lock);
	dev_info(&interface->dev, "saved display 0x%02x; counting every %u ms\n",
		 lab->original, interval_ms);
	schedule_delayed_work(&lab->tick, 0);
	return 0;

err_free:
	usb_set_intfdata(interface, NULL);
	kfree(lab);
	return ret;
}

static void lab10_disconnect(struct usb_interface *interface)
{
	struct lab10 *lab = usb_get_intfdata(interface);
	struct usb_device *usb = interface_to_usbdev(interface);
	int ret;

	/* Removing the files waits for any running store, so none can requeue the work. */
	sysfs_remove_group(&interface->dev.kobj, &lab10_group);
	cancel_delayed_work_sync(&lab->tick);

	ret = fx2_write_display(usb, lab->original);
	if (!ret)
		dev_info(&interface->dev, "restored display 0x%02x\n", lab->original);
	else if (ret == -ENODEV || usb->state == USB_STATE_NOTATTACHED)
		dev_info(&interface->dev, "board gone; display not restored\n");
	else
		dev_warn(&interface->dev, "failed to restore display 0x%02x: %d\n",
			 lab->original, ret);
	kfree(lab);
}

static const struct usb_device_id lab10_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab10_ids);

static struct usb_driver lab10_driver = {
	.name = "osrfx2_lab10",
	.probe = lab10_probe,
	.disconnect = lab10_disconnect,
	.id_table = lab10_ids,
};
module_usb_driver(lab10_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 10: count on the seven-segment display");
MODULE_LICENSE("Dual MIT/GPL");
