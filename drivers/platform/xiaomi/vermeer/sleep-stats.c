// SPDX-License-Identifier: GPL-2.0-only
/* Compare the firmware directory with ACK without changing the live reader. */
#include <linux/debugfs.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include <linux/soc/qcom/vermeer.h>
#include <clocksource/arm_arch_timer.h>

#define MSG_SIZE 0x400
#define RECORD_SIZE 0x20

static void show_records(struct seq_file *s, void __iomem *base, u32 off)
{
	unsigned int i;

	if (!IS_ALIGNED(off, 8) || off < 0x20 || off > MSG_SIZE - 3 * RECORD_SIZE) {
		seq_puts(s, "invalid soc offset\n");
		return;
	}
	for (i = 0; i < 3; i++) {
		void __iomem *p = base + off + i * RECORD_SIZE;
		u32 type = readl(p);

		/* Do not dump unrelated firmware data for an unknown layout. */
		if (type != 0x64736f61 && type != 0x64737863 &&
		    (type & 0xffffff) != 0x726464) {
			seq_printf(s, "unknown record at %#x\n", off + i * RECORD_SIZE);
			continue;
		}
		seq_printf(s, "off=%#x type=%#x count=%u entered=%llu exited=%llu accumulated=%llu\n",
			   off + i * RECORD_SIZE, type, readl(p + 4),
			   readq(p + 8), readq(p + 16), readq(p + 24));
	}
}

static void show_ddr(struct seq_file *s, void __iomem *base, u32 off)
{
	if (!IS_ALIGNED(off, 4) || off < 0x20 || off > MSG_SIZE - 8 ||
	    readl(base + off) != 0xa1157a75) {
		seq_printf(s, "ddr=%#x invalid offset or magic\n", off);
		return;
	}
	seq_printf(s, "ddr=%#x magic=ok modes=%u\n", off, readl(base + off + 4));
}

static int vermeer_sleep_show(struct seq_file *s, void *unused)
{
	void __iomem *base = s->private;
	u32 soc = readl(base + 4), ddr = readl(base + 0x1c);

	seq_printf(s, "counter=%llu soc=%#x ddr=%#x ack_soc=0x48 ack_ddr=0xb8\n",
		   arch_timer_read_counter(), soc, ddr);
	show_records(s, base, 0x48);
	if (soc != 0x48)
		show_records(s, base, soc);
	show_ddr(s, base, 0xb8);
	if (ddr != 0xb8)
		show_ddr(s, base, ddr);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(vermeer_sleep);

void vermeer_sleep_debugfs(struct dentry *root, void __iomem *base,
			   const struct resource *res)
{
	if (!IS_ERR_OR_NULL(root) && of_machine_is_compatible("xiaomi,vermeer") &&
	    res->start == 0xc3f0000 && resource_size(res) >= MSG_SIZE)
		debugfs_create_file("vermeer_sleep", 0400, root, base, &vermeer_sleep_fops);
}
