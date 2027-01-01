// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vermeer CDSP sysmon RM protocol and QoS policy from Xiaomi Kalama 5.15
 * drivers/soc/qcom/cdsprm.c and qcom,msm-cdsp-rm (70 us, 20 ms).
 */
#include <clocksource/arm_arch_timer.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/math.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm_qos.h>
#include <linux/rpmsg.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define RM_RX		2
#define QOS_ENABLE	1
#define QOS_DISABLE	2
#define MAX_HOLD_MS	20
#define LATENCY_US	70

struct cdsprm_msg {
	__le32 feature;
	__le32 value;
	__le32 low;
	__le32 high;
	__le32 size;
};

struct cdsprm {
	struct pm_qos_request qos;
	struct delayed_work work;
	spinlock_t lock;
	u64 deadline;
	bool stopping;
};

static unsigned long cdsprm_delay(u64 now, u64 deadline, u32 rate)
{
	u64 ticks = deadline - now;

	if (deadline <= now || ticks >= (u64)rate * MAX_HOLD_MS / MSEC_PER_SEC)
		return 0;
	return DIV_ROUND_UP_ULL(ticks * HZ, rate);
}

static void cdsprm_update(struct work_struct *work)
{
	struct cdsprm *rm = container_of(to_delayed_work(work), struct cdsprm, work);
	unsigned long flags, delay;

	spin_lock_irqsave(&rm->lock, flags);
	if (rm->stopping) {
		spin_unlock_irqrestore(&rm->lock, flags);
		return;
	}
	delay = cdsprm_delay(arch_timer_read_counter(), rm->deadline, arch_timer_get_rate());
	if (delay)
		mod_delayed_work(system_wq, &rm->work, delay);
	spin_unlock_irqrestore(&rm->lock, flags);

	cpu_latency_qos_update_request(&rm->qos, delay ? LATENCY_US : PM_QOS_DEFAULT_VALUE);
}

static int cdsprm_rx(struct rpmsg_device *rpdev, void *data, int len, void *priv, u32 src)
{
	struct cdsprm *rm = dev_get_drvdata(&rpdev->dev);
	const struct cdsprm_msg *msg = data;
	unsigned long flags;
	u32 feature, value;

	if (!data || len < (int)sizeof(*msg))
		return -EINVAL;
	feature = le32_to_cpu(msg->feature);
	value = le32_to_cpu(msg->value);
	if (IS_ENABLED(CONFIG_XIAOMI_VERMEER_DEBUG))
		dev_info_ratelimited(&rpdev->dev, "K70CDSPRM: feature=%u value=%u\n",
				     feature, value);
	if (feature != RM_RX || !rm)
		return 0;
	if (value != QOS_ENABLE && value != QOS_DISABLE)
		return 0;

	/* GLINK calls us under recv_lock. Only the worker may change CPU QoS. */
	spin_lock_irqsave(&rm->lock, flags);
	if (!rm->stopping) {
		rm->deadline = value == QOS_ENABLE ?
			((u64)le32_to_cpu(msg->high) << 32) | le32_to_cpu(msg->low) : 0;
		mod_delayed_work(system_wq, &rm->work, 0);
	}
	spin_unlock_irqrestore(&rm->lock, flags);
	return 0;
}

static int cdsprm_probe(struct rpmsg_device *rpdev)
{
	struct cdsprm *rm;

	rm = devm_kzalloc(&rpdev->dev, sizeof(*rm), GFP_KERNEL);
	if (!rm)
		return -ENOMEM;
	spin_lock_init(&rm->lock);
	INIT_DELAYED_WORK(&rm->work, cdsprm_update);
	cpu_latency_qos_add_request(&rm->qos, PM_QOS_DEFAULT_VALUE);
	dev_set_drvdata(&rpdev->dev, rm);
	return 0;
}

static void cdsprm_remove(struct rpmsg_device *rpdev)
{
	struct cdsprm *rm = dev_get_drvdata(&rpdev->dev);
	unsigned long flags;

	spin_lock_irqsave(&rm->lock, flags);
	rm->stopping = true;
	spin_unlock_irqrestore(&rm->lock, flags);
	cancel_delayed_work_sync(&rm->work);
	cpu_latency_qos_remove_request(&rm->qos);
}

static const struct rpmsg_device_id cdsprm_ids[] = {
	{ .name = "cdsprmglink-apps-dsp" },
	{}
};

static struct rpmsg_driver cdsprm_driver = {
	.drv.name = "vermeer-cdsprm",
	.id_table = cdsprm_ids,
	.probe = cdsprm_probe,
	.callback = cdsprm_rx,
	.remove = cdsprm_remove,
};

static int __init cdsprm_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	return register_rpmsg_driver(&cdsprm_driver);
}
device_initcall(cdsprm_init);
