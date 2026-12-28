// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#include "osrfx2_ioctl.h"

#define FX2_VENDOR_ID       0x0547
#define FX2_PRODUCT_ID      0x1002
#define FX2_BULK_OUT        0x06
#define FX2_BULK_IN         0x88
#define FX2_INTERRUPT_IN    0x81
#define FX2_TIMEOUT_MS      2000
#define FX2_SWITCH_RETRY_MS 100
#define FX2_SWITCH_RETRIES  10
#define FX2_READ_SEVEN_SEG  0xd4
#define FX2_READ_SWITCHES   0xd6
#define FX2_READ_BARGRAPH   0xd7
#define FX2_WRITE_BARGRAPH  0xd8
#define FX2_WRITE_SEVEN_SEG 0xdb

struct osrfx2 {
	struct usb_device *usb;
	struct miscdevice misc;
	struct kref ref;
	struct mutex lock;
	spinlock_t switch_lock;
	wait_queue_head_t switch_wait;
	struct urb *switch_urb;
	u8 *switch_report;
	struct delayed_work switch_retry;
	unsigned int switch_failures;
	bool switch_stalled;
	int switch_error;
	u8 switch_mask;
	bool switch_seen;
	bool switch_pending;
	unsigned int in_pipe;
	unsigned int out_pipe;
	size_t packet_size;
	int index;
	bool connected;
	bool opened;
	char name[24];
};

static DEFINE_IDA(osrfx2_ids);

/* Statuses that mean the URB was cancelled or the device is going away. */
static bool osrfx2_switch_fatal(int status)
{
	switch (status) {
	case -ENOENT:
	case -ECONNRESET:
	case -ESHUTDOWN:
	case -ENODEV:
	case -EPERM:
		return true;
	default:
		return false;
	}
}

/*
 * Handle a failed switch URB or resubmit; called with switch_lock held.
 * Stalls and transient errors are retried from a work item, which can sleep
 * to clear a halt. Returns true if waiters must see the new switch_error.
 */
static bool osrfx2_switch_failed(struct osrfx2 *fx2, int status)
{
	if (fx2->switch_error)
		return false;
	if (!osrfx2_switch_fatal(status) && fx2->switch_failures < FX2_SWITCH_RETRIES) {
		++fx2->switch_failures;
		if (status == -EPIPE)
			fx2->switch_stalled = true;
		schedule_delayed_work(&fx2->switch_retry, msecs_to_jiffies(FX2_SWITCH_RETRY_MS));
		return false;
	}
	if (!osrfx2_switch_fatal(status))
		dev_warn(&fx2->usb->dev, "switch events stopped after %u failed retries: %d\n",
			 fx2->switch_failures, status);
	fx2->switch_error = status == -ESHUTDOWN ? -ENODEV : status;
	return true;
}

static void osrfx2_switch_complete(struct urb *urb)
{
	struct osrfx2 *fx2 = urb->context;
	unsigned long flags;
	bool notify = false;
	int ret = urb->status;

	spin_lock_irqsave(&fx2->switch_lock, flags);
	if (fx2->switch_error) {
		spin_unlock_irqrestore(&fx2->switch_lock, flags);
		return;
	}
	if (!ret) {
		fx2->switch_failures = 0;
		if (urb->actual_length == 1 &&
		    (!fx2->switch_seen || fx2->switch_report[0] != fx2->switch_mask)) {
			fx2->switch_mask = fx2->switch_report[0];
			fx2->switch_seen = true;
			fx2->switch_pending = true;
			notify = true;
		}
	}
	spin_unlock_irqrestore(&fx2->switch_lock, flags);

	/* Poisoning the URB on disconnect also prevents a racing resubmit. */
	if (!ret)
		ret = usb_submit_urb(urb, GFP_ATOMIC);
	if (ret) {
		spin_lock_irqsave(&fx2->switch_lock, flags);
		notify |= osrfx2_switch_failed(fx2, ret);
		spin_unlock_irqrestore(&fx2->switch_lock, flags);
	}
	if (notify)
		wake_up_interruptible_all(&fx2->switch_wait);
}

/*
 * Like usb_clear_halt(), but with the driver's request timeout instead of
 * the core's 5 s, because disconnect waits for a running retry.
 */
static int osrfx2_clear_switch_halt(struct osrfx2 *fx2)
{
	int ret;

	ret = usb_control_msg(fx2->usb, usb_sndctrlpipe(fx2->usb, 0), USB_REQ_CLEAR_FEATURE,
			      USB_RECIP_ENDPOINT, USB_ENDPOINT_HALT, FX2_INTERRUPT_IN,
			      NULL, 0, FX2_TIMEOUT_MS);
	if (ret < 0)
		return ret;
	/* Reset the host's data toggle to match the device's. */
	usb_reset_endpoint(fx2->usb, FX2_INTERRUPT_IN);
	return 0;
}

static void osrfx2_switch_retry(struct work_struct *work)
{
	struct osrfx2 *fx2 = container_of(to_delayed_work(work), struct osrfx2, switch_retry);
	bool stalled, notify;
	int ret;

	spin_lock_irq(&fx2->switch_lock);
	ret = fx2->switch_error;
	stalled = fx2->switch_stalled;
	fx2->switch_stalled = false;
	spin_unlock_irq(&fx2->switch_lock);
	if (ret)
		return;

	if (stalled)
		ret = osrfx2_clear_switch_halt(fx2);
	if (stalled && !ret)
		dev_info(&fx2->usb->dev, "cleared a stall on the switch endpoint\n");
	stalled = stalled && ret;
	if (!ret)
		ret = usb_submit_urb(fx2->switch_urb, GFP_KERNEL);
	if (!ret)
		return;

	spin_lock_irq(&fx2->switch_lock);
	fx2->switch_stalled |= stalled;
	notify = osrfx2_switch_failed(fx2, ret);
	spin_unlock_irq(&fx2->switch_lock);
	if (notify)
		wake_up_interruptible_all(&fx2->switch_wait);
}

static void osrfx2_start_switch_events(struct osrfx2 *fx2, struct usb_interface *interface)
{
	const struct usb_host_interface *alt = interface->cur_altsetting;
	const struct usb_endpoint_descriptor *ep;
	unsigned int i, count, pipe;
	int ret;

	fx2->switch_error = -EOPNOTSUPP;
	for (i = 0; i < alt->desc.bNumEndpoints; ++i) {
		ep = &alt->endpoint[i].desc;
		if (ep->bEndpointAddress == FX2_INTERRUPT_IN && usb_endpoint_is_int_in(ep))
			break;
	}
	if (i == alt->desc.bNumEndpoints)
		return;
	count = usb_endpoint_maxp(ep);
	if (!count)
		return;
	fx2->switch_urb = usb_alloc_urb(0, GFP_KERNEL);
	fx2->switch_report = kmalloc(count, GFP_KERNEL);
	if (!fx2->switch_urb || !fx2->switch_report) {
		fx2->switch_error = -ENOMEM;
		return;
	}

	pipe = usb_rcvintpipe(fx2->usb, usb_endpoint_num(ep));
	usb_fill_int_urb(fx2->switch_urb, fx2->usb, pipe, fx2->switch_report, count,
			 osrfx2_switch_complete, fx2, ep->bInterval);
	fx2->switch_error = 0;
	ret = usb_submit_urb(fx2->switch_urb, GFP_KERNEL);
	if (ret)
		fx2->switch_error = ret;
}

static void osrfx2_stop_switch_events(struct osrfx2 *fx2)
{
	spin_lock_irq(&fx2->switch_lock);
	fx2->switch_error = -ENODEV;
	spin_unlock_irq(&fx2->switch_lock);
	wake_up_interruptible_all(&fx2->switch_wait);
	if (fx2->switch_urb)
		usb_poison_urb(fx2->switch_urb);
	/* switch_error is set, so neither the URB nor the work can requeue it. */
	cancel_delayed_work_sync(&fx2->switch_retry);
}

static void osrfx2_free(struct kref *ref)
{
	struct osrfx2 *fx2 = container_of(ref, struct osrfx2, ref);

	ida_free(&osrfx2_ids, fx2->index);
	usb_free_urb(fx2->switch_urb);
	kfree(fx2->switch_report);
	usb_put_dev(fx2->usb);
	kfree(fx2);
}

static int osrfx2_open(struct inode *inode, struct file *file)
{
	struct osrfx2 *fx2 = container_of(file->private_data, struct osrfx2, misc);
	int ret;

	ret = mutex_lock_interruptible(&fx2->lock);
	if (ret)
		return ret;

	if (!fx2->connected) {
		ret = -ENODEV;
	} else if (fx2->opened) {
		ret = -EBUSY;
	} else {
		fx2->opened = true;
		spin_lock_irq(&fx2->switch_lock);
		fx2->switch_pending = false;
		spin_unlock_irq(&fx2->switch_lock);
		kref_get(&fx2->ref);
		file->private_data = fx2;
		ret = stream_open(inode, file);
	}

	mutex_unlock(&fx2->lock);
	return ret;
}

static int osrfx2_release(struct inode *inode, struct file *file)
{
	struct osrfx2 *fx2 = file->private_data;

	mutex_lock(&fx2->lock);
	fx2->opened = false;
	mutex_unlock(&fx2->lock);
	kref_put(&fx2->ref, osrfx2_free);
	return 0;
}

static int osrfx2_bulk(struct osrfx2 *fx2, unsigned int pipe,
		       void *buf, size_t count)
{
	int actual = 0;
	int ret;

	ret = mutex_lock_interruptible(&fx2->lock);
	if (ret)
		return ret;

	if (fx2->connected)
		ret = usb_bulk_msg(fx2->usb, pipe, buf, count, &actual,
				   FX2_TIMEOUT_MS);
	else
		ret = -ENODEV;
	mutex_unlock(&fx2->lock);

	return ret ? ret : actual;
}

static ssize_t osrfx2_read(struct file *file, char __user *buf, size_t count,
			  loff_t *offset)
{
	struct osrfx2 *fx2 = file->private_data;
	u8 *data;
	int ret;

	if (!count)
		return 0;
	if (file->f_flags & O_NONBLOCK)
		return -EOPNOTSUPP;

	count = min(count, fx2->packet_size);
	data = kmalloc(count, GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	ret = osrfx2_bulk(fx2, fx2->in_pipe, data, count);
	if (ret > 0 && copy_to_user(buf, data, ret))
		ret = -EFAULT;
	kfree(data);
	return ret;
}

static ssize_t osrfx2_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *offset)
{
	struct osrfx2 *fx2 = file->private_data;
	u8 *data;
	int ret;

	if (!count)
		return 0;
	if (file->f_flags & O_NONBLOCK)
		return -EOPNOTSUPP;

	count = min(count, fx2->packet_size);
	data = memdup_user(buf, count);
	if (IS_ERR(data))
		return PTR_ERR(data);

	ret = osrfx2_bulk(fx2, fx2->out_pipe, data, count);
	kfree(data);
	return ret;
}

static bool osrfx2_switch_ready(struct osrfx2 *fx2)
{
	return READ_ONCE(fx2->switch_pending) || READ_ONCE(fx2->switch_error);
}

static __poll_t osrfx2_poll(struct file *file, poll_table *wait)
{
	struct osrfx2 *fx2 = file->private_data;

	poll_wait(file, &fx2->switch_wait, wait);
	if (READ_ONCE(fx2->switch_error) == -ENODEV)
		return EPOLLERR | EPOLLHUP;
	/* Preserve the default readiness for clients of the synchronous bulk API. */
	return DEFAULT_POLLMASK | (osrfx2_switch_ready(fx2) ? EPOLLPRI : 0);
}

static long osrfx2_wait_switch_event(struct file *file, u8 __user *user_value)
{
	struct osrfx2 *fx2 = file->private_data;
	int ret;
	u8 mask;

	if (!(file->f_mode & FMODE_READ))
		return -EBADF;
	for (;;) {
		spin_lock_irq(&fx2->switch_lock);
		ret = fx2->switch_error;
		if (!ret && fx2->switch_pending) {
			mask = fx2->switch_mask;
			fx2->switch_pending = false;
			spin_unlock_irq(&fx2->switch_lock);
			return put_user(mask, user_value) ? -EFAULT : 0;
		}
		spin_unlock_irq(&fx2->switch_lock);

		if (ret)
			return ret;
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(fx2->switch_wait, osrfx2_switch_ready(fx2));
		if (ret)
			return ret;
	}
}

static long osrfx2_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct osrfx2 *fx2 = file->private_data;
	u8 __user *user_value = (u8 __user *)arg;
	bool write = false;
	u8 request, value;
	int ret;

	switch (cmd) {
	case OSRFX2_WAIT_SWITCH_EVENT:
		return osrfx2_wait_switch_event(file, user_value);
	case OSRFX2_GET_SWITCHES:
		request = FX2_READ_SWITCHES;
		break;
	case OSRFX2_GET_BARGRAPH:
		request = FX2_READ_BARGRAPH;
		break;
	case OSRFX2_SET_BARGRAPH:
		request = FX2_WRITE_BARGRAPH;
		write = true;
		break;
	case OSRFX2_GET_SEVEN_SEG:
		request = FX2_READ_SEVEN_SEG;
		break;
	case OSRFX2_SET_SEVEN_SEG:
		request = FX2_WRITE_SEVEN_SEG;
		write = true;
		break;
	default:
		return -ENOTTY;
	}

	if (file->f_flags & O_NONBLOCK)
		return -EOPNOTSUPP;
	if (write && !(file->f_mode & FMODE_WRITE))
		return -EBADF;
	if (!write && !(file->f_mode & FMODE_READ))
		return -EBADF;
	if (write && get_user(value, user_value))
		return -EFAULT;

	ret = mutex_lock_interruptible(&fx2->lock);
	if (ret)
		return ret;

	if (!fx2->connected) {
		ret = -ENODEV;
	} else if (write) {
		ret = usb_control_msg_send(fx2->usb, 0, request,
					   USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
					   0, 0, &value, sizeof(value),
					   FX2_TIMEOUT_MS, GFP_KERNEL);
	} else {
		ret = usb_control_msg_recv(fx2->usb, 0, request,
					   USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
					   0, 0, &value, sizeof(value),
					   FX2_TIMEOUT_MS, GFP_KERNEL);
	}

	mutex_unlock(&fx2->lock);
	if (!ret && !write && put_user(value, user_value))
		ret = -EFAULT;
	return ret;
}

static const struct file_operations osrfx2_fops = {
	.owner          = THIS_MODULE,
	.open           = osrfx2_open,
	.release        = osrfx2_release,
	.read           = osrfx2_read,
	.write          = osrfx2_write,
	.poll           = osrfx2_poll,
	.unlocked_ioctl = osrfx2_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl   = compat_ptr_ioctl,
#endif
};

static int osrfx2_probe(struct usb_interface *interface,
			const struct usb_device_id *id)
{
	struct usb_endpoint_descriptor *in, *out;
	struct osrfx2 *fx2;
	int ret;

	ret = usb_find_common_endpoints(interface->cur_altsetting, &in, &out, NULL, NULL);
	if (ret || in->bEndpointAddress != FX2_BULK_IN || out->bEndpointAddress != FX2_BULK_OUT ||
	    !usb_endpoint_maxp(in) || !usb_endpoint_maxp(out))
		return -ENODEV;

	fx2 = kzalloc(sizeof(*fx2), GFP_KERNEL);
	if (!fx2)
		return -ENOMEM;

	ret = ida_alloc(&osrfx2_ids, GFP_KERNEL);
	if (ret < 0) {
		kfree(fx2);
		return ret;
	}

	fx2->index = ret;
	fx2->usb = usb_get_dev(interface_to_usbdev(interface));
	fx2->in_pipe = usb_rcvbulkpipe(fx2->usb, usb_endpoint_num(in));
	fx2->out_pipe = usb_sndbulkpipe(fx2->usb, usb_endpoint_num(out));
	fx2->packet_size = min(usb_endpoint_maxp(in), usb_endpoint_maxp(out));
	fx2->connected = true;
	kref_init(&fx2->ref);
	mutex_init(&fx2->lock);
	spin_lock_init(&fx2->switch_lock);
	init_waitqueue_head(&fx2->switch_wait);
	INIT_DELAYED_WORK(&fx2->switch_retry, osrfx2_switch_retry);

	snprintf(fx2->name, sizeof(fx2->name), "osrfx2%d", fx2->index);
	fx2->misc.minor = MISC_DYNAMIC_MINOR;
	fx2->misc.name = fx2->name;
	fx2->misc.fops = &osrfx2_fops;
	fx2->misc.parent = &interface->dev;
	fx2->misc.mode = 0600;

	osrfx2_start_switch_events(fx2, interface);
	ret = misc_register(&fx2->misc);
	if (ret) {
		osrfx2_stop_switch_events(fx2);
		kref_put(&fx2->ref, osrfx2_free);
		return ret;
	}

	usb_set_intfdata(interface, fx2);
	dev_info(&interface->dev, "registered /dev/%s\n", fx2->name);
	return 0;
}

static void osrfx2_disconnect(struct usb_interface *interface)
{
	struct osrfx2 *fx2 = usb_get_intfdata(interface);

	usb_set_intfdata(interface, NULL);
	/* misc_open locks the misc layer before calling osrfx2_open. */
	misc_deregister(&fx2->misc);
	osrfx2_stop_switch_events(fx2);
	mutex_lock(&fx2->lock);
	fx2->connected = false;
	mutex_unlock(&fx2->lock);
	kref_put(&fx2->ref, osrfx2_free);
}

static const struct usb_device_id osrfx2_table[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(FX2_VENDOR_ID, FX2_PRODUCT_ID,
					USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, osrfx2_table);

static struct usb_driver osrfx2_driver = {
	.name       = "osrfx2",
	.probe      = osrfx2_probe,
	.disconnect = osrfx2_disconnect,
	.id_table   = osrfx2_table,
};
module_usb_driver(osrfx2_driver);

MODULE_DESCRIPTION("OSR USB-FX2 Learning Kit driver");
MODULE_LICENSE("Dual MIT/GPL");
