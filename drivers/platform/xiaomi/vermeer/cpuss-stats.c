// SPDX-License-Identifier: GPL-2.0-only
/*
 * Kalama v1 layout from MiCode 7fad87dc178d, qcom_cpuss_sleep_stats.c
 * and Vermeer vendor_boot cpuss-sleep-stats@17800054. Firmware owns
 * counter enables. Never reset them or change the sequencer configuration.
 */
#include <linux/cpu.h>
#include <linux/debugfs.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/module.h>
#include <linux/soc/qcom/vermeer.h>
#include <clocksource/arm_arch_timer.h>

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

static int cpuss_show(struct seq_file *s, void *unused)
{
	unsigned int i;

	for (i = 0; i <= CLUSTER_IDX; i++) {
		const struct cpuss_cfg *cfg = &configs[i];
		struct cpuss_sample v;

		cpuss_read(i, &v);
		seq_printf(s, "idx=%u cfg_rc=%d/%d cfg=%#x/%#x count=%llu/%llu/%llu/%llu ticks=%llu/%llu/%llu\n",
			   i, cfg->count_rc, cfg->residency_rc, cfg->counts, cfg->residency,
			   v.count[0], v.count[1], v.count[2], v.count[3],
			   v.ticks[0], v.ticks[1], v.ticks[2]);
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
	u64 total = 0;

	if (!seq_base)
		return;
	for (i = 0; i < CLUSTER_IDX; i++) {
		if (configs[i].count_rc || !(configs[i].counts & BIT(3)))
			continue;
		mask |= BIT(i);
		total += readq_relaxed(seq_base + 0x80d8 + i * 8);
	}
	cpuss_read(CLUSTER_IDX, &v);
	pr_info("K70CPUSS: seq=%u phase=%s counter=%llu cfg_rc=%d/%d cfg=%#x/%#x d1=%llu d2d=%llu d3=%llu d4=%llu d2_ticks=%llu d4_ticks=%llu cpu_mask=%#x c4_sum=%llu\n",
		seq, phase, arch_timer_read_counter(), cfg->count_rc, cfg->residency_rc,
		cfg->counts, cfg->residency, v.count[0], v.count[1], v.count[2],
		v.count[3], v.ticks[0], v.ticks[2], mask, total);
}

static int __init vermeer_cpuss_init(void)
{
	unsigned int i;

	if (!of_machine_is_compatible("xiaomi,vermeer") || num_possible_cpus() != CLUSTER_IDX)
		return 0;
	if (!qcom_scm_is_available()) {
		pr_info("K70CPUSS: SCM unavailable\n");
		return 0;
	}
	for (i = 0; i <= CLUSTER_IDX; i++) {
		struct cpuss_cfg *cfg = &configs[i];
		bool cluster = i == CLUSTER_IDX;
		phys_addr_t count = cluster ? 0x178a0098 : 0x17800054 + 0x10000 * i;
		phys_addr_t res = APSS_SEQ_BASE + (cluster ? 0xc030 : 0xc004 + 4 * i);

		cfg->count_rc = qcom_scm_io_readl(count, &cfg->counts);
		cfg->residency_rc = qcom_scm_io_readl(res, &cfg->residency);
	}
	seq_base = ioremap(APSS_SEQ_BASE, SZ_64K);
	if (!seq_base)
		return -ENOMEM;
	debugfs_create_file("vermeer_cpuss", 0400, NULL, NULL, &cpuss_fops);
	vermeer_cpuss_boundary("boot", 0);
	return 0;
}
late_initcall_sync(vermeer_cpuss_init);
