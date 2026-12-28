// SPDX-License-Identifier: GPL-2.0-only OR MIT
#include <linux/completion.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/usb.h>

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
	struct completion done;		/* the last slot of a run has stopped */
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
	if (error && !lab->error)
		lab->error = error;
}

/* Called with lab->lock held when a slot stops for good. */
static void lab13_slot_stopped(struct lab13 *lab)
{
	if (!--lab->active)
		complete(&lab->done);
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

/*
 * A cancelled run (or another program) can leave looped-back packets in the
 * board's small buffer. While it is full the board refuses new OUT packets,
 * and every slot waits for its OUT before reading, so read them away first.
 */
static int lab13_drain(struct lab13 *lab, u8 *buf)
{
	int actual, ret, drained = 0;

	while (drained < 64) {
		ret = usb_bulk_msg(lab->usb, lab->in_pipe, buf, lab->packet, &actual,
				   LAB13_DRAIN_TIMEOUT_MS);
		if (ret == -ETIMEDOUT)
			break;
		if (ret)
			return ret;
		drained++;
	}
	if (drained)
		dev_info(&lab->interface->dev, "discarded %d stale packet(s) before the run\n",
			 drained);
	return 0;
}

static int lab13_run(struct lab13 *lab, unsigned int depth)
{
	struct lab13_slot *slots;
	char text[sizeof(lab->result)];
	u64 elapsed_us, bytes, latency_sum, latency_max;
	u32 received, packets;
	unsigned int i;
	long left;
	ktime_t start;
	int ret;

	slots = lab13_alloc_slots(lab, depth);
	if (!slots)
		return -ENOMEM;
	ret = lab13_drain(lab, slots[0].in_buf);
	if (ret) {
		lab13_free_slots(slots, depth);
		return ret;
	}

	spin_lock_irq(&lab->lock);
	if (lab->gone) {
		spin_unlock_irq(&lab->lock);
		lab13_free_slots(slots, depth);
		return -ENODEV;
	}
	lab->packets = div_u64((u64)total_kb * 1024, lab->packet);
	lab->next_seq = 0;
	lab->received = 0;
	lab->error = 0;
	lab->latency_sum_ns = 0;
	lab->latency_max_ns = 0;
	lab->active = 0;
	reinit_completion(&lab->done);
	start = ktime_get();
	for (i = 0; i < depth && lab->next_seq < lab->packets && !lab->error; i++) {
		lab->active++;
		ret = lab13_send(&slots[i]);
		if (ret) {
			lab13_fail(lab, ret);
			lab->active--;
		}
	}
	if (!lab->active)
		complete(&lab->done);
	spin_unlock_irq(&lab->lock);

	left = wait_for_completion_interruptible_timeout(&lab->done, timeout_s * HZ);
	if (left <= 0) {
		/* Ctrl+C or timeout: cancel every URB and wait for the slots to stop. */
		usb_poison_anchored_urbs(&lab->anchor);
		wait_for_completion(&lab->done);
		usb_unpoison_anchored_urbs(&lab->anchor);
	}
	elapsed_us = ktime_to_us(ktime_sub(ktime_get(), start));

	spin_lock_irq(&lab->lock);
	received = lab->received;
	packets = lab->packets;
	latency_sum = lab->latency_sum_ns;
	latency_max = lab->latency_max_ns;
	if (received == packets)
		ret = 0;
	else if (lab->gone)
		ret = lab->unplugged ? -ENODEV : -ESHUTDOWN;
	else if (left < 0)
		ret = -EINTR;
	else if (!left)
		ret = -ETIMEDOUT;
	else
		ret = lab->error ? lab->error : -EIO;
	spin_unlock_irq(&lab->lock);
	lab13_free_slots(slots, depth);

	if (ret) {
		snprintf(text, sizeof(text), "depth %u: stopped after %u of %u packets (%s)\n",
			 depth, received, packets,
			 ret == -EINTR ? "interrupted" : ret == -ETIMEDOUT ? "timed out" :
			 ret == -ENODEV ? "board gone" : ret == -ESHUTDOWN ? "driver unbound" : ret == -EBADMSG ? "data mismatch" :
			 "USB error");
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
	init_completion(&lab->done);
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
