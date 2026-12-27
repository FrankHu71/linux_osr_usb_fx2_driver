// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

struct lab8 {
	struct usb_interface *interface;
	struct urb *urb;
	u8 *buffer;
	struct work_struct clear_halt;
	spinlock_t lock;	/* protects last_report, have_report, and reports */
	u8 last_report;
	bool have_report;
	unsigned int reports;
};

/* usb_clear_halt() sleeps, so a stall is cleared from process context. */
static void lab8_clear_halt(struct work_struct *work)
{
	struct lab8 *lab = container_of(work, struct lab8, clear_halt);
	int ret;

	ret = usb_clear_halt(interface_to_usbdev(lab->interface), lab->urb->pipe);
	if (!ret)
		ret = usb_submit_urb(lab->urb, GFP_KERNEL);
	if (ret && ret != -EPERM && ret != -ENODEV && ret != -ESHUTDOWN)
		dev_warn(&lab->interface->dev, "could not recover from stall: %d\n", ret);
}

static void lab8_report(struct urb *urb)
{
	struct lab8 *lab = urb->context;
	struct device *dev = &lab->interface->dev;
	unsigned long flags;
	int ret;

	switch (urb->status) {
	case 0:
		break;
	case -ENOENT:		/* usb_kill_urb() or usb_poison_urb() during unload */
	case -ECONNRESET:	/* usb_unlink_urb() */
	case -ESHUTDOWN:	/* device or host controller went away */
		dev_info(dev, "report URB stopped: %d\n", urb->status);
		return;
	case -EPIPE:		/* endpoint halted; resubmitting alone cannot recover */
		dev_warn(dev, "interrupt endpoint stalled; clearing the halt\n");
		schedule_work(&lab->clear_halt);
		return;
	default:
		dev_warn_ratelimited(dev, "report URB error: %d\n", urb->status);
		goto resubmit;
	}

	if (urb->actual_length >= 1) {
		spin_lock_irqsave(&lab->lock, flags);
		lab->last_report = lab->buffer[0];
		lab->have_report = true;
		lab->reports++;
		spin_unlock_irqrestore(&lab->lock, flags);
		dev_info(dev, "switch report 0x%02x\n", lab->buffer[0]);
	}

resubmit:
	ret = usb_submit_urb(urb, GFP_ATOMIC);
	if (ret && ret != -EPERM && ret != -ENODEV && ret != -ESHUTDOWN)
		dev_warn(dev, "resubmit failed: %d\n", ret);
}

static ssize_t last_report_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct lab8 *lab = usb_get_intfdata(to_usb_interface(dev));
	bool have_report;
	u8 report;

	spin_lock_irq(&lab->lock);
	have_report = lab->have_report;
	report = lab->last_report;
	spin_unlock_irq(&lab->lock);

	if (!have_report)
		return sysfs_emit(buf, "none\n");
	return sysfs_emit(buf, "0x%02x\n", (unsigned int)report);
}
static DEVICE_ATTR_RO(last_report);

static ssize_t reports_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct lab8 *lab = usb_get_intfdata(to_usb_interface(dev));
	unsigned int reports;

	spin_lock_irq(&lab->lock);
	reports = lab->reports;
	spin_unlock_irq(&lab->lock);

	return sysfs_emit(buf, "%u\n", reports);
}
static DEVICE_ATTR_RO(reports);

static struct attribute *lab8_attrs[] = {
	&dev_attr_last_report.attr,
	&dev_attr_reports.attr,
	NULL
};
static const struct attribute_group lab8_group = {
	.attrs = lab8_attrs,
};

static int lab8_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	struct usb_device *usb = interface_to_usbdev(interface);
	struct usb_endpoint_descriptor *ep;
	struct lab8 *lab;
	int ret;

	ret = usb_find_int_in_endpoint(interface->cur_altsetting, &ep);
	if (ret)
		return ret;

	lab = kzalloc(sizeof(*lab), GFP_KERNEL);
	if (!lab)
		return -ENOMEM;
	lab->interface = interface;
	spin_lock_init(&lab->lock);
	INIT_WORK(&lab->clear_halt, lab8_clear_halt);
	lab->urb = usb_alloc_urb(0, GFP_KERNEL);
	lab->buffer = kmalloc(usb_endpoint_maxp(ep), GFP_KERNEL);
	if (!lab->urb || !lab->buffer) {
		ret = -ENOMEM;
		goto err_free;
	}

	usb_fill_int_urb(lab->urb, usb, usb_rcvintpipe(usb, usb_endpoint_num(ep)),
			 lab->buffer, usb_endpoint_maxp(ep), lab8_report, lab,
			 ep->bInterval);
	usb_set_intfdata(interface, lab);

	ret = sysfs_create_group(&interface->dev.kobj, &lab8_group);
	if (ret)
		goto err_free;

	ret = usb_submit_urb(lab->urb, GFP_KERNEL);
	if (ret) {
		sysfs_remove_group(&interface->dev.kobj, &lab8_group);
		goto err_free;
	}

	dev_info(&interface->dev, "listening on interrupt endpoint 0x%02x (%u bytes, interval %u)\n",
		 ep->bEndpointAddress, usb_endpoint_maxp(ep), ep->bInterval);
	return 0;

err_free:
	usb_set_intfdata(interface, NULL);
	kfree(lab->buffer);
	usb_free_urb(lab->urb);
	kfree(lab);
	return ret;
}

static void lab8_disconnect(struct usb_interface *interface)
{
	struct lab8 *lab = usb_get_intfdata(interface);

	sysfs_remove_group(&interface->dev.kobj, &lab8_group);
	/* Cancel the URB and reject later submissions, including from lab8_clear_halt(). */
	usb_poison_urb(lab->urb);
	cancel_work_sync(&lab->clear_halt);
	usb_free_urb(lab->urb);
	kfree(lab->buffer);
	kfree(lab);
}

static const struct usb_device_id lab8_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab8_ids);

static struct usb_driver lab8_driver = {
	.name = "osrfx2_lab8",
	.probe = lab8_probe,
	.disconnect = lab8_disconnect,
	.id_table = lab8_ids,
	/* Leave the URB running on unbind so lab8_disconnect() must stop it. */
	.soft_unbind = 1,
};
module_usb_driver(lab8_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 8: receive switch reports from the interrupt endpoint");
MODULE_LICENSE("Dual MIT/GPL");
