// SPDX-License-Identifier: GPL-2.0
#include <linux/atomic.h>
#include <linux/build_bug.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/kfifo.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/uaccess.h>
#include <linux/wiegand.h>

#define WIEGAND_FIFO_DEPTH		64
#define WIEGAND_FRAME_TIMEOUT_MS		200
#define WIEGAND_STALE_GAP_MS		240

static int wiegand_dbg_level = 1;
module_param_named(dbg_level, wiegand_dbg_level, int, 0644);
MODULE_PARM_DESC(dbg_level,
		 "0=errors only, 1=one summary per received frame");

static_assert(sizeof(struct wiegand_event) == WIEGAND_EVENT_SIZE);

struct wiegand_frame {
	u64 raw;
	unsigned int bits;
	unsigned int d0_count;
	unsigned int d1_count;
	unsigned int d0_sampled_high;
	unsigned int d1_sampled_high;
	u64 first_ns;
	u64 last_ns;
	u64 min_gap_ns;
	u64 max_gap_ns;
};

struct wiegand_dev {
	struct timer_list wiegand_timer;
	wait_queue_head_t read_queue;
	spinlock_t rx_lock;
	DECLARE_KFIFO(event_fifo, struct wiegand_event, WIEGAND_FIFO_DEPTH);
	atomic_t opened;
	u32 sequence;
	u64 fifo_dropped;
	u64 rx_raw;
	unsigned int rx_bits;
	unsigned int rx_d0_count;
	unsigned int rx_d1_count;
	unsigned int rx_d0_sampled_high;
	unsigned int rx_d1_sampled_high;
	u64 rx_first_ns;
	u64 rx_last_ns;
	u64 rx_min_gap_ns;
	u64 rx_max_gap_ns;
	int gpio_d0;
	int gpio_d1;
	int d0_irq;
	int d1_irq;
	bool irqs_requested;
};

static struct wiegand_dev *rf_card;

static void reset_rx_capture_locked(struct wiegand_dev *card)
{
	card->rx_raw = 0;
	card->rx_bits = 0;
	card->rx_d0_count = 0;
	card->rx_d1_count = 0;
	card->rx_d0_sampled_high = 0;
	card->rx_d1_sampled_high = 0;
	card->rx_first_ns = 0;
	card->rx_last_ns = 0;
	card->rx_min_gap_ns = 0;
	card->rx_max_gap_ns = 0;
}

static void reset_device_state(struct wiegand_dev *card)
{
	unsigned long flags;

	spin_lock_irqsave(&card->rx_lock, flags);
	reset_rx_capture_locked(card);
	kfifo_reset(&card->event_fifo);
	card->sequence = 0;
	card->fifo_dropped = 0;
	spin_unlock_irqrestore(&card->rx_lock, flags);
}

static bool is_wgdata_valid(unsigned int bits, u64 raw)
{
	unsigned int i;
	unsigned int one_num = 0;
	unsigned int bit_num;
	u64 check_temp;

	if (bits == 26) {
		bit_num = 13;
		check_temp = raw >> 13;
	} else if (bits == 34) {
		bit_num = 17;
		check_temp = raw >> 17;
	} else {
		return false;
	}

	for (i = 0; i < bit_num; i++) {
		if (check_temp & 0x01)
			one_num++;
		check_temp >>= 1;
	}

	/* The leading half, including its parity bit, must be even. */
	if (one_num & 1)
		return false;

	check_temp = raw;
	one_num = 0;
	for (i = 0; i < bit_num; i++) {
		if (check_temp & 0x01)
			one_num++;
		check_temp >>= 1;
	}

	/* The trailing half, including its parity bit, must be odd. */
	return one_num & 1;
}

static void wiegand_log_frame(const struct wiegand_frame *frame,
		bool length_valid, bool parity_valid,
		const struct wiegand_event *event)
{
	unsigned long long duration_us;
	unsigned long long min_gap_us;
	unsigned long long max_gap_us;
	u32 sequence = event ? event->sequence : 0;
	u8 event_flags = event ? event->flags : 0;

	duration_us = frame->last_ns >= frame->first_ns ?
		div_u64(frame->last_ns - frame->first_ns, NSEC_PER_USEC) : 0;
	min_gap_us = div_u64(frame->min_gap_ns, NSEC_PER_USEC);
	max_gap_us = div_u64(frame->max_gap_ns, NSEC_PER_USEC);

	if (!length_valid || !parity_valid) {
		pr_warn("wiegand rx: bits=%u d0=%u d1=%u raw=0x%llx "
			"duration_us=%llu gap_us=%llu-%llu "
			"sampled_high_d0=%u sampled_high_d1=%u "
			"length=%s parity=%s sequence=%u flags=0x%02x\n",
			frame->bits, frame->d0_count, frame->d1_count,
			(unsigned long long)frame->raw, duration_us,
			min_gap_us, max_gap_us, frame->d0_sampled_high,
			frame->d1_sampled_high,
			length_valid ? "ok" : "fail",
			length_valid ? "fail" : "n/a",
			sequence, event_flags);
	} else if (wiegand_dbg_level) {
		pr_info("wiegand rx: bits=%u d0=%u d1=%u raw=0x%llx "
			 "duration_us=%llu gap_us=%llu-%llu "
			 "sampled_high_d0=%u sampled_high_d1=%u "
			 "length=ok parity=ok sequence=%u flags=0x%02x\n",
			 frame->bits, frame->d0_count, frame->d1_count,
			 (unsigned long long)frame->raw, duration_us,
			 min_gap_us, max_gap_us, frame->d0_sampled_high,
			 frame->d1_sampled_high, sequence, event_flags);
	}
}

static void wiegand_handler(struct timer_list *timer)
{
	struct wiegand_dev *card = from_timer(card, timer, wiegand_timer);
	struct wiegand_event event = { 0 };
	struct wiegand_event discarded;
	struct wiegand_frame frame;
	unsigned long flags;
	u64 dropped_total = 0;
	bool length_valid;
	bool parity_valid = false;
	bool overflow = false;

	spin_lock_irqsave(&card->rx_lock, flags);
	frame.raw = card->rx_raw;
	frame.bits = card->rx_bits;
	frame.d0_count = card->rx_d0_count;
	frame.d1_count = card->rx_d1_count;
	frame.d0_sampled_high = card->rx_d0_sampled_high;
	frame.d1_sampled_high = card->rx_d1_sampled_high;
	frame.first_ns = card->rx_first_ns;
	frame.last_ns = card->rx_last_ns;
	frame.min_gap_ns = card->rx_min_gap_ns;
	frame.max_gap_ns = card->rx_max_gap_ns;
	reset_rx_capture_locked(card);
	spin_unlock_irqrestore(&card->rx_lock, flags);

	if (!frame.bits)
		return;

	length_valid = frame.bits == 26 || frame.bits == 34;
	if (length_valid) {
		parity_valid = is_wgdata_valid(frame.bits, frame.raw);
		event.timestamp_ns = frame.last_ns;
		event.raw = frame.raw;
		event.bits = frame.bits;
		if (frame.bits == 26)
			event.data = (frame.raw >> 1) & 0xffffff;
		else
			event.data = (frame.raw >> 1) & 0xffffffff;
		if (!parity_valid)
			event.flags |= WIEGAND_EVENT_FLAG_PARITY_ERROR;

		spin_lock_irqsave(&card->rx_lock, flags);
		card->sequence++;
		if (!card->sequence)
			card->sequence++;
		event.sequence = card->sequence;
		if (kfifo_is_full(&card->event_fifo)) {
			WARN_ON_ONCE(!kfifo_get(&card->event_fifo, &discarded));
			event.flags |= WIEGAND_EVENT_FLAG_FIFO_OVERFLOW;
			card->fifo_dropped++;
			dropped_total = card->fifo_dropped;
			overflow = true;
		}
		WARN_ON_ONCE(!kfifo_put(&card->event_fifo, event));
		spin_unlock_irqrestore(&card->rx_lock, flags);

		wake_up_interruptible(&card->read_queue);
	}

	wiegand_log_frame(&frame, length_valid, parity_valid,
			  length_valid ? &event : NULL);

	if (overflow)
		pr_warn_ratelimited("wiegand fifo overflow: dropped_total=%llu "
				    "new_sequence=%u\n",
				    (unsigned long long)dropped_total,
				    event.sequence);
}

static void wiegand_record_pulse(struct wiegand_dev *card, int value,
		int sampled_level)
{
	unsigned long flags;
	u64 now_ns;
	u64 gap_ns = 0;

	spin_lock_irqsave(&card->rx_lock, flags);
	now_ns = ktime_get_ns();

	if (card->rx_last_ns) {
		gap_ns = now_ns - card->rx_last_ns;
		if (gap_ns >= WIEGAND_STALE_GAP_MS * NSEC_PER_MSEC) {
			reset_rx_capture_locked(card);
			gap_ns = 0;
		}
	}

	if (!card->rx_bits) {
		card->rx_first_ns = now_ns;
	} else {
		if (!card->rx_min_gap_ns || gap_ns < card->rx_min_gap_ns)
			card->rx_min_gap_ns = gap_ns;
		if (gap_ns > card->rx_max_gap_ns)
			card->rx_max_gap_ns = gap_ns;
	}

	card->rx_last_ns = now_ns;
	card->rx_raw = (card->rx_raw << 1) | !!value;
	card->rx_bits++;
	if (value) {
		card->rx_d1_count++;
		if (sampled_level)
			card->rx_d1_sampled_high++;
	} else {
		card->rx_d0_count++;
		if (sampled_level)
			card->rx_d0_sampled_high++;
	}

	mod_timer(&card->wiegand_timer,
		  jiffies + msecs_to_jiffies(WIEGAND_FRAME_TIMEOUT_MS));
	spin_unlock_irqrestore(&card->rx_lock, flags);
}

static irqreturn_t wiegand_irq0(int irq, void *dev_id)
{
	struct wiegand_dev *card = dev_id;
	int sampled_level;

	sampled_level = gpio_get_value(card->gpio_d0);
	wiegand_record_pulse(card, 0, sampled_level);

	return IRQ_HANDLED;
}

static irqreturn_t wiegand_irq1(int irq, void *dev_id)
{
	struct wiegand_dev *card = dev_id;
	int sampled_level;

	sampled_level = gpio_get_value(card->gpio_d1);
	wiegand_record_pulse(card, 1, sampled_level);

	return IRQ_HANDLED;
}

static bool wiegand_fifo_has_data(struct wiegand_dev *card)
{
	unsigned long flags;
	bool has_data;

	spin_lock_irqsave(&card->rx_lock, flags);
	has_data = !kfifo_is_empty(&card->event_fifo);
	spin_unlock_irqrestore(&card->rx_lock, flags);

	return has_data;
}

static ssize_t wiegand_read(struct file *filp, char __user *buf, size_t size,
		loff_t *ppos)
{
	struct wiegand_dev *card = filp->private_data;
	struct wiegand_event *events;
	unsigned long flags;
	size_t max_events;
	unsigned int event_count;
	size_t bytes;
	int ret;

	if (size < sizeof(*events) || size % sizeof(*events))
		return -EINVAL;

	for (;;) {
		if (filp->f_flags & O_NONBLOCK) {
			if (!wiegand_fifo_has_data(card))
				return -EAGAIN;
		} else {
			ret = wait_event_interruptible(card->read_queue,
					wiegand_fifo_has_data(card));
			if (ret)
				return ret;
		}

		max_events = min_t(size_t, size / sizeof(*events),
				   WIEGAND_FIFO_DEPTH);
		events = kcalloc(max_events, sizeof(*events), GFP_KERNEL);
		if (!events)
			return -ENOMEM;

		spin_lock_irqsave(&card->rx_lock, flags);
		event_count = kfifo_out(&card->event_fifo, events, max_events);
		spin_unlock_irqrestore(&card->rx_lock, flags);

		if (event_count)
			break;

		kfree(events);
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
	}

	bytes = event_count * sizeof(*events);
	if (copy_to_user(buf, events, bytes))
		ret = -EFAULT;
	else
		ret = bytes;

	kfree(events);
	return ret;
}

static __poll_t wiegand_poll(struct file *filp, poll_table *wait)
{
	struct wiegand_dev *card = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &card->read_queue, wait);
	if (wiegand_fifo_has_data(card))
		mask |= EPOLLIN | EPOLLRDNORM;

	return mask;
}

static int wiegand_open(struct inode *inode, struct file *filp)
{
	struct wiegand_dev *card = READ_ONCE(rf_card);
	int ret;

	if (!card)
		return -ENODEV;
	if (atomic_cmpxchg(&card->opened, 0, 1))
		return -EBUSY;

	filp->private_data = card;
	ret = nonseekable_open(inode, filp);
	if (ret)
		atomic_set(&card->opened, 0);

	return ret;
}

static int wiegand_release(struct inode *inode, struct file *filp)
{
	struct wiegand_dev *card = filp->private_data;

	if (card)
		atomic_set(&card->opened, 0);

	return 0;
}

static const struct file_operations wiegand_fops = {
	.owner = THIS_MODULE,
	.open = wiegand_open,
	.read = wiegand_read,
	.poll = wiegand_poll,
	.release = wiegand_release,
	.llseek = no_llseek,
};

static struct miscdevice wiegand_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "wiegand",
	.fops = &wiegand_fops,
};

static int request_irqs(struct wiegand_dev *card)
{
	int ret;

	card->d0_irq = gpio_to_irq(card->gpio_d0);
	if (card->d0_irq < 0)
		return card->d0_irq;

	card->d1_irq = gpio_to_irq(card->gpio_d1);
	if (card->d1_irq < 0)
		return card->d1_irq;

	ret = request_irq(card->d0_irq, wiegand_irq0, IRQF_TRIGGER_FALLING,
			  "wiegand_data0", card);
	if (ret)
		return ret;

	ret = request_irq(card->d1_irq, wiegand_irq1, IRQF_TRIGGER_FALLING,
			  "wiegand_data1", card);
	if (ret) {
		free_irq(card->d0_irq, card);
		return ret;
	}

	card->irqs_requested = true;
	return 0;
}

static void free_irqs(struct wiegand_dev *card)
{
	if (!card->irqs_requested)
		return;

	free_irq(card->d0_irq, card);
	free_irq(card->d1_irq, card);
	card->irqs_requested = false;
}

static ssize_t d0_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct wiegand_dev *card = dev_get_drvdata(dev);

	if (!card)
		return -ENODEV;

	return sysfs_emit(buf, "%d\n", gpio_get_value(card->gpio_d0));
}

static ssize_t d1_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct wiegand_dev *card = dev_get_drvdata(dev);

	if (!card)
		return -ENODEV;

	return sysfs_emit(buf, "%d\n", gpio_get_value(card->gpio_d1));
}

static DEVICE_ATTR_RO(d0);
static DEVICE_ATTR_RO(d1);

static struct attribute *wiegand_attributes[] = {
	&dev_attr_d0.attr,
	&dev_attr_d1.attr,
	NULL,
};

static const struct attribute_group wiegand_attribute_group = {
	.attrs = wiegand_attributes,
};

static int wiegand_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct wiegand_dev *card;
	int ret;

	card = kzalloc(sizeof(*card), GFP_KERNEL);
	if (!card)
		return -ENOMEM;

	platform_set_drvdata(pdev, card);
	rf_card = card;

	card->gpio_d0 = of_get_named_gpio(np, "d0-gpio", 0);
	if (!gpio_is_valid(card->gpio_d0)) {
		ret = card->gpio_d0 < 0 ? card->gpio_d0 : -EINVAL;
		goto fail_card;
	}

	card->gpio_d1 = of_get_named_gpio(np, "d1-gpio", 0);
	if (!gpio_is_valid(card->gpio_d1)) {
		ret = card->gpio_d1 < 0 ? card->gpio_d1 : -EINVAL;
		goto fail_card;
	}

	ret = gpio_request(card->gpio_d0, "wiegand_d0");
	if (ret)
		goto fail_card;

	ret = gpio_request(card->gpio_d1, "wiegand_d1");
	if (ret)
		goto fail_gpio_d0;

	spin_lock_init(&card->rx_lock);
	INIT_KFIFO(card->event_fifo);
	atomic_set(&card->opened, 0);
	init_waitqueue_head(&card->read_queue);
	timer_setup(&card->wiegand_timer, wiegand_handler, 0);
	reset_device_state(card);

	ret = gpio_direction_input(card->gpio_d0);
	if (ret)
		goto fail_timer;

	ret = gpio_direction_input(card->gpio_d1);
	if (ret)
		goto fail_timer;

	ret = request_irqs(card);
	if (ret)
		goto fail_timer;

	ret = sysfs_create_group(&pdev->dev.kobj, &wiegand_attribute_group);
	if (ret)
		goto fail_irqs;

	ret = misc_register(&wiegand_misc);
	if (ret)
		goto fail_sysfs;

	dev_info(&pdev->dev,
		 "initialized: d0_gpio=%d d1_gpio=%d d0_irq=%d d1_irq=%d\n",
		 card->gpio_d0, card->gpio_d1, card->d0_irq, card->d1_irq);
	return 0;

fail_sysfs:
	sysfs_remove_group(&pdev->dev.kobj, &wiegand_attribute_group);
fail_irqs:
	free_irqs(card);
fail_timer:
	del_timer_sync(&card->wiegand_timer);
	gpio_free(card->gpio_d1);
fail_gpio_d0:
	gpio_free(card->gpio_d0);
fail_card:
	platform_set_drvdata(pdev, NULL);
	rf_card = NULL;
	kfree(card);
	return ret;
}

static int wiegand_remove(struct platform_device *pdev)
{
	struct wiegand_dev *card = platform_get_drvdata(pdev);

	misc_deregister(&wiegand_misc);
	sysfs_remove_group(&pdev->dev.kobj, &wiegand_attribute_group);
	free_irqs(card);
	del_timer_sync(&card->wiegand_timer);
	reset_device_state(card);
	gpio_free(card->gpio_d1);
	gpio_free(card->gpio_d0);
	platform_set_drvdata(pdev, NULL);
	rf_card = NULL;
	kfree(card);

	return 0;
}

static const struct of_device_id wiegand_of_match[] = {
	{ .compatible = "wiegand" },
	{ }
};
MODULE_DEVICE_TABLE(of, wiegand_of_match);

static struct platform_driver wiegand_driver = {
	.driver = {
		.name = "wiegand",
		.of_match_table = of_match_ptr(wiegand_of_match),
	},
	.probe = wiegand_probe,
	.remove = wiegand_remove,
};

module_platform_driver(wiegand_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("WG26/WG34 Wiegand receiver");
