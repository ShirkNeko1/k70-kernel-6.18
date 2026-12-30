// SPDX-License-Identifier: GPL-2.0-only
/*
 * Kalama v1 layout from MiCode 7fad87dc178d, qcom_cpuss_sleep_stats.c
 * and Vermeer vendor_boot cpuss-sleep-stats@17800054. Firmware owns
 * counter enables. Never reset them or change the sequencer configuration.
 */
#include <linux/arm-smccc.h>
#include <linux/cpu.h>
#include <linux/interrupt.h>
#include <linux/debugfs.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/module.h>
#include <linux/soc/qcom/vermeer.h>
#include <clocksource/arm_arch_timer.h>

struct arm_smccc_args;
#include "../../../firmware/qcom/qcom_scm_trace.h"

#define APSS_SEQ_BASE 0x178c0000
#define CLUSTER_IDX 8

struct cpuss_cfg {
	u32 counts, residency;
	int count_rc, residency_rc;
};

static struct cpuss_cfg configs[CLUSTER_IDX + 1];
static void __iomem *seq_base;

struct cpuss_sample {
	u64 count[4], ticks[3];
};

/* Each count bank contains eight CPUs followed by the cluster.
 * D4 residency uses bit 2 in the cluster config, C4 uses bit 4.
 */
static void cpuss_read(unsigned int idx, struct cpuss_sample *sample)
{
	static const u32 banks[] = { 0xc040, 0xc090, 0xc0d0 };
	const struct cpuss_cfg *cfg = &configs[idx];
	void __iomem *row = seq_base + idx * 8;
	unsigned int i;

	*sample = (struct cpuss_sample){};
	for (i = 0; i < 4; i++)
		if (!cfg->count_rc && (cfg->counts & BIT(i)))
			sample->count[i] = readq_relaxed(row + 0x8000 + i * 0x48);
	for (i = 0; i < ARRAY_SIZE(banks); i++) {
		unsigned int bit = 2 * i;

		if (idx == CLUSTER_IDX) {
			if (i == 1)
				continue;
			bit = i;
		}
		if (!cfg->residency_rc && (cfg->residency & BIT(bit)))
			sample->ticks[i] = readq_relaxed(row + banks[i]);
	}
}

/*
 * The v1 counter bank is normal-world MMIO in MiCode. SCM is used for
 * config words only. On -EINVAL expose just the raw C4/D4 count words,
 * never substitute a made-up enable mask or touch protected config MMIO.
 * A stationary value with unknown config cannot prove zero entries.
 */
static bool cpuss_raw_count(unsigned int idx, u64 *value)
{
	if (configs[idx].count_rc != -EINVAL)
		return false;
	*value = readq_relaxed(seq_base + 0x80d8 + idx * 8);
	return *value != U64_MAX;
}

/* The SCM API folds firmware -2 (argument) and -3 (address) into
 * -EINVAL. Retain only the status of this task's synchronous SIP IO_READ
 * calls. Do not trace arguments or any returned register contents.
 */
struct cpuss_scm_status {
	int status;
	bool seen;
};

static struct cpuss_scm_status scm_status[CLUSTER_IDX + 1][2];
static struct cpuss_scm_status *scm_target;

static void cpuss_smc_done(void *task, int ret, u64 id, struct arm_smccc_res *res)
{
	if (task != current || in_interrupt() || ret ||
	    ARM_SMCCC_OWNER_NUM(id) != ARM_SMCCC_OWNER_SIP ||
	    ARM_SMCCC_FUNC_NUM(id) != 0x501 || !scm_target)
		return;
	scm_target->status = (s32)res->a0;
	scm_target->seen = true;
}

static int cpuss_show(struct seq_file *s, void *unused)
{
	unsigned int i;

	for (i = 0; i <= CLUSTER_IDX; i++) {
		const struct cpuss_cfg *cfg = &configs[i];
		struct cpuss_sample v;
		u64 raw;

		cpuss_read(i, &v);
		seq_printf(s, "idx=%u cfg_rc=%d/%d cfg=%#x/%#x count=%llu/%llu/%llu/%llu ticks=%llu/%llu/%llu\n",
			   i, cfg->count_rc, cfg->residency_rc, cfg->counts, cfg->residency,
			   v.count[0], v.count[1], v.count[2], v.count[3],
			   v.ticks[0], v.ticks[1], v.ticks[2]);
		seq_printf(s, "scm_idx=%u seen=%d/%d status=%d/%d\n", i,
			   scm_status[i][0].seen, scm_status[i][1].seen,
			   scm_status[i][0].status, scm_status[i][1].status);
		if (cpuss_raw_count(i, &raw))
			seq_printf(s, "raw_idx=%u %s=%llu enable=unknown\n",
				   i, i == CLUSTER_IDX ? "d4" : "c4", raw);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(cpuss);

void vermeer_cpuss_boundary(const char *phase, u32 seq)
{
	const struct cpuss_cfg *cfg = &configs[CLUSTER_IDX];
	struct cpuss_sample v;
	unsigned int i;
	u32 mask = 0;
	u64 total = 0, raw[CLUSTER_IDX + 1] = {};
	u32 raw_mask = 0;

	if (!seq_base)
		return;
	for (i = 0; i < CLUSTER_IDX; i++) {
		if (configs[i].count_rc || !(configs[i].counts & BIT(3)))
			continue;
		mask |= BIT(i);
		total += readq_relaxed(seq_base + 0x80d8 + i * 8);
	}
	cpuss_read(CLUSTER_IDX, &v);
	for (i = 0; i <= CLUSTER_IDX; i++) {
		if (cpuss_raw_count(i, &raw[i]))
			raw_mask |= BIT(i);
		else
			raw[i] = 0;
	}
	if (raw_mask)
		pr_info("K70CPUSSRaw: seq=%u phase=%s counter=%llu mask=%#x c4=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu d4=%llu\n",
			seq, phase, arch_timer_read_counter(), raw_mask, raw[0], raw[1],
			raw[2], raw[3], raw[4], raw[5], raw[6], raw[7], raw[8]);
	pr_info("K70CPUSS: seq=%u phase=%s counter=%llu cfg_rc=%d/%d cfg=%#x/%#x d1=%llu d2d=%llu d3=%llu d4=%llu d2_ticks=%llu d4_ticks=%llu cpu_mask=%#x c4_sum=%llu\n",
		seq, phase, arch_timer_read_counter(), cfg->count_rc, cfg->residency_rc,
		cfg->counts, cfg->residency, v.count[0], v.count[1], v.count[2],
		v.count[3], v.ticks[0], v.ticks[2], mask, total);
}

static int __init vermeer_cpuss_init(void)
{
	int trace_rc;
	unsigned int i;

	if (!of_machine_is_compatible("xiaomi,vermeer") ||
	    !of_machine_is_compatible("qcom,sm8550") || num_possible_cpus() != CLUSTER_IDX)
		return 0;
	if (!qcom_scm_is_available()) {
		pr_info("K70CPUSS: SCM unavailable\n");
		return 0;
	}
	trace_rc = register_trace_scm_smc_done(cpuss_smc_done, current);
	for (i = 0; i <= CLUSTER_IDX; i++) {
		struct cpuss_cfg *cfg = &configs[i];
		bool cluster = i == CLUSTER_IDX;
		phys_addr_t count = cluster ? 0x178a0098 : 0x17800054 + 0x10000 * i;
		phys_addr_t res = APSS_SEQ_BASE + (cluster ? 0xc030 : 0xc004 + 4 * i);

		scm_target = &scm_status[i][0];
		cfg->count_rc = qcom_scm_io_readl(count, &cfg->counts);
		scm_target = &scm_status[i][1];
		cfg->residency_rc = qcom_scm_io_readl(res, &cfg->residency);
	}
	scm_target = NULL;
	if (!trace_rc) {
		unregister_trace_scm_smc_done(cpuss_smc_done, current);
		tracepoint_synchronize_unregister();
	}
	pr_info("K70CPUSSSCM: trace_rc=%d cluster_seen=%d/%d status=%d/%d\n",
		trace_rc, scm_status[CLUSTER_IDX][0].seen, scm_status[CLUSTER_IDX][1].seen,
		scm_status[CLUSTER_IDX][0].status, scm_status[CLUSTER_IDX][1].status);
	seq_base = ioremap(APSS_SEQ_BASE, SZ_64K);
	if (!seq_base)
		return -ENOMEM;
	debugfs_create_file("vermeer_cpuss", 0400, NULL, NULL, &cpuss_fops);
	vermeer_cpuss_boundary("boot", 0);
	return 0;
}
late_initcall_sync(vermeer_cpuss_init);
