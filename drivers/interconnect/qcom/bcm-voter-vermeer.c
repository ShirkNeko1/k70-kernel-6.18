// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020-2021, The Linux Foundation. All rights reserved.
 */

#include <linux/interconnect-provider.h>
#include <linux/module.h>
#include <linux/of.h>

#include "bcm-voter.h"

/* Boot-only: never change a cached BCM vote mid-transition. */
static bool vermeer_allow_mc0_idle;
module_param_named(vermeer_allow_mc0_idle, vermeer_allow_mc0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_mc0_idle,
		 "Allow an idle Vermeer MC0 sleep vote to reach zero");

static bool vermeer_allow_sh0_idle;
module_param_named(vermeer_allow_sh0_idle, vermeer_allow_sh0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_sh0_idle,
		 "Allow an idle Vermeer SH0 sleep vote to reach zero");

static bool vermeer_allow_cn0_idle;
module_param_named(vermeer_allow_cn0_idle, vermeer_allow_cn0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_cn0_idle,
		 "Allow an idle Vermeer CN0 sleep vote to reach zero");

static bool vermeer_allow_sn0_idle;
module_param_named(vermeer_allow_sn0_idle, vermeer_allow_sn0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_sn0_idle,
		 "Allow an idle Vermeer SN0 sleep vote only with MC0 floor");

/*
 * SM8550 has one MC0. Remember its voter across commits that only update
 * other BCMs. Other voters may commit concurrently under their own locks.
 */
static struct bcm_voter *mc_floor_voter;

static void vermeer_adjust_sleep(struct bcm_voter *voter, struct qcom_icc_bcm *bcm)
{
	const int sleep = QCOM_ICC_BUCKET_SLEEP;
	bool idle;

	if (bcm->enable_mask) {
		/* Preserve CN0's one-hot sleep request after ICC sync. */
		if (!vermeer_allow_cn0_idle && !strcmp(bcm->name, "CN0"))
			bcm->vote_y[sleep] = bcm->enable_mask;
		return;
	}

	idle = bcm->keepalive && !bcm->vote_x[sleep] && !bcm->vote_y[sleep];
	if (!strcmp(bcm->name, "MC0")) {
		/* A real DDR request must never be tagged as a synthetic floor. */
		bool floor = idle && !vermeer_allow_mc0_idle;

		WRITE_ONCE(mc_floor_voter, floor ? voter : NULL);
		if (floor)
			bcm->vote_y[sleep] = 1;
		return;
	}

	/* SN0 may idle only while the MC0 floor policy is enabled. */
	if (idle && ((!vermeer_allow_sh0_idle && !strcmp(bcm->name, "SH0")) ||
		     ((!vermeer_allow_sn0_idle || vermeer_allow_mc0_idle) &&
		      !strcmp(bcm->name, "SN0"))))
		bcm->vote_y[sleep] = 1;
}

static bool vermeer_use_sleep_cache(struct bcm_voter *voter)
{
	return READ_ONCE(mc_floor_voter) == voter;
}

static const struct bcm_voter_hook_ops vermeer_hooks = {
	.adjust_sleep = vermeer_adjust_sleep,
	.use_sleep_cache = vermeer_use_sleep_cache,
	.cache_sleep = vermeer_cache_mc_floor,
};

static int __init vermeer_bcm_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return -ENODEV;

	return bcm_voter_register_hooks(&vermeer_hooks);
}
core_initcall(vermeer_bcm_init);

static void __exit vermeer_bcm_exit(void)
{
	bcm_voter_unregister_hooks(&vermeer_hooks);
}
module_exit(vermeer_bcm_exit);

MODULE_DESCRIPTION("Xiaomi Vermeer BCM sleep vote floors");
MODULE_LICENSE("GPL");
