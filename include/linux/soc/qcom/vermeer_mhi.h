/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SOC_QCOM_VERMEER_MHI_H
#define _SOC_QCOM_VERMEER_MHI_H

#include <linux/mhi.h>

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_PCIE_QCOM_VERMEER_DRV) && defined(CONFIG_MHI_BUS)
/*
 * One zero-initialized snapshot per controller. Serialize with bus PM,
 * teardown and recovery. Only use in process context with RC0 acquired.
 * Freeze submissions before suspend. A failed resume requires recovery,
 * not another resume attempt. Discard the snapshot on controller teardown.
 */
struct vermeer_mhi_snapshot {
	struct mhi_controller *controller;
	enum mhi_state state;
	bool failed;
};

int vermeer_mhi_fast_suspend(struct mhi_controller *ctrl,
			     struct vermeer_mhi_snapshot *saved);
int vermeer_mhi_fast_resume(struct mhi_controller *ctrl,
			    struct vermeer_mhi_snapshot *saved);
#endif
#endif
