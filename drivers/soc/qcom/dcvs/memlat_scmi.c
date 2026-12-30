// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2020-2021, The Linux Foundation. All rights reserved.
 */

#include <linux/scmi_protocol.h>
#include <linux/scmi_memlat.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/init.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/platform_device.h>


static int scmi_memlat_probe(struct scmi_device *sdev)
{
	int ret;

	if (!sdev)
		return -ENODEV;

	ret = cpucp_memlat_init(sdev);
	if (!ret)
		dev_info(&sdev->dev, "CPUCP client ready\n");
	return ret;
}

static const struct scmi_device_id scmi_id_table[] = {
	{ .protocol_id = SCMI_PROTOCOL_MEMLAT, .name = "scmi_protocol_memlat" },
	{ },
};
MODULE_DEVICE_TABLE(scmi, scmi_id_table);

static struct scmi_driver scmi_memlat_drv = {
	.name		= "scmi-memlat-driver",
	.probe		= scmi_memlat_probe,
	.id_table	= scmi_id_table,
};
/* The built-in vendor protocols register at device_initcall. */
static int __init scmi_memlat_drv_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return -ENODEV;
	return scmi_register(&scmi_memlat_drv);
}
late_initcall(scmi_memlat_drv_init);

MODULE_SOFTDEP("pre: memlat_vendor");
MODULE_DESCRIPTION("ARM SCMI Memlat driver");
MODULE_LICENSE("GPL v2");
