// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/module.h>
#include <linux/usb.h>

static const char *const transfer_types[] = {
	[USB_ENDPOINT_XFER_CONTROL] = "control",
	[USB_ENDPOINT_XFER_ISOC] = "isochronous",
	[USB_ENDPOINT_XFER_BULK] = "bulk",
	[USB_ENDPOINT_XFER_INT] = "interrupt",
};

static int lab5_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	struct usb_device *usb = interface_to_usbdev(interface);
	const struct usb_device_descriptor *dd = &usb->descriptor;
	const struct usb_config_descriptor *cd = &usb->actconfig->desc;
	const struct usb_host_interface *alt = interface->cur_altsetting;
	struct device *dev = &interface->dev;
	unsigned int power_unit = usb->speed >= USB_SPEED_SUPER ? 8 : 2;
	unsigned int i;
	u16 bcd = le16_to_cpu(dd->bcdUSB);

	dev_info(dev, "device: USB %x.%02x, %s, vendor 0x%04x, product 0x%04x, endpoint 0 max packet %u, %u configuration(s)\n",
		 bcd >> 8, bcd & 0xff, usb_speed_string(usb->speed),
		 le16_to_cpu(dd->idVendor), le16_to_cpu(dd->idProduct),
		 dd->bMaxPacketSize0, dd->bNumConfigurations);
	dev_info(dev, "configuration %u: %u interface(s), %s-powered, up to %u mA\n",
		 cd->bConfigurationValue, cd->bNumInterfaces,
		 cd->bmAttributes & USB_CONFIG_ATT_SELFPOWER ? "self" : "bus",
		 cd->bMaxPower * power_unit);
	dev_info(dev, "interface %u, alternate setting %u: class 0x%02x, %u endpoint(s)\n",
		 alt->desc.bInterfaceNumber, alt->desc.bAlternateSetting,
		 alt->desc.bInterfaceClass, alt->desc.bNumEndpoints);

	for (i = 0; i < alt->desc.bNumEndpoints; ++i) {
		const struct usb_endpoint_descriptor *ep = &alt->endpoint[i].desc;

		dev_info(dev, "endpoint 0x%02x: %s %s, max packet %u bytes, interval %u\n",
			 ep->bEndpointAddress, transfer_types[usb_endpoint_type(ep)],
			 usb_endpoint_dir_in(ep) ? "IN" : "OUT",
			 usb_endpoint_maxp(ep), ep->bInterval);
	}

	return 0;
}

static void lab5_disconnect(struct usb_interface *interface)
{
	dev_info(&interface->dev, "disconnected\n");
}

static const struct usb_device_id lab5_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab5_ids);

static struct usb_driver lab5_driver = {
	.name = "osrfx2_lab5",
	.probe = lab5_probe,
	.disconnect = lab5_disconnect,
	.id_table = lab5_ids,
};
module_usb_driver(lab5_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 5: log the USB descriptors");
MODULE_LICENSE("Dual MIT/GPL");
