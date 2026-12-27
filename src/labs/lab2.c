// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/usb.h>

#define FX2_READ_BARGRAPH  0xd7
#define FX2_WRITE_BARGRAPH 0xd8
#define FX2_TIMEOUT_MS     2000

static ssize_t bargraph_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	ret = usb_control_msg_recv(usb, 0, FX2_READ_BARGRAPH,
				   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", (unsigned int)mask);
}

static ssize_t bargraph_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	ret = kstrtou8(buf, 0, &mask);
	if (ret)
		return ret;

	ret = usb_control_msg_send(usb, 0, FX2_WRITE_BARGRAPH,
				   USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		return ret;

	return count;
}
static DEVICE_ATTR_RW(bargraph);

static int lab2_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	return device_create_file(&interface->dev, &dev_attr_bargraph);
}

static void lab2_disconnect(struct usb_interface *interface)
{
	device_remove_file(&interface->dev, &dev_attr_bargraph);
}

static const struct usb_device_id lab2_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab2_ids);

static struct usb_driver lab2_driver = {
	.name = "osrfx2_lab2",
	.probe = lab2_probe,
	.disconnect = lab2_disconnect,
	.id_table = lab2_ids,
};
module_usb_driver(lab2_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 2: read and write the bar-graph mask");
MODULE_LICENSE("Dual MIT/GPL");
