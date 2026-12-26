/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 */

#ifndef __DRIVERS_INTERCONNECT_QCOM_BCM_VOTER_H__
#define __DRIVERS_INTERCONNECT_QCOM_BCM_VOTER_H__

#include <soc/qcom/cmd-db.h>
#include <soc/qcom/rpmh.h>
#include <soc/qcom/tcs.h>

#include "icc-rpmh.h"

struct bcm_voter;

/*
 * Called under the voter mutex. Hooks may sleep, but must not register or
 * unregister hooks. The ops must remain valid until unregister returns.
 */
struct bcm_voter_hook_ops {
	void (*adjust_sleep)(struct bcm_voter *voter, struct qcom_icc_bcm *bcm);
	bool (*use_sleep_cache)(struct bcm_voter *voter);
	int (*cache_sleep)(const struct device *dev, const struct tcs_cmd *cmd, u32 *n);
};

int bcm_voter_register_hooks(const struct bcm_voter_hook_ops *ops);
void bcm_voter_unregister_hooks(const struct bcm_voter_hook_ops *ops);

struct bcm_voter *of_bcm_voter_get(struct device *dev, const char *name);
void qcom_icc_bcm_voter_add(struct bcm_voter *voter, struct qcom_icc_bcm *bcm);
int qcom_icc_bcm_voter_commit(struct bcm_voter *voter);

#endif
