// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/module.h>
#include <linux/usb.h>

#define FX2_READ_BARGRAPH 0xd7
#define FX2_TIMEOUT_MS 2000

static ssize_t bargraph_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	/* The board returns one status byte through control endpoint zero. */
	ret = usb_control_msg_recv(usb, 0, FX2_READ_BARGRAPH,
				   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", (unsigned int)mask);
}
static DEVICE_ATTR_RO(bargraph);

static int lab1_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	return device_create_file(&interface->dev, &dev_attr_bargraph);
}

static void lab1_disconnect(struct usb_interface *interface)
{
	device_remove_file(&interface->dev, &dev_attr_bargraph);
}

static const struct usb_device_id lab1_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab1_ids);

static struct usb_driver lab1_driver = {
	.name = "osrfx2_lab1",
	.probe = lab1_probe,
	.disconnect = lab1_disconnect,
	.id_table = lab1_ids,
};
module_usb_driver(lab1_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 1: read the bar-graph mask");
MODULE_LICENSE("Dual MIT/GPL");
