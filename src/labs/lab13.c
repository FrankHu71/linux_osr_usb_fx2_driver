// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/completion.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/usb.h>
#include <linux/wait.h>

#define LAB13_MAX_DEPTH 16
#define LAB13_DRAIN_TIMEOUT_MS 100

static unsigned int total_kb = 1024;
module_param(total_kb, uint, 0444);
MODULE_PARM_DESC(total_kb, "Data looped back per run, in KiB (64-16384, default 1024)");

static unsigned int timeout_s = 20;
module_param(timeout_s, uint, 0444);
MODULE_PARM_DESC(timeout_s, "Longest run before it is cancelled, in seconds (1-60, default 20)");

struct lab13;

/* One packet in flight: it is sent on the OUT URB, then read back on the IN URB. */
struct lab13_slot {
	struct lab13 *lab;
	struct urb *out;
	struct urb *in;
	u8 *out_buf;
	u8 *in_buf;
	u32 seq;
	ktime_t sent;
};

struct lab13 {
	struct usb_device *usb;
	struct usb_interface *interface;
	unsigned int out_pipe;
	unsigned int in_pipe;
	unsigned int packet;		/* bytes per URB: one full bulk packet */
	struct mutex run_lock;		/* one run at a time */
	struct usb_anchor anchor;	/* every URB of the current run */
	wait_queue_head_t wait;		/* a run hit an error or its last slot stopped */
	spinlock_t lock;		/* protects everything below */
	bool gone;
	bool unplugged;			/* gone because the board vanished, not unbound */
	u32 packets;			/* packets in this run */
	u32 next_seq;			/* next packet to send */
	u32 received;			/* packets read back and verified */
	unsigned int active;		/* slots with a URB submitted */
	int error;			/* first error of this run */
	u64 latency_sum_ns;
	u64 latency_max_ns;
	char result[160];
};

static void lab13_fill(u8 *buf, unsigned int len, u32 seq)
{
	unsigned int i;

	/* Bytes 0-3 hold the packet number (little-endian); the rest follow from it. */
	for (i = 0; i < 4; i++)
		buf[i] = (u8)(seq >> (8 * i));
	for (; i < len; i++)
		buf[i] = (u8)(seq * 31 + i);
}

/* Called with lab->lock held. Records the first error of the run. */
static void lab13_fail(struct lab13 *lab, int error)
{
	if (error && !lab->error) {
		lab->error = error;
		/* Wake the writer to cancel the other slots instead of waiting for the timeout. */
		wake_up(&lab->wait);
	}
}

/* Called with lab->lock held when a slot stops for good. */
static void lab13_slot_stopped(struct lab13 *lab)
{
	if (!--lab->active)
		wake_up(&lab->wait);
}

/* Called with lab->lock held. Sends the next packet on this slot. */
static int lab13_send(struct lab13_slot *slot)
{
	struct lab13 *lab = slot->lab;
	int ret;

	slot->seq = lab->next_seq++;
	lab13_fill(slot->out_buf, lab->packet, slot->seq);
	slot->sent = ktime_get();
	usb_anchor_urb(slot->out, &lab->anchor);
	ret = usb_submit_urb(slot->out, GFP_ATOMIC);
	if (ret)
		usb_unanchor_urb(slot->out);
	return ret;
}

static void lab13_out_done(struct urb *urb)
{
	struct lab13_slot *slot = urb->context;
	struct lab13 *lab = slot->lab;
	unsigned long flags;
	int ret = urb->status;

	spin_lock_irqsave(&lab->lock, flags);
	if (!ret && urb->actual_length != lab->packet)
		ret = -EREMOTEIO;
	if (!ret && !lab->error) {
		/* The board now holds this packet; ask for it back. */
		usb_anchor_urb(slot->in, &lab->anchor);
		ret = usb_submit_urb(slot->in, GFP_ATOMIC);
		if (!ret)
			goto out;
		usb_unanchor_urb(slot->in);
	}
	lab13_fail(lab, ret);
	lab13_slot_stopped(lab);
out:
	spin_unlock_irqrestore(&lab->lock, flags);
}

static void lab13_in_done(struct urb *urb)
{
	struct lab13_slot *slot = urb->context;
	struct lab13 *lab = slot->lab;
	unsigned long flags;
	int ret = urb->status;
	u64 latency;

	spin_lock_irqsave(&lab->lock, flags);
	if (!ret && (urb->actual_length != lab->packet ||
		     memcmp(slot->in_buf, slot->out_buf, lab->packet))) {
		dev_warn(&lab->interface->dev, "packet %u came back changed\n", slot->seq);
		ret = -EBADMSG;
	}
	if (!ret) {
		latency = ktime_to_ns(ktime_sub(ktime_get(), slot->sent));
		lab->latency_sum_ns += latency;
		lab->latency_max_ns = max(lab->latency_max_ns, latency);
		lab->received++;
		if (!lab->error && lab->next_seq < lab->packets) {
			ret = lab13_send(slot);
			if (!ret)
				goto out;
		}
	}
	lab13_fail(lab, ret);
	lab13_slot_stopped(lab);
out:
	spin_unlock_irqrestore(&lab->lock, flags);
}

static void lab13_free_slots(struct lab13_slot *slots, unsigned int depth)
{
	unsigned int i;

	for (i = 0; i < depth; i++) {
		usb_free_urb(slots[i].out);
		usb_free_urb(slots[i].in);
		kfree(slots[i].out_buf);
		kfree(slots[i].in_buf);
	}
	kfree(slots);
}

static struct lab13_slot *lab13_alloc_slots(struct lab13 *lab, unsigned int depth)
{
	struct lab13_slot *slots;
	unsigned int i;

	slots = kcalloc(depth, sizeof(*slots), GFP_KERNEL);
	if (!slots)
		return NULL;
	for (i = 0; i < depth; i++) {
		struct lab13_slot *slot = &slots[i];

		slot->lab = lab;
		slot->out = usb_alloc_urb(0, GFP_KERNEL);
		slot->in = usb_alloc_urb(0, GFP_KERNEL);
		slot->out_buf = kmalloc(lab->packet, GFP_KERNEL);
		slot->in_buf = kmalloc(lab->packet, GFP_KERNEL);
		if (!slot->out || !slot->in || !slot->out_buf || !slot->in_buf) {
			lab13_free_slots(slots, depth);
			return NULL;
		}
		usb_fill_bulk_urb(slot->out, lab->usb, lab->out_pipe, slot->out_buf,
				  lab->packet, lab13_out_done, slot);
		usb_fill_bulk_urb(slot->in, lab->usb, lab->in_pipe, slot->in_buf,
				  lab->packet, lab13_in_done, slot);
	}
	return slots;
}

static void lab13_set_result(struct lab13 *lab, const char *text)
{
	spin_lock_irq(&lab->lock);
	strscpy(lab->result, text, sizeof(lab->result));
	spin_unlock_irq(&lab->lock);
}

/* Called with lab->lock held. */
static bool lab13_stopping(struct lab13 *lab)
{
	return !lab->active || lab->error;
}

static bool lab13_check(struct lab13 *lab, bool (*test)(struct lab13 *))
{
	bool ret;

	spin_lock_irq(&lab->lock);
	ret = test(lab);
	spin_unlock_irq(&lab->lock);
	return ret;
}

static bool lab13_idle(struct lab13 *lab)
{
	return !lab->active;
}

static bool lab13_is_gone(struct lab13 *lab)
{
	return lab->gone;
}

static long lab13_jiffies_left(ktime_t deadline)
{
	s64 ms = ktime_ms_delta(deadline, ktime_get());

	return ms > 0 ? max_t(long, msecs_to_jiffies(ms), 1) : 0;
}

static void lab13_drain_done(struct urb *urb)
{
	complete(urb->context);
}

/*
 * A cancelled run (or another program) can leave looped-back packets in the
 * board's small buffer. While it is full the board refuses new OUT packets,
 * and every slot waits for its OUT before reading, so read them away first.
 * The reads are anchored, so disconnect can cancel them, and they stop on
 * Ctrl+C or at the run's deadline.
 */
static int lab13_drain(struct lab13 *lab, struct urb *urb, u8 *buf, ktime_t deadline)
{
	struct completion done;
	int drained = 0, ret = 0;
	long left;

	while (drained < 64) {
		if (lab13_check(lab, lab13_is_gone)) {
			ret = -ENODEV;
			break;
		}
		if (!lab13_jiffies_left(deadline)) {
			ret = -ETIMEDOUT;
			break;
		}
		init_completion(&done);
		usb_fill_bulk_urb(urb, lab->usb, lab->in_pipe, buf, lab->packet,
				  lab13_drain_done, &done);
		usb_anchor_urb(urb, &lab->anchor);
		ret = usb_submit_urb(urb, GFP_KERNEL);
		if (ret) {
			usb_unanchor_urb(urb);
			break;
		}
		left = wait_for_completion_interruptible_timeout(&done,
				min_t(long, msecs_to_jiffies(LAB13_DRAIN_TIMEOUT_MS),
				      lab13_jiffies_left(deadline)));
		if (left <= 0)
			usb_kill_urb(urb);	/* waits until the URB is finished */
		if (!urb->status)
			drained++;	/* a stale packet, even if it arrived as we gave up */
		if (left < 0) {
			ret = -EINTR;
			break;
		}
		if (!urb->status)
			continue;
		if (!left && (urb->status == -ENOENT || urb->status == -ECONNRESET))
			ret = 0;	/* nothing more came back: the buffer is empty */
		else
			ret = urb->status;
		break;
	}
	if (drained)
		dev_info(&lab->interface->dev, "discarded %d stale packet(s) before the run\n",
			 drained);
	return ret;
}

static const char *lab13_why(int ret)
{
	switch (ret) {
	case -EINTR:
		return "interrupted";
	case -ETIMEDOUT:
		return "timed out";
	case -ENODEV:
		return "board gone";
	case -ESHUTDOWN:
		return "driver unbound";
	case -EBADMSG:
		return "data mismatch";
	default:
		return "USB error";
	}
}

static int lab13_run(struct lab13 *lab, unsigned int depth)
{
	ktime_t deadline = ktime_add_ms(ktime_get(), (u64)timeout_s * MSEC_PER_SEC);
	char text[sizeof(lab->result)];
	u64 elapsed_us, bytes, latency_sum, latency_max;
	struct lab13_slot *slots;
	u32 received, packets;
	int ret, stop = 0;
	unsigned int i;
	ktime_t start;
	long left;

	slots = lab13_alloc_slots(lab, depth);
	if (!slots)
		return -ENOMEM;

	spin_lock_irq(&lab->lock);
	lab->packets = div_u64((u64)total_kb * 1024, lab->packet);
	lab->next_seq = 0;
	lab->received = 0;
	lab->error = 0;
	lab->latency_sum_ns = 0;
	lab->latency_max_ns = 0;
	lab->active = 0;
	spin_unlock_irq(&lab->lock);

	/* The drain borrows slot 0's IN URB; give it back its normal setup afterward. */
	stop = lab13_drain(lab, slots[0].in, slots[0].in_buf, deadline);
	usb_fill_bulk_urb(slots[0].in, lab->usb, lab->in_pipe, slots[0].in_buf,
			  lab->packet, lab13_in_done, &slots[0]);

	start = ktime_get();
	if (!stop) {
		spin_lock_irq(&lab->lock);
		if (lab->gone)
			stop = -ENODEV;
		for (i = 0; !stop && i < depth && lab->next_seq < lab->packets && !lab->error; i++) {
			lab->active++;
			ret = lab13_send(&slots[i]);
			if (ret) {
				lab->active--;
				lab13_fail(lab, ret);
			}
		}
		spin_unlock_irq(&lab->lock);
	}

	if (!stop) {
		left = wait_event_interruptible_timeout(lab->wait,
				lab13_check(lab, lab13_stopping), lab13_jiffies_left(deadline));
		if (left < 0)
			stop = -EINTR;
		else if (!left)
			stop = -ETIMEDOUT;
		spin_lock_irq(&lab->lock);
		/* Keep the first real error; cancelling below adds its own. */
		if (lab->error)
			stop = lab->error;
		spin_unlock_irq(&lab->lock);
		if (!lab13_check(lab, lab13_idle)) {
			/* Ctrl+C, timeout, or an error: cancel every URB and wait for the slots. */
			usb_poison_anchored_urbs(&lab->anchor);
			wait_event(lab->wait, lab13_check(lab, lab13_idle));
			usb_unpoison_anchored_urbs(&lab->anchor);
		}
	}
	elapsed_us = ktime_to_us(ktime_sub(ktime_get(), start));

	spin_lock_irq(&lab->lock);
	received = lab->received;
	packets = lab->packets;
	latency_sum = lab->latency_sum_ns;
	latency_max = lab->latency_max_ns;
	if (received == packets)
		ret = 0;
	else if (lab->usb->state == USB_STATE_NOTATTACHED)
		ret = -ENODEV;	/* unplugged, even if disconnect() hasn't run yet */
	else if (lab->gone)
		ret = lab->unplugged ? -ENODEV : -ESHUTDOWN;
	else
		ret = stop ? stop : -EIO;
	spin_unlock_irq(&lab->lock);
	lab13_free_slots(slots, depth);

	if (ret) {
		snprintf(text, sizeof(text), "depth %u: stopped after %u of %u packets (%s)\n",
			 depth, received, packets, lab13_why(ret));
	} else {
		bytes = (u64)packets * lab->packet;
		elapsed_us = max_t(u64, elapsed_us, 1);
		/* MB/s = bytes / us; keep two decimals using integer math. */
		snprintf(text, sizeof(text),
			 "depth %u: %llu bytes in %llu.%03llu s = %llu.%02llu MB/s; round trip avg %llu us, max %llu us\n",
			 depth, bytes, elapsed_us / 1000000, (elapsed_us / 1000) % 1000,
			 div64_u64(bytes, elapsed_us), div64_u64(bytes * 100, elapsed_us) % 100,
			 div_u64(div_u64(latency_sum, received), 1000), div_u64(latency_max, 1000));
	}
	lab13_set_result(lab, text);
	if (ret)
		dev_warn(&lab->interface->dev, "%s", text);
	else
		dev_info(&lab->interface->dev, "%s", text);
	/* Unplugged or unbound: either way the writer just sees "No such device". */
	return ret == -ESHUTDOWN ? -ENODEV : ret;
}

static ssize_t run_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct lab13 *lab = usb_get_intfdata(to_usb_interface(dev));
	unsigned int depth;
	int ret;

	ret = kstrtouint(buf, 10, &depth);
	if (ret)
		return ret;
	if (depth < 1 || depth > LAB13_MAX_DEPTH)
		return -EINVAL;
	if (!mutex_trylock(&lab->run_lock))
		return -EBUSY;
	ret = lab13_run(lab, depth);
	mutex_unlock(&lab->run_lock);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(run);

static ssize_t result_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct lab13 *lab = usb_get_intfdata(to_usb_interface(dev));
	char text[sizeof(lab->result)];

	spin_lock_irq(&lab->lock);
	strscpy(text, lab->result, sizeof(text));
	spin_unlock_irq(&lab->lock);
	return sysfs_emit(buf, "%s", text);
}
static DEVICE_ATTR_RO(result);

static struct attribute *lab13_attrs[] = {
	&dev_attr_run.attr,
	&dev_attr_result.attr,
	NULL
};

static const struct attribute_group lab13_group = {
	.attrs = lab13_attrs,
};

static int lab13_probe(struct usb_interface *interface,
		       const struct usb_device_id *id)
{
	struct usb_endpoint_descriptor *in, *out;
	struct lab13 *lab;
	int ret;

	ret = usb_find_common_endpoints(interface->cur_altsetting, &in, &out, NULL, NULL);
	if (ret)
		return ret;

	lab = kzalloc(sizeof(*lab), GFP_KERNEL);
	if (!lab)
		return -ENOMEM;
	lab->usb = interface_to_usbdev(interface);
	lab->interface = interface;
	lab->out_pipe = usb_sndbulkpipe(lab->usb, usb_endpoint_num(out));
	lab->in_pipe = usb_rcvbulkpipe(lab->usb, usb_endpoint_num(in));
	lab->packet = min(usb_endpoint_maxp(in), usb_endpoint_maxp(out));
	if (lab->packet < 8) {
		kfree(lab);
		return -ENODEV;
	}
	mutex_init(&lab->run_lock);
	init_usb_anchor(&lab->anchor);
	init_waitqueue_head(&lab->wait);
	spin_lock_init(&lab->lock);
	strscpy(lab->result, "no run yet\n", sizeof(lab->result));
	usb_set_intfdata(interface, lab);

	ret = sysfs_create_group(&interface->dev.kobj, &lab13_group);
	if (ret) {
		usb_set_intfdata(interface, NULL);
		kfree(lab);
		return ret;
	}
	dev_info(&interface->dev, "bulk OUT 0x%02x, bulk IN 0x%02x, %u-byte packets; %u KiB per run\n",
		 out->bEndpointAddress, in->bEndpointAddress, lab->packet, total_kb);
	return 0;
}

static void lab13_disconnect(struct usb_interface *interface)
{
	struct lab13 *lab = usb_get_intfdata(interface);

	spin_lock_irq(&lab->lock);
	lab->gone = true;
	lab->unplugged = interface_to_usbdev(interface)->state == USB_STATE_NOTATTACHED;
	spin_unlock_irq(&lab->lock);
	/* End a run in progress; its write to run then returns. */
	usb_poison_anchored_urbs(&lab->anchor);
	/* This waits for any run_store() still returning. */
	sysfs_remove_group(&interface->dev.kobj, &lab13_group);
	usb_set_intfdata(interface, NULL);
	kfree(lab);
}

static const struct usb_device_id lab13_ids[] = {
	{ USB_DEVICE_AND_INTERFACE_INFO(0x0547, 0x1002, USB_CLASS_VENDOR_SPEC, 0, 0) },
	{ }
};
MODULE_DEVICE_TABLE(usb, lab13_ids);

static struct usb_driver lab13_driver = {
	.name = "osrfx2_lab13",
	.probe = lab13_probe,
	.disconnect = lab13_disconnect,
	.id_table = lab13_ids,
	/* Let disconnect() cancel the run itself, so it can report why. */
	.soft_unbind = 1,
};

static int __init lab13_init(void)
{
	if (total_kb < 64 || total_kb > 16384 || timeout_s < 1 || timeout_s > 60)
		return -EINVAL;
	return usb_register(&lab13_driver);
}
module_init(lab13_init);

static void __exit lab13_exit(void)
{
	usb_deregister(&lab13_driver);
}
module_exit(lab13_exit);

MODULE_DESCRIPTION("OSR USB-FX2 Lab 13: bulk throughput and URB pipelining");
MODULE_LICENSE("Dual MIT/GPL");
