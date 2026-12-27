// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#define FX2_READ_SWITCHES  0xd6
#define FX2_READ_BARGRAPH  0xd7
#define FX2_WRITE_BARGRAPH 0xd8
#define FX2_TIMEOUT_MS     2000

static unsigned int poll_ms = 100;
module_param(poll_ms, uint, 0444);
MODULE_PARM_DESC(poll_ms, "Switch polling interval in milliseconds (20-1000, default 100)");

struct lab7 {
	struct usb_interface *interface;
	struct delayed_work poll;
	u8 original;
	u8 mirrored;
	bool have_mirrored;
};

static int fx2_read(struct usb_device *usb, u8 request, u8 *value)
{
	return usb_control_msg_recv(usb, 0, request,
				    USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				    0, 0, value, sizeof(*value), FX2_TIMEOUT_MS,
				    GFP_KERNEL);
}

static int fx2_write_bargraph(struct usb_device *usb, u8 value)
{
	return usb_control_msg_send(usb, 0, FX2_WRITE_BARGRAPH,
				    USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				    0, 0, &value, sizeof(value), FX2_TIMEOUT_MS,
				    GFP_KERNEL);
}

static void lab7_poll(struct work_struct *work)
{
	struct lab7 *lab = container_of(to_delayed_work(work), struct lab7, poll);
	struct usb_device *usb = interface_to_usbdev(lab->interface);
	u8 switches;
	int ret;

	ret = fx2_read(usb, FX2_READ_SWITCHES, &switches);
	if (!ret && (!lab->have_mirrored || switches != lab->mirrored)) {
		ret = fx2_write_bargraph(usb, switches);
		if (!ret) {
			dev_info(&lab->interface->dev, "switches 0x%02x -> bar graph\n", switches);
			lab->mirrored = switches;
			lab->have_mirrored = true;
		}
	}
	if (ret)
		dev_warn_ratelimited(&lab->interface->dev, "poll failed: %d\n", ret);

	schedule_delayed_work(&lab->poll, msecs_to_jiffies(poll_ms));
}

static ssize_t bargraph_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	ret = fx2_read(usb, FX2_READ_BARGRAPH, &mask);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", (unsigned int)mask);
}
static DEVICE_ATTR_RO(bargraph);

static int lab7_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	struct lab7 *lab;
	int ret;

	lab = kzalloc(sizeof(*lab), GFP_KERNEL);
	if (!lab)
		return -ENOMEM;

	lab->interface = interface;
	INIT_DELAYED_WORK(&lab->poll, lab7_poll);
	ret = fx2_read(interface_to_usbdev(interface), FX2_READ_BARGRAPH, &lab->original);
	if (ret)
		goto err_free;

	ret = device_create_file(&interface->dev, &dev_attr_bargraph);
	if (ret)
		goto err_free;

	usb_set_intfdata(interface, lab);
	dev_info(&interface->dev, "saved bar graph 0x%02x; polling every %u ms\n",
		 lab->original, poll_ms);
	schedule_delayed_work(&lab->poll, 0);
	return 0;

err_free:
	kfree(lab);
	return ret;
}

static void lab7_disconnect(struct usb_interface *interface)
{
	struct lab7 *lab = usb_get_intfdata(interface);
	int ret;

	device_remove_file(&interface->dev, &dev_attr_bargraph);
	cancel_delayed_work_sync(&lab->poll);
	ret = fx2_write_bargraph(interface_to_usbdev(interface), lab->original);
	if (ret && (ret == -ENODEV ||
		    interface_to_usbdev(interface)->state == USB_STATE_NOTATTACHED))
		dev_info(&interface->dev, "board gone; bar graph not restored\n");
	else if (ret)
		dev_warn(&interface->dev, "failed to restore bar graph 0x%02x: %d\n",
			 lab->original, ret);
	else
		dev_info(&interface->dev, "restored bar graph 0x%02x\n", lab->original);
	kfree(lab);
}

static const struct usb_device_id lab7_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab7_ids);

static struct usb_driver lab7_driver = {
	.name = "osrfx2_lab7",
	.probe = lab7_probe,
	.disconnect = lab7_disconnect,
	.id_table = lab7_ids,
};

static int __init lab7_init(void)
{
	if (poll_ms < 20 || poll_ms > 1000)
		return -EINVAL;
	return usb_register(&lab7_driver);
}

static void __exit lab7_exit(void)
{
	usb_deregister(&lab7_driver);
}

module_init(lab7_init);
module_exit(lab7_exit);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 7: mirror the DIP switches onto the bar graph");
MODULE_LICENSE("Dual MIT/GPL");
