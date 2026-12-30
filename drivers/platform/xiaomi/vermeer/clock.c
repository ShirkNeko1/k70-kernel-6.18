// SPDX-License-Identifier: GPL-2.0-only
/* XO diagnostics for system suspend and s2idle. */
#include <linux/clk-snapshot.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/kernel.h>
#include <linux/soc/qcom/vermeer.h>
#include <linux/vermeer_diag.h>
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
#include <linux/io.h>
#include <linux/of_address.h>

/* SM8550 GCC voted branches. A local vote and CBCR_CLK_OFF are distinct. */
static void __iomem *pcie_gcc;
static struct {
	const char *name;
	u32 vote_reg, mask, branch_reg;
	u32 vote, branch;
	int err;
	char consumers[512];
} pcie_clks[] = {
	{ "gcc_pcie_0_aux_clk", 0x52008, BIT(3), 0x6b03c },
	{ "gcc_pcie_0_phy_rchng_clk", 0x52000, BIT(22), 0x6b054 },
};

static int __init vermeer_pcie_clk_init(void)
{
	struct device_node *np;
	struct resource res;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	np = of_find_compatible_node(NULL, NULL, "qcom,sm8550-gcc");
	if (!np)
		return 0;
	if (!of_address_to_resource(np, 0, &res) && resource_size(&res) >= 0x6b058)
		pcie_gcc = of_iomap(np, 0);
	of_node_put(np);
	if (!pcie_gcc)
		pr_warn("K70PCIeClk: GCC unavailable\n");
	return 0;
}
late_initcall(vermeer_pcie_clk_init);

static void pcie_clk_snapshot(bool entering)
{
	unsigned int i;

	if (!pcie_gcc)
		return;
	for (i = 0; i < ARRAY_SIZE(pcie_clks); i++) {
		typeof(*pcie_clks) *c = &pcie_clks[i];
		u32 vote = readl_relaxed(pcie_gcc + c->vote_reg);
		u32 branch = readl_relaxed(pcie_gcc + c->branch_reg);

		if (entering) {
			c->vote = vote;
			c->branch = branch;
			c->consumers[0] = 0;
			c->err = clk_snapshot_consumers(c->name, c->consumers,
							sizeof(c->consumers));
			continue;
		}
		pr_info("K70PCIeClk: %s vote=%d/%d off=%d/%d cbcr=%#x/%#x refs_ret=%d %s\n",
			c->name, !!(c->vote & c->mask), !!(vote & c->mask),
			!!(c->branch & BIT(31)), !!(branch & BIT(31)),
			c->branch, branch, c->err, c->consumers);
	}
}
#else
static inline void pcie_clk_snapshot(bool entering) {}
#endif

struct xo_summary {
	char *leaves;
	size_t size;
	size_t used;
	unsigned int prepared;
	unsigned int enabled;
};

static int xo_leaf(const struct clk_snapshot *s, void *data)
{
	struct xo_summary *summary = data;

	if (!s->depth) {
		summary->prepared = s->prepared;
		summary->enabled = s->enabled;
	}
	if (s->prepared && !s->children && s->depth <= 10)
		summary->used += scnprintf(summary->leaves + summary->used,
					    summary->size - summary->used,
					    "%s(%u/%u) ", s->name, s->prepared, s->enabled);
	return 0;
}

void vermeer_xo_summary(char *buf, size_t size)
{
	char leaves[448] = {};
	struct xo_summary summary = { .leaves = leaves, .size = sizeof(leaves) };
	int ret;

	ret = clk_snapshot_prepared("bi_tcxo", xo_leaf, &summary);
	if (ret) {
		scnprintf(buf, size, "bi_tcxo unavailable (%d)", ret);
		return;
	}
	scnprintf(buf, size, "bi_tcxo(%u/%u): %s", summary.prepared,
		  summary.enabled, summary.prepared ? leaves : "OFF");
}

/* The PM thread serializes entry/exit. Print only after leaving idle. */
static struct {
	char name[64];
	unsigned int prepared;
	bool held;
} xo_refs[64];
static unsigned int xo_count;
static bool xo_truncated;

static int xo_direct(const struct clk_snapshot *s, void *unused)
{
	if (s->prepared <= s->children)
		return 0;
	if (xo_count == ARRAY_SIZE(xo_refs))
		return -ENOSPC;

	strscpy(xo_refs[xo_count].name, s->name, sizeof(xo_refs[xo_count].name));
	xo_refs[xo_count].prepared = s->prepared - s->children;
	xo_refs[xo_count].held = s->boot_hold;
	xo_count++;
	return 0;
}

void vermeer_xo_s2idle(bool entering)
{
	unsigned int i;

	pcie_clk_snapshot(entering);
	if (entering) {
		xo_count = 0;
		xo_truncated = clk_snapshot_prepared("bi_tcxo", xo_direct, NULL) != 0;
		return;
	}

	pr_info("K70XO: refs=%u incomplete=%d\n", xo_count, xo_truncated);
	for (i = 0; i < xo_count; i++)
		pr_info("K70XO: %s direct=%u boot_hold=%d\n",
			xo_refs[i].name, xo_refs[i].prepared, xo_refs[i].held);
}
