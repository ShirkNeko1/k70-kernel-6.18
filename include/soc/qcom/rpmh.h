/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2016-2018, The Linux Foundation. All rights reserved.
 */

#ifndef __SOC_QCOM_RPMH_H__
#define __SOC_QCOM_RPMH_H__

#include <soc/qcom/tcs.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

/* A clock unprepare rejected during system sleep can outlive queue thaw. */
enum vermeer_rpmh_retry_action {
	VERMEER_RETRY_SUBMIT,
	VERMEER_RETRY_CHECK,
	VERMEER_RETRY_RESUBMIT,
	VERMEER_RETRY_CANCEL,
};

struct vermeer_rpmh_retry {
	struct list_head pending;
	struct work_struct work;
	struct device *dev;
	u32 post_seq;
	bool stopped;
};

#if IS_ENABLED(CONFIG_XIAOMI_VERMEER) && IS_REACHABLE(CONFIG_QCOM_RPMH)
int devm_vermeer_rpmh_retry_init(struct device *dev, struct vermeer_rpmh_retry *retry,
				work_func_t fn);
bool vermeer_rpmh_defer_retry(struct vermeer_rpmh_retry *retry,
			      enum vermeer_rpmh_retry_action action);
int vermeer_rpmh_replace_batch(const struct device *dev, const struct tcs_cmd *wake,
			       const struct tcs_cmd *sleep, u32 *n, bool mc_floor);
#else
static inline int devm_vermeer_rpmh_retry_init(struct device *dev,
					       struct vermeer_rpmh_retry *retry, work_func_t fn)
{
	return -ENODEV;
}

static inline bool vermeer_rpmh_defer_retry(struct vermeer_rpmh_retry *retry,
					    enum vermeer_rpmh_retry_action action)
{
	return false;
}

static inline int vermeer_rpmh_replace_batch(const struct device *dev,
					     const struct tcs_cmd *wake,
					     const struct tcs_cmd *sleep, u32 *n, bool mc_floor)
{
	return -ENODEV;
}
#endif

#if IS_ENABLED(CONFIG_QCOM_RPMH)
int rpmh_write(const struct device *dev, enum rpmh_state state,
	       const struct tcs_cmd *cmd, u32 n);

int rpmh_write_async(const struct device *dev, enum rpmh_state state,
		     const struct tcs_cmd *cmd, u32 n);

int rpmh_write_batch(const struct device *dev, enum rpmh_state state,
		     const struct tcs_cmd *cmd, u32 *n);

#if IS_ENABLED(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
int vermeer_cache_mc_floor(const struct device *dev, const struct tcs_cmd *cmd, u32 *n);
#endif

void rpmh_invalidate(const struct device *dev);

#else

static inline int rpmh_write(const struct device *dev, enum rpmh_state state,
			     const struct tcs_cmd *cmd, u32 n)
{ return -ENODEV; }

static inline int rpmh_write_async(const struct device *dev,
				   enum rpmh_state state,
				   const struct tcs_cmd *cmd, u32 n)
{ return -ENODEV; }

static inline int rpmh_write_batch(const struct device *dev,
				   enum rpmh_state state,
				   const struct tcs_cmd *cmd, u32 *n)
{ return -ENODEV; }

static inline void rpmh_invalidate(const struct device *dev)
{
}

#endif /* CONFIG_QCOM_RPMH */

#endif /* __SOC_QCOM_RPMH_H__ */
