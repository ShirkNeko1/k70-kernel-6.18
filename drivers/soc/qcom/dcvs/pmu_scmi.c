// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 */

#include <linux/scmi_protocol.h>
#include <linux/scmi_pmu.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/init.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/platform_device.h>
#include <soc/qcom/pmu_lib.h>

static int scmi_pmu_probe(struct scmi_device *sdev)
{
	int ret;

	if (!sdev)
		return -ENODEV;

	ret = rimps_pmu_init(sdev);
	if (!ret)
		dev_info(&sdev->dev, "CPUCP client ready\n");
	return ret;
}

static const struct scmi_device_id scmi_id_table[] = {
	{ .protocol_id = SCMI_PMU_PROTOCOL, .name = "scmi_pmu_protocol" },
	{ },
};
MODULE_DEVICE_TABLE(scmi, scmi_id_table);

static struct scmi_driver scmi_pmu_drv = {
	.name		= "scmi-pmu-driver",
	.probe		= scmi_pmu_probe,
	.id_table	= scmi_id_table,
};
/* The built-in vendor protocols register at device_initcall. */
static int __init scmi_pmu_drv_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return -ENODEV;
	return scmi_register(&scmi_pmu_drv);
}
late_initcall(scmi_pmu_drv_init);

MODULE_SOFTDEP("pre: pmu_vendor");
MODULE_DESCRIPTION("ARM SCMI PMU driver");
MODULE_LICENSE("GPL v2");
