# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src)
obj-y += qcom_rimps.o dcvs.o dcvs_icc.o dcvs_epss.o trace-dcvs.o
obj-y += qcom-pmu-lib.o pmu_scmi.o memlat.o memlat_scmi.o c1dcvs_scmi.o
obj-$(CONFIG_XIAOMI_VERMEER_BWMON) += bwmon.o
qcom-pmu-lib-y := pmu_lib.o
obj-$(CONFIG_QCOM_DCVS_FP) += dcvs_fp.o
