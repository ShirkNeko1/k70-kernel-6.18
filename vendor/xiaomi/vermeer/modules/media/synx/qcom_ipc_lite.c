// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/rpmsg.h>
#include <linux/workqueue.h>
#include <dt-bindings/soc/qcom,ipcc.h>

#include "qcom_ipc_lite.h"

#define IPCLITE_GLINK_GUID      "ipcliteglink-apps-dsp"
#define IPCC_CLIENT_CDSP        6

static struct ipc_lite_channel channel_info;
static struct ipc_lite_client ipc_client;

int ipc_lite_register_client(IPCC_Client cb_func_ptr, void *priv)
{
	int err = 0;

	if (!cb_func_ptr)
		return -EINVAL;

	ipc_client.priv_data = priv;
	smp_store_release(&ipc_client.callback, cb_func_ptr);
	pr_info("client callback registered with ipc_lite\n");
	return err;
}
EXPORT_SYMBOL(ipc_lite_register_client);

int ipc_lite_msg_send(int32_t client_id, uint64_t data, int allow_wait)
{
	int err = 0;

	VERIFY(err, !IS_ERR_OR_NULL(channel_info.rpdev));
	if (err) {
		err = -ENODEV;
		goto bail;
	}

	if (allow_wait)
		err = rpmsg_send(channel_info.rpdev->ept,
				(void *)&data, sizeof(data));
	else
		err = rpmsg_trysend(channel_info.rpdev->ept,
				(void *)&data, sizeof(data));
bail:
	return err;
}
EXPORT_SYMBOL(ipc_lite_msg_send);

static int ipc_lite_rpmsg_callback(struct rpmsg_device *rpdev,
	void *data, int len, void *priv, u32 addr)
{
	IPCC_Client callback = smp_load_acquire(&ipc_client.callback);
	int err = 0;

	if (callback)
		err = callback(IPCC_CLIENT_CDSP,
				*((uint64_t *)data), ipc_client.priv_data);

	return err;
}

static int ipc_lite_rpmsg_probe(struct rpmsg_device *rpdev)
{
	int err = 0;

	VERIFY(err, !IS_ERR_OR_NULL(rpdev));
	if (err)
		return -ENODEV;

	channel_info.rpdev = rpdev;
	dev_info(&rpdev->dev, "rpmsg_probe for ipc_lite done\n");

	return err;
}

static void ipc_lite_rpmsg_remove(struct rpmsg_device *rpdev)
{
	int err = 0;

	VERIFY(err, !IS_ERR_OR_NULL(rpdev));
	if (err) {
		err = -ENODEV;
		return;
	}
	channel_info.rpdev = NULL;
}

static const struct rpmsg_device_id ipc_lite_rpmsg_id_table[] = {
	{ IPCLITE_GLINK_GUID },
	{ },
};

static struct rpmsg_driver ipc_lite_rpmsg_client = {
	.id_table = ipc_lite_rpmsg_id_table,
	.probe = ipc_lite_rpmsg_probe,
	.remove = ipc_lite_rpmsg_remove,
	.callback = ipc_lite_rpmsg_callback,
	.drv = {
		.name = "qcom,msm_ipclite_rpmsg",
	},
};

/*
 * CDSP can take a full GLINK handshake timeout during post-fs.
 * A normal work item stays outside the module loader's async barrier.
 */
static bool ipc_lite_registered;

static void ipc_lite_register_workfn(struct work_struct *work)
{
	int ret = register_rpmsg_driver(&ipc_lite_rpmsg_client);

	if (ret)
		pr_err("ipc_lite: RPMSG registration failed: %d\n", ret);
	else
		ipc_lite_registered = true;
}
static DECLARE_WORK(ipc_lite_register_work, ipc_lite_register_workfn);

static int __init ipc_lite_init(void)
{
	schedule_work(&ipc_lite_register_work);
	return 0;
}
module_init(ipc_lite_init);

static void __exit ipc_lite_exit(void)
{
	cancel_work_sync(&ipc_lite_register_work);
	if (ipc_lite_registered)
		unregister_rpmsg_driver(&ipc_lite_rpmsg_client);
}
module_exit(ipc_lite_exit);

MODULE_DESCRIPTION("Qualcomm IPC Lite RPMSG driver");
MODULE_LICENSE("GPL v2");
