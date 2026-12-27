// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/device.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/usb.h>

#define FX2_READ_SEVEN_SEG  0xd4
#define FX2_WRITE_SEVEN_SEG 0xdb
#define FX2_TIMEOUT_MS      2000

static ssize_t seven_segment_show(struct device *dev, struct device_attribute *attr,
				  char *buf)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	ret = usb_control_msg_recv(usb, 0, FX2_READ_SEVEN_SEG,
				   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", (unsigned int)mask);
}

static ssize_t seven_segment_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct usb_device *usb = interface_to_usbdev(to_usb_interface(dev));
	u8 mask;
	int ret;

	ret = kstrtou8(buf, 0, &mask);
	if (ret)
		return ret;

	ret = usb_control_msg_send(usb, 0, FX2_WRITE_SEVEN_SEG,
				   USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	if (ret)
		return ret;

	return count;
}
static DEVICE_ATTR_RW(seven_segment);

static int lab3_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	return device_create_file(&interface->dev, &dev_attr_seven_segment);
}

static void lab3_disconnect(struct usb_interface *interface)
{
	device_remove_file(&interface->dev, &dev_attr_seven_segment);
}

static const struct usb_device_id lab3_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab3_ids);

static struct usb_driver lab3_driver = {
	.name = "osrfx2_lab3",
	.probe = lab3_probe,
	.disconnect = lab3_disconnect,
	.id_table = lab3_ids,
};
module_usb_driver(lab3_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 3: read and write the seven-segment mask");
MODULE_LICENSE("Dual MIT/GPL");
