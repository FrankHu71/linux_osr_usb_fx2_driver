// SPDX-License-Identifier: GPL-2.0-only OR MIT
#define pr_fmt(fmt) "osrfx2_lab11: " fmt

#include <linux/atomic.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/usb.h>

#define FX2_READ_SWITCHES 0xd6
#define FX2_TIMEOUT_MS    2000
#define LAB11_LINE_LEN    5	/* "0x9a\n" */

struct lab11 {
	struct usb_device *usb;
	struct kref kref;
	struct mutex lock;	/* protects disconnected and open_files */
	bool disconnected;
	unsigned int open_files;
	unsigned int instance;
};

static struct usb_driver lab11_driver;
static atomic_t lab11_next_instance = ATOMIC_INIT(0);

static void lab11_delete(struct kref *kref)
{
	struct lab11 *lab = container_of(kref, struct lab11, kref);

	pr_info("instance %u: last reference dropped; freeing its state\n",
		lab->instance);
	usb_put_dev(lab->usb);
	kfree(lab);
}

static int lab11_open(struct inode *inode, struct file *file)
{
	struct usb_interface *interface;
	struct lab11 *lab;
	unsigned int open_files;

	/* usb_deregister_dev() waits for opens like this one to finish. */
	interface = usb_find_interface(&lab11_driver, iminor(inode));
	if (!interface)
		return -ENODEV;
	lab = usb_get_intfdata(interface);
	if (!lab)
		return -ENODEV;

	kref_get(&lab->kref);
	mutex_lock(&lab->lock);
	open_files = ++lab->open_files;
	mutex_unlock(&lab->lock);
	file->private_data = lab;
	/* Serialize read() calls that share this file's position, as for regular files. */
	file->f_mode |= FMODE_ATOMIC_POS;
	pr_info("instance %u: opened; %u file(s) open\n", lab->instance,
		open_files);
	return 0;
}

static int lab11_release(struct inode *inode, struct file *file)
{
	struct lab11 *lab = file->private_data;
	unsigned int open_files;
	bool disconnected;

	mutex_lock(&lab->lock);
	open_files = --lab->open_files;
	disconnected = lab->disconnected;
	mutex_unlock(&lab->lock);
	pr_info("instance %u: closed; %u file(s) open%s\n", lab->instance,
		open_files, disconnected ? " (board already gone)" : "");
	kref_put(&lab->kref, lab11_delete);
	return 0;
}

static ssize_t lab11_read(struct file *file, char __user *buf, size_t count,
			  loff_t *ppos)
{
	struct lab11 *lab = file->private_data;
	char line[LAB11_LINE_LEN + 1];
	u8 mask;
	int ret;

	if (!count)
		return 0;
	ret = mutex_lock_interruptible(&lab->lock);
	if (ret)
		return ret;
	if (lab->disconnected) {
		mutex_unlock(&lab->lock);
		pr_info("instance %u: read on a stale handle; returning -ENODEV\n",
			lab->instance);
		return -ENODEV;
	}
	/* One line per open: later reads report end of file, so cat exits. */
	if (*ppos) {
		mutex_unlock(&lab->lock);
		return 0;
	}
	if (count < LAB11_LINE_LEN) {
		mutex_unlock(&lab->lock);
		return -EINVAL;
	}
	/* Holding the lock keeps disconnect from finishing while we use the board. */
	ret = usb_control_msg_recv(lab->usb, 0, FX2_READ_SWITCHES,
				   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
				   0, 0, &mask, sizeof(mask), FX2_TIMEOUT_MS,
				   GFP_KERNEL);
	mutex_unlock(&lab->lock);
	if (ret)
		return ret;

	snprintf(line, sizeof(line), "0x%02x\n", (unsigned int)mask);
	if (copy_to_user(buf, line, LAB11_LINE_LEN))
		return -EFAULT;
	*ppos += LAB11_LINE_LEN;
	return LAB11_LINE_LEN;
}

static const struct file_operations lab11_fops = {
	.owner = THIS_MODULE,
	.open = lab11_open,
	.release = lab11_release,
	.read = lab11_read,
	.llseek = no_seek_end_llseek,
};

static struct usb_class_driver lab11_class = {
	.name = "fx2sw%d",
	.fops = &lab11_fops,
};

static int lab11_probe(struct usb_interface *interface,
		       const struct usb_device_id *id)
{
	struct lab11 *lab;
	int ret;

	lab = kzalloc(sizeof(*lab), GFP_KERNEL);
	if (!lab)
		return -ENOMEM;
	kref_init(&lab->kref);
	mutex_init(&lab->lock);
	lab->usb = usb_get_dev(interface_to_usbdev(interface));
	lab->instance = atomic_inc_return(&lab11_next_instance);

	usb_set_intfdata(interface, lab);
	ret = usb_register_dev(interface, &lab11_class);
	if (ret) {
		usb_set_intfdata(interface, NULL);
		kref_put(&lab->kref, lab11_delete);
		return ret;
	}

	dev_info(&interface->dev, "instance %u: /dev/fx2sw%d ready\n",
		 lab->instance, interface->minor - lab11_class.minor_base);
	return 0;
}

static void lab11_disconnect(struct usb_interface *interface)
{
	struct lab11 *lab = usb_get_intfdata(interface);
	unsigned int open_files;

	/* No new opens after this; files that are already open keep a reference. */
	usb_deregister_dev(interface, &lab11_class);

	mutex_lock(&lab->lock);
	lab->disconnected = true;
	open_files = lab->open_files;
	mutex_unlock(&lab->lock);

	if (open_files)
		pr_info("instance %u: board disconnected with %u file(s) open; keeping state until the last close\n",
			lab->instance, open_files);
	else
		pr_info("instance %u: board disconnected; no files open\n",
			lab->instance);
	kref_put(&lab->kref, lab11_delete);
}

static const struct usb_device_id lab11_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab11_ids);

static struct usb_driver lab11_driver = {
	.name = "osrfx2_lab11",
	.probe = lab11_probe,
	.disconnect = lab11_disconnect,
	.id_table = lab11_ids,
};
module_usb_driver(lab11_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 11: survive surprise removal");
MODULE_LICENSE("Dual MIT/GPL");
