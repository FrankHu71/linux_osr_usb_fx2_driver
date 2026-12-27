// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/usb.h>

#define LAB9_WRITE_TIMEOUT_MS 2000
#define LAB9_READ_TIMEOUT_MS  500

struct lab9 {
	struct usb_device *usb;
	struct usb_interface *interface;
	struct kref kref;
	struct mutex io_mutex;	/* serializes I/O; protects disconnected and the read buffer */
	bool disconnected;
	unsigned int in_pipe;
	unsigned int out_pipe;
	size_t packet_size;
	u8 *in_buffer;		/* one full bulk IN packet */
	size_t in_size;
	size_t in_filled;
	size_t in_offset;
};

static struct usb_driver lab9_driver;

static void lab9_delete(struct kref *kref)
{
	struct lab9 *lab = container_of(kref, struct lab9, kref);

	usb_put_dev(lab->usb);
	kfree(lab->in_buffer);
	kfree(lab);
}

static int lab9_open(struct inode *inode, struct file *file)
{
	struct usb_interface *interface;
	struct lab9 *lab;

	interface = usb_find_interface(&lab9_driver, iminor(inode));
	if (!interface)
		return -ENODEV;
	lab = usb_get_intfdata(interface);
	if (!lab)
		return -ENODEV;

	kref_get(&lab->kref);
	file->private_data = lab;
	return 0;
}

static int lab9_release(struct inode *inode, struct file *file)
{
	struct lab9 *lab = file->private_data;

	kref_put(&lab->kref, lab9_delete);
	return 0;
}

static ssize_t lab9_write(struct file *file, const char __user *buf,
			  size_t count, loff_t *ppos)
{
	struct lab9 *lab = file->private_data;
	int actual = 0;
	void *data;
	int ret;

	if (!count)
		return 0;
	if (file->f_flags & O_NONBLOCK)
		return -EOPNOTSUPP;
	count = min(count, lab->packet_size);
	data = memdup_user(buf, count);
	if (IS_ERR(data))
		return PTR_ERR(data);

	ret = mutex_lock_interruptible(&lab->io_mutex);
	if (ret)
		goto out_free;
	if (lab->disconnected)
		ret = -ENODEV;
	else
		ret = usb_bulk_msg(lab->usb, lab->out_pipe, data, count, &actual,
				   LAB9_WRITE_TIMEOUT_MS);
	mutex_unlock(&lab->io_mutex);

out_free:
	kfree(data);
	return ret ? ret : actual;
}

static ssize_t lab9_read(struct file *file, char __user *buf, size_t count,
			 loff_t *ppos)
{
	struct lab9 *lab = file->private_data;
	int actual = 0;
	size_t chunk;
	int ret;

	if (!count)
		return 0;
	if (file->f_flags & O_NONBLOCK)
		return -EOPNOTSUPP;
	ret = mutex_lock_interruptible(&lab->io_mutex);
	if (ret)
		return ret;
	if (lab->disconnected) {
		ret = -ENODEV;
		goto out;
	}

	if (lab->in_offset == lab->in_filled) {
		/* Always ask for a full packet so the board can never send more than fits. */
		ret = usb_bulk_msg(lab->usb, lab->in_pipe, lab->in_buffer,
				   lab->in_size, &actual, LAB9_READ_TIMEOUT_MS);
		if (ret == -ETIMEDOUT) {
			ret = 0;	/* nothing came back: report end of file */
			goto out;
		}
		if (ret)
			goto out;
		lab->in_filled = actual;
		lab->in_offset = 0;
	}

	chunk = min(count, lab->in_filled - lab->in_offset);
	if (copy_to_user(buf, lab->in_buffer + lab->in_offset, chunk)) {
		ret = -EFAULT;
		goto out;
	}
	lab->in_offset += chunk;
	ret = chunk;
out:
	mutex_unlock(&lab->io_mutex);
	return ret;
}

static const struct file_operations lab9_fops = {
	.owner = THIS_MODULE,
	.open = lab9_open,
	.release = lab9_release,
	.read = lab9_read,
	.write = lab9_write,
	.llseek = noop_llseek,
};

static struct usb_class_driver lab9_class = {
	.name = "fx2lab%d",
	.fops = &lab9_fops,
};

static int lab9_probe(struct usb_interface *interface,
		      const struct usb_device_id *id)
{
	struct usb_endpoint_descriptor *in, *out;
	struct lab9 *lab;
	int ret;

	ret = usb_find_common_endpoints(interface->cur_altsetting, &in, &out, NULL, NULL);
	if (ret)
		return ret;

	lab = kzalloc(sizeof(*lab), GFP_KERNEL);
	if (!lab)
		return -ENOMEM;
	kref_init(&lab->kref);
	mutex_init(&lab->io_mutex);
	lab->usb = usb_get_dev(interface_to_usbdev(interface));
	lab->interface = interface;
	lab->in_pipe = usb_rcvbulkpipe(lab->usb, usb_endpoint_num(in));
	lab->out_pipe = usb_sndbulkpipe(lab->usb, usb_endpoint_num(out));
	lab->packet_size = min(usb_endpoint_maxp(in), usb_endpoint_maxp(out));
	lab->in_size = usb_endpoint_maxp(in);
	lab->in_buffer = kmalloc(lab->in_size, GFP_KERNEL);
	if (!lab->packet_size || !lab->in_buffer) {
		ret = -ENOMEM;
		goto err_put;
	}

	usb_set_intfdata(interface, lab);
	ret = usb_register_dev(interface, &lab9_class);
	if (ret) {
		usb_set_intfdata(interface, NULL);
		goto err_put;
	}

	dev_info(&interface->dev, "bulk OUT 0x%02x, bulk IN 0x%02x, %zu-byte packets; /dev/fx2lab%d\n",
		 out->bEndpointAddress, in->bEndpointAddress, lab->packet_size,
		 interface->minor);
	return 0;

err_put:
	kref_put(&lab->kref, lab9_delete);
	return ret;
}

static void lab9_disconnect(struct usb_interface *interface)
{
	struct lab9 *lab = usb_get_intfdata(interface);

	/* No new opens after this; files that are already open keep a reference. */
	usb_deregister_dev(interface, &lab9_class);

	mutex_lock(&lab->io_mutex);
	lab->disconnected = true;
	mutex_unlock(&lab->io_mutex);

	dev_info(&interface->dev, "disconnected\n");
	kref_put(&lab->kref, lab9_delete);
}

static const struct usb_device_id lab9_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab9_ids);

static struct usb_driver lab9_driver = {
	.name = "osrfx2_lab9",
	.probe = lab9_probe,
	.disconnect = lab9_disconnect,
	.id_table = lab9_ids,
};
module_usb_driver(lab9_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 9: bulk loopback through a character device");
MODULE_LICENSE("Dual MIT/GPL");
