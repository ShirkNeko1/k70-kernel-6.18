/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_VERMEER_GPU_H
#define _LINUX_VERMEER_GPU_H

#include <linux/device.h>
#include <linux/of.h>
#include <linux/sizes.h>

#define VERMEER_GPU_RINGS 4
#define VERMEER_RECORD_SIZE (4192U * SZ_1K)
#define VERMEER_BANK_SIZE (VERMEER_GPU_RINGS * VERMEER_RECORD_SIZE)

struct vermeer_gpu_job {
	u32 addr;
	u32 value;
	u32 base;
	u32 size;
	u32 records;
};

struct io_pgtable_cfg;
struct iommu_domain;

static inline bool vermeer_gpu_secure_device(struct device *dev)
{
	return IS_ENABLED(CONFIG_XIAOMI_VERMEER) &&
	       IS_BUILTIN(CONFIG_ARM_SMMU) && IS_BUILTIN(CONFIG_ARM_SMMU_QCOM) &&
	       IS_BUILTIN(CONFIG_QCOM_SCM) && IS_BUILTIN(CONFIG_DMABUF_HEAPS_SYSTEM) &&
	       of_device_is_compatible(dev->of_node, "xiaomi,vermeer-gpu-secure") &&
	       of_machine_is_compatible("xiaomi,vermeer");
}

int vermeer_gpu_secure_init(struct device *dev, struct io_pgtable_cfg *cfg,
			    struct iommu_domain *domain, int cbndx);
#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_ARM_SMMU) && \
	defined(CONFIG_ARM_SMMU_QCOM) && defined(CONFIG_QCOM_SCM) && \
	defined(CONFIG_DMABUF_HEAPS_SYSTEM) && defined(CONFIG_DRM_MSM)
void vermeer_gpu_prepare(struct vermeer_gpu_job *job, unsigned int rings, size_t size);
void vermeer_gpu_records_stop(bool hung);
bool vermeer_gpu_records_faulted(void);
int vermeer_gpu_test_end(int result);
#else
static inline void vermeer_gpu_prepare(struct vermeer_gpu_job *job, unsigned int rings,
				       size_t size) {}
static inline void vermeer_gpu_records_stop(bool hung) {}
static inline bool vermeer_gpu_records_faulted(void) { return false; }
static inline int vermeer_gpu_test_end(int result) { return result; }
#endif
#endif
