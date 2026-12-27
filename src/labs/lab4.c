// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/module.h>
#include <linux/usb.h>

#define FX2_READ_SWITCHES 0xd6
#define FX2_TIMEOUT_MS    2000

static ssize_t switches_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	ret = usb_control_msg_recv(usb, 0, FX2_READ_SWITCHES,
				   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", (unsigned int)mask);
}
static DEVICE_ATTR_RO(switches);

static int lab4_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	return device_create_file(&interface->dev, &dev_attr_switches);
}

static void lab4_disconnect(struct usb_interface *interface)
{
	device_remove_file(&interface->dev, &dev_attr_switches);
}

static const struct usb_device_id lab4_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab4_ids);

static struct usb_driver lab4_driver = {
	.name = "osrfx2_lab4",
	.probe = lab4_probe,
	.disconnect = lab4_disconnect,
	.id_table = lab4_ids,
};
module_usb_driver(lab4_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 4: read the DIP switch mask");
MODULE_LICENSE("Dual MIT/GPL");
