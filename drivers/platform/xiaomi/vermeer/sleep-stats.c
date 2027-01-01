// SPDX-License-Identifier: GPL-2.0-only
/* Compare the firmware directory with ACK without changing the live reader. */
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/soc/qcom/qcom_aoss.h>
#include <linux/soc/qcom/smem.h>
#include <linux/ioport.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include <linux/soc/qcom/vermeer.h>
#include <clocksource/arm_arch_timer.h>

#include "../../../misc/fastrpc_vermeer_compat.h"

#if defined(CONFIG_INET) && defined(CONFIG_TRACEPOINTS)
#include <trace/events/tcp.h>

/* Built-in tracepoint, independent of the lifetime of the stats device. */
static unsigned long tcp_until;
static u32 tcp_seq;
static atomic_t https_budget = ATOMIC_INIT(0);
static atomic_t tcp_budget = ATOMIC_INIT(0);

static void vermeer_tcp_rx(void *unused, struct sock *sk, const struct sk_buff *skb)
{
	const struct tcphdr *th = (const struct tcphdr *)skb->data;

	unsigned int port = ntohs(sk->sk_dport);

	if ((port != 8080 && port != 443) || !atomic_read(&tcp_budget) ||
	    !time_before(jiffies, READ_ONCE(tcp_until)) ||
	    skb_headlen(skb) < sizeof(*th) || th->doff < 5 || skb->len < th->doff * 4 ||
	    (port == 443 && atomic_dec_if_positive(&https_budget) < 0) ||
	    atomic_dec_if_positive(&tcp_budget) < 0)
		return;
	pr_info("K70TCP: uid=%u flags=%u payload=%u port=%u seq=%u boot_ms=%llu state=%u queued=%d\n",
		__kuid_val(sk_uid(sk)), skb->data[13], skb->len - th->doff * 4,
		port, READ_ONCE(tcp_seq), div_u64(ktime_get_boottime_ns(), NSEC_PER_MSEC),
		READ_ONCE(sk->sk_state), atomic_read(&sk->sk_rmem_alloc));
}

static int __init vermeer_tcp_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	return register_trace_tcp_probe(vermeer_tcp_rx, NULL);
}
late_initcall(vermeer_tcp_init);
#endif

#define MSG_BASE 0x0c3f0000U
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
	u32 modes, i;

	if (!IS_ALIGNED(off, 4) || off < 0x20 || off > MSG_SIZE - 8 ||
	    readl(base + off) != 0xa1157a75) {
		seq_printf(s, "ddr=%#x invalid offset or magic\n", off);
		return;
	}
	modes = readl(base + off + 4);
	seq_printf(s, "ddr=%#x magic=ok modes=%u\n", off, modes);
	/* MSG RAM only. Never trigger a QMP frequency sync from this file. */
	if (!IS_ALIGNED(off, 8) || modes > 20 || modes > (MSG_SIZE - off - 8) / 16) {
		seq_puts(s, "invalid ddr table extent\n");
		return;
	}
	for (i = 0; i < modes; i++) {
		void __iomem *entry = base + off + 8 + 16 * i;
		u32 name = readl(entry);

		/* Bits 15:8 distinguish LPM records from frequency bins. */
		if ((name & 0xff00) == 0x100) {
			/* Include zero-count bins to compare either side of ACK freqsync. */
			seq_printf(s, "ddr_mhz=%u cp=%u count=%u ticks=%llu\n",
				   name >> 16, name & 0x1f, readl(entry + 4),
				   readq(entry + 8));
			continue;
		}
		/* Stock skips type 2. Preserve raw words without assuming units. */
		if ((name & 0xff00) == 0x200) {
			seq_printf(s, "ddr_unknown index=%u type=0x2 name=%#x raw4=%#x raw8=%#llx\n",
				   i, name, readl(entry + 4), readq(entry + 8));
			continue;
		}
		if (name & 0xff00) {
			seq_printf(s, "ddr_unknown index=%u type=%#x\n", i,
				   (name >> 8) & 0xff);
			continue;
		}
		seq_printf(s, "ddr_lpm=%#x count=%u ticks=%llu\n",
			   name & 0xff, readl(entry + 4), readq(entry + 8));
	}
}

/* The firmware directory may repeat address bits already set in MSG_BASE.
 * Match the stock driver's OR before checking the mapped window.
 */
static u32 msg_offset(u32 entry)
{
	return (MSG_BASE | entry) - MSG_BASE;
}

static int vermeer_sleep_show(struct seq_file *s, void *unused)
{
	void __iomem *base = s->private;
	u32 raw_soc = readl(base + 4), raw_ddr = readl(base + 0x1c);
	u32 soc = msg_offset(raw_soc), ddr = msg_offset(raw_ddr);

	seq_printf(s, "counter=%llu soc=%#x ddr=%#x ack_soc=0x48 ack_ddr=0xb8\n",
		   arch_timer_read_counter(), soc, ddr);
	seq_printf(s, "raw_soc=%#x raw_ddr=%#x\n", raw_soc, raw_ddr);
	show_records(s, base, 0x48);
	if (soc != 0x48)
		show_records(s, base, soc);
	show_ddr(s, base, 0xb8);
	if (ddr != 0xb8)
		show_ddr(s, base, ddr);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(vermeer_sleep);

#define DRV_COUNT 20

struct vermeer_votes {
	void __iomem *base;
	struct qmp *qmp;
	struct mutex lock;
	u32 seq;
	bool pending, sync_due;
	s64 sleep_base;
	u64 next_sync;
	u32 records[3 * RECORD_SIZE / 4], rows[20][4];
	int saved_off;
	u32 saved_seq;
	u32 sync_seq, sync_modes, sync_names[20], sync_counts[20];
	u64 sync_ticks[20];
};

/* End of the variable-length DDR statistics table. */
static int vote_offset(void __iomem *base)
{
	u32 off = msg_offset(readl(base + 0x1c));
	u32 modes;

	if (off != 0xb8 || readl(base + off) != 0xa1157a75)
		return -EINVAL;
	modes = readl(base + off + 4);
	if (!modes || modes > 20)
		return -EINVAL;
	off += 8 + modes * 16;
	if (off > MSG_SIZE - DRV_COUNT * sizeof(u32))
		return -EINVAL;
	return off;
}

/* The ACK debugfs read and the PM notifier share the same AOP transaction.
 * A transport ACK alone says nothing about the freshness of MSG RAM.
 */
struct vermeer_ddr_row {
	u32 name, count;
	u64 ticks;
};

static int vermeer_read_ddr(struct vermeer_votes *v, struct vermeer_ddr_row *rows,
			    int off)
{
	unsigned int i, modes = (off - 0xc0) / 16;

	for (i = 0; i < modes; i++) {
		void __iomem *p = v->base + 0xc0 + i * 16;

		rows[i].name = readl(p);
		rows[i].count = readl(p + 4);
		rows[i].ticks = readq(p + 8);
	}
	return vote_offset(v->base) == off ? 0 : -EAGAIN;
}

/* These counters are independent of the DDR table. Compare them with
 * K70Boundary and K70AOSS(post_suspend) to catch a delayed publication.
 */
static void vermeer_synced_counts(struct vermeer_votes *v)
{
	void __iomem *p = v->base + 0x48;

	if (msg_offset(readl(v->base + 4)) != 0x48 ||
	    readl(p) != 0x64736f61 || readl(p + RECORD_SIZE) != 0x64737863 ||
	    (readl(p + 2 * RECORD_SIZE) & 0xffffff) != 0x726464)
		return;
	pr_info("K70AOPSync: seq=%u aosd=%u cxsd=%u ddr=%u\n", v->seq,
		readl(p + 4), readl(p + RECORD_SIZE + 4), readl(p + 2 * RECORD_SIZE + 4));
}

/* Called after devices and IRQs have resumed. Never block suspend entry,
 * request an extra wakeup or resubmit a failed mailbox request in a loop.
 */
void vermeer_freqsync(struct vermeer_votes *v, bool acquired)
{
	struct vermeer_ddr_row before[20], after[20];
	u64 now, start, freq = 0, lpm = 0;
	u32 counts = 0, durations = 0, empty = 0;
	u32 lpm_rows = 0, freq_rows = 0, decreased = 0, changed;
	u32 between = 0, backwards = 0;
	bool comparable;
	int i, off, ret, modes;

	if (!v || !v->sync_due)
		return;
	v->sync_due = false;
	/* Consume this cycle even if a debugfs reader owns the mailbox. */
	if (!acquired)
		return;
	now = ktime_get_boottime_ns();
	if (now < v->next_sync)
		return;
	guard(mutex)(&v->lock);
	off = vote_offset(v->base);
	if (off < 0) {
		ret = off;
		goto failed;
	}
	modes = (off - 0xc0) / 16;
	ret = vermeer_read_ddr(v, before, off);
	if (ret)
		goto failed;
	start = arch_timer_read_counter();
	ret = qmp_send(v->qmp, "{class: ddr, action: freqsync}");
	if (ret)
		goto failed;
	/* Kalama subsystem_sleep_stats waits 500 us after the mailbox ACK
	 * for the DDR rows to be published. PM_POST_SUSPEND can sleep.
	 */
	usleep_range(500, 650);
	if (vote_offset(v->base) != off) {
		ret = -EAGAIN;
		goto failed;
	}
	ret = vermeer_read_ddr(v, after, off);
	if (ret)
		goto failed;
	for (i = 0; i < modes; i++) {
		u32 type = (after[i].name >> 8) & 0xff;

		if (before[i].name != after[i].name) {
			ret = -EAGAIN;
			goto failed;
		}
		if (before[i].count != after[i].count)
			counts |= BIT(i);
		if (before[i].ticks != after[i].ticks)
			durations |= BIT(i);
		if (before[i].count > after[i].count || before[i].ticks > after[i].ticks)
			decreased |= BIT(i);
		if (type == 1 && after[i].name >> 16) {
			freq_rows |= BIT(i);
			freq += after[i].ticks;
			if (!after[i].count)
				empty |= BIT(i);
		} else if (!type) {
			lpm_rows |= BIT(i);
			lpm += after[i].ticks;
		}
	}
	for (i = 0; i < modes; i++)
		if (!(after[i].name & 0xff00))
			pr_info("K70DDRSyncLPM: seq=%u row=%d name=%#x count=%u/%u ticks=%llu/%llu\n",
				v->seq, i, after[i].name, before[i].count, after[i].count,
				before[i].ticks, after[i].ticks);
	/* Compare the previous published table with this pre-QMP snapshot.
	 * The sync itself can leave already published LPM rows unchanged.
	 */
	comparable = v->sync_modes == modes;
	for (i = 0; i < modes; i++) {
		if (v->sync_names[i] != before[i].name)
			comparable = false;
		if (v->sync_counts[i] != before[i].count || v->sync_ticks[i] != before[i].ticks)
			between |= BIT(i);
		if (v->sync_counts[i] > before[i].count || v->sync_ticks[i] > before[i].ticks)
			backwards |= BIT(i);
		v->sync_names[i] = after[i].name;
		v->sync_counts[i] = after[i].count;
		v->sync_ticks[i] = after[i].ticks;
	}
	if (comparable)
		pr_info("K70DDRBetween: prev=%u seq=%u lpm_changed=%#x freq_changed=%#x decreased=%#x\n",
			v->sync_seq, v->seq, between & lpm_rows, between & freq_rows, backwards);
	v->sync_seq = v->seq;
	v->sync_modes = modes;
	vermeer_synced_counts(v);
	changed = counts | durations;
	pr_info("K70DDRPublish: seq=%u lpm_changed=%#x freq_changed=%#x other_changed=%#x decreased=%#x\n",
		v->seq, changed & lpm_rows, changed & freq_rows,
		changed & ~(lpm_rows | freq_rows), decreased);
	v->next_sync = now + 30ULL * NSEC_PER_SEC;
	pr_info("K70DDRSync: seq=%u ret=0 modes=%d counts=%#x durations=%#x empty=%#x lpm=%llu freq=%llu start=%llu end=%llu\n",
		v->seq, modes, counts, durations, empty, lpm, freq, start,
		arch_timer_read_counter());
	return;
failed:
	v->next_sync = now + 300ULL * NSEC_PER_SEC;
	pr_info("K70DDRSync: seq=%u ret=%d\n", v->seq, ret);
}

static int read_votes(struct vermeer_votes *v, u32 *words, const char *phase)
{
	int off, ret, i;
	u32 prior[DRV_COUNT], changed = 0;

	/* Keep the response and snapshot together across concurrent readers. */
	guard(mutex)(&v->lock);
	off = vote_offset(v->base);
	if (off < 0)
		return off;
	/*
	 * KAILUA AOP.HO.5.0-00411 writes the 20 BCM words at DDR + 0x138
	 * regardless of the advertised row count. Only query the verified
	 * layout. A different row count could overlap the response buffer.
	 */
	if (off != 0xb8 + 0x138)
		return -EOPNOTSUPP;
	if (phase)
		for (i = 0; i < DRV_COUNT; i++)
			prior[i] = readl(v->base + off + i * sizeof(u32));
	ret = qmp_send(v->qmp, "{class: ddr, res: drvs_ddr_votes}");
	if (ret < 0)
		return ret;
	if (vote_offset(v->base) != off)
		return -EAGAIN;
	for (i = 0; i < DRV_COUNT; i++)
		words[i] = readl(v->base + off + i * sizeof(u32));

	if (phase) {
		for (i = 0; i < DRV_COUNT; i++)
			if (prior[i] != words[i])
				changed |= BIT(i);
		pr_info("K70VoteRefresh: seq=%u phase=%s changed=%#x drv2=%#x/%#x\n",
			v->seq, phase, changed, prior[2], words[2]);
	}
	return off;
}

static int vermeer_votes_show(struct seq_file *s, void *unused)
{
	u32 words[DRV_COUNT];
	int off = read_votes(s->private, words, NULL);
	int i;

	if (off < 0)
		return off;
	seq_printf(s, "counter=%llu offset=%#x slots=%u\n",
		   arch_timer_read_counter(), off, DRV_COUNT);
	for (i = 0; i < DRV_COUNT; i++) {
		u32 word = words[i];

		seq_printf(s, "drv=%d raw=0x%08x", i, word);
		if (word == 0xdeaddead || word == 0xffffdead)
			seq_puts(s, " sentinel\n");
		else
			seq_printf(s, " high14=%u low14=%u\n",
				   (word >> 14) & 0x3fff, word & 0x3fff);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(vermeer_votes);

/*
 * Kalama sys-pm-vx. Only use the fixed region if the AOP directory
 * publishes it. Never follow an arbitrary firmware pointer.
 */
#define VX_BASE 0x0c320000
#define VX_MODE 0x24aa
#define VX_CONFIG ((3U << 24) | 5000U)

struct vermeer_rbsc {
	void __iomem *base;
	struct qmp *qmp;
	struct mutex lock;
	u32 previous;
	bool armed;
};

static u32 rbsc_count(const u32 *row, unsigned int drv)
{
	return (row[3 + drv / 4] >> (8 * (drv % 4))) & 0xff;
}

static int rbsc_snapshot(struct vermeer_rbsc *mon, u32 *row)
{
	int i;

	/* Two header words, timestamp and six packed counter words. */
	for (i = 0; i < 9; i++)
		row[i] = readl(mon->base + i * 4);
	if (!mon->armed)
		return -ENODATA;
	if (row[0] != VX_MODE || row[1] != VX_CONFIG)
		return -EPROTO;
	/*
	 * KAILUA_E-1 writes the timestamp first. Unmapped slot 20 in
	 * the final word increments on every sample, even in idle.
	 */
	if (!row[2] || row[2] == mon->previous || rbsc_count(row, 20) != 3)
		return -EAGAIN;
	for (i = 0; i < 9; i++)
		if (row[i] != readl(mon->base + i * 4))
			return -EAGAIN;
	for (i = 0; i <= 20; i++)
		if (rbsc_count(row, i) > 3)
			return -EPROTO;
	return 0;
}

static int rbsc_start(void *data, u64 val)
{
	static const char msg[] =
		"{class: lpm_mon, type: rbsc, dur: 5000, flush: 3, log_once: 1}";
	struct vermeer_rbsc *mon = data;
	u32 row[9];
	int ret;

	BUILD_BUG_ON(sizeof(msg) > 64);
	if (val != 1)
		return -EINVAL;

	guard(mutex)(&mon->lock);
	ret = rbsc_snapshot(mon, row);
	/* Firmware clears its shared buffer on every request. */
	if (mon->armed ? ret != 0 : row[0] || row[1] || row[2])
		return -EBUSY;
	mon->previous = row[2];
	/* A transport timeout does not exclude late execution. */
	mon->armed = true;
	return qmp_send(mon->qmp, "%s", msg);
}
DEFINE_DEBUGFS_ATTRIBUTE(rbsc_start_fops, NULL, rbsc_start, "%llu\n");

static int rbsc_show(struct seq_file *s, void *unused)
{
	/* One representative per readiness bit, excluding unmapped slots. */
	static const char * const names[] = {
		[2] = "hlos", [4] = "secproc", [5] = "audio", [6] = "aop",
		[7] = "debug", [8] = "gpu", [9] = "display", [10] = "cdsp",
		[11] = "time", [13] = "mdm", [15] = "wlan_rf", [16] = "wlan_bb",
		[17] = "cam_ife",
	};
	struct vermeer_rbsc *mon = s->private;
	u32 row[9];
	unsigned int i;
	int ret;

	guard(mutex)(&mon->lock);
	ret = rbsc_snapshot(mon, row);
	if (ret)
		return ret;

	seq_printf(s, "timestamp=%#x samples=3 interval_ms=5000\n", row[2]);
	for (i = 0; i < ARRAY_SIZE(names); i++)
		if (names[i])
			seq_printf(s, "%s=%u\n", names[i], rbsc_count(row, i));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(rbsc);

static void rbsc_debugfs(struct device *dev, struct dentry *root, struct qmp *qmp)
{
	struct resource res = DEFINE_RES_MEM(VX_BASE, 0x400);
	struct vermeer_rbsc *mon;

	mon = devm_kzalloc(dev, sizeof(*mon), GFP_KERNEL);
	if (!mon)
		return;
	mon->base = devm_ioremap_resource(dev, &res);
	if (IS_ERR(mon->base))
		return;
	mon->qmp = qmp;
	mutex_init(&mon->lock);
	debugfs_create_file("aoss_blockers", 0400, root, mon, &rbsc_fops);
	debugfs_create_file("aoss_sample", 0200, root, mon, &rbsc_start_fops);
}

/* DPM serializes the two callbacks per device, including suspend unwind. */
void vermeer_snapshot_votes(struct vermeer_votes *v, bool resume)
{
	const char *phase = resume ? "early" : "late";
	u32 words[DRV_COUNT];
	u64 start, end;
	char raw[DRV_COUNT * 8 + 1];
	int off, i;

	if (resume && !v->pending)
		return;
	if (!resume) {
		v->seq++;
		v->sync_due = false;
		v->sleep_base = ktime_mono_to_any(0, TK_OFFS_BOOT);
	} else {
		s64 slept = ktime_mono_to_any(0, TK_OFFS_BOOT);

		/* Skip early aborts, including time spent awake in callbacks. */
		v->sync_due = slept - v->sleep_base >= NSEC_PER_SEC;
	}
	v->pending = !resume;
#if defined(CONFIG_INET) && defined(CONFIG_TRACEPOINTS)
	/* jiffies excludes suspended time. Bound both the window and log volume. */
	WRITE_ONCE(tcp_seq, v->seq);
	atomic_set(&https_budget, resume ? 4 : 0);
	WRITE_ONCE(tcp_until, jiffies + HZ);
	atomic_set(&tcp_budget, resume ? 8 : 0);
#endif
	/* Don't ring the AOP mailbox on the way into DDR collapse. */
	if (!resume) {
		pr_info("K70DRV: seq=%u phase=late passive=1\n", v->seq);
		return;
	}
	start = arch_timer_read_counter();
	off = read_votes(v, words, phase);
	end = arch_timer_read_counter();
	if (off < 0) {
		/* A different vote layout need not invalidate the DDR rows. */
		if (off != -EOPNOTSUPP)
			v->sync_due = false;
		pr_info("K70DRV: seq=%u phase=%s counter=%llu ticks=%llu err=%d\n",
			v->seq, phase, end, end - start, off);
		return;
	}
	/* A single line keeps all slots together even on a failed suspend. */
	for (i = 0; i < DRV_COUNT; i++)
		snprintf(raw + i * 8, 9, "%08x", words[i]);
	pr_info("K70DRV: seq=%u phase=%s counter=%llu ticks=%llu off=%#x words=%s\n",
		v->seq, phase, end, end - start, off, raw);
}

struct vermeer_votes *
vermeer_sleep_debugfs(struct device *dev, struct dentry *root, void __iomem *base,
		      const struct resource *res, struct qmp *qmp)
{
	struct vermeer_votes *v;

	if (!of_machine_is_compatible("xiaomi,vermeer") ||
	    res->start != MSG_BASE || resource_size(res) < MSG_SIZE)
		return NULL;
	if (!IS_ERR_OR_NULL(root))
		debugfs_create_file("vermeer_sleep", 0400, root, base, &vermeer_sleep_fops);
	if (IS_ERR_OR_NULL(qmp))
		return NULL;
	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return NULL;
	v->base = base;
	v->qmp = qmp;
	mutex_init(&v->lock);
	if (!IS_ERR_OR_NULL(root))
		debugfs_create_file("drvs_ddr_votes", 0400, root, v, &vermeer_votes_fops);
	if (!IS_ERR_OR_NULL(root) && readl(base + 0x24) == VX_BASE)
		rbsc_debugfs(dev, root, qmp);
	return v;
}

/* Compare raw firmware words, including timestamps and non-frequency rows.
 * These reads are not an atomic firmware snapshot. Check the directory again.
 */
static void vermeer_changes(struct vermeer_votes *v, const char *phase, int off,
			    unsigned int modes)
{
	bool late = !strcmp(phase, "late");
	bool pair = !late && v->saved_off == off && v->saved_seq == v->seq;
	u32 records = 0, rows = 0, i, j;
	u32 advanced = 0, reset = 0;
	bool layout = true;

	for (i = 0; i < ARRAY_SIZE(v->records); i++) {
		u32 val = readl(v->base + 0x48 + i * 4);

		if (i % 8 == 0) {
			/* Kalama AOSD, CXSD, DDR, each with a 32-bit entry count. */
			static const u32 types[] = { 0x64736f61, 0x64737863, 0x726464 };

			if ((i == 16 ? val & 0xffffff : val) != types[i / 8])
				layout = false;
		}
		if (pair && v->records[i] != val) {
			records |= BIT(i);
			if (i % 8 == 1) {
				if (val > v->records[i])
					advanced |= BIT(i / 8);
				else
					reset |= BIT(i / 8);
			}
		}
		if (late)
			v->records[i] = val;
	}
	for (i = 0; i < modes; i++) {
		for (j = 0; j < 4; j++) {
			u32 val = readl(v->base + 0xc0 + 16 * i + 4 * j);

			if (pair && v->rows[i][j] != val)
				rows |= BIT(i);
			if (late)
				v->rows[i][j] = val;
		}
	}
	if (vote_offset(v->base) != off || msg_offset(readl(v->base + 4)) != 0x48) {
		v->saved_off = 0;
		return;
	}
	if (!late)
		pr_info("K70AOP: seq=%u valid=%d count_up=%#x reset_or_wrap=%#x ddr_changed=%#x\n",
			v->seq, pair && layout && !(records & (BIT(0) | BIT(8) | BIT(16))),
			advanced, reset, rows);
	v->saved_off = late && layout ? off : 0;
	v->saved_seq = v->seq + late;
	pr_info("K70AOSSDelta: phase=%s seq=%u paired=%d records=%#x rows=%#x off=%#x tick=%llu\n",
		phase, v->saved_seq, pair, records, rows, off, arch_timer_read_counter());
}

/* MiCode 5.15 sysmon_subsystem_stats.c, CDSP host 5, SMEM 634 feature 2. */
#if IS_BUILTIN(CONFIG_QCOM_SMEM)
struct cdsp_event {
	u32 khz, ab_lo, ab_hi, ib_lo, ib_hi, latency;
};

static int cdsp_read_event(const u32 *data, size_t size, struct cdsp_event *event)
{
	while (size >= sizeof(*data)) {
		u32 header = READ_ONCE(*data);
		size_t len = (header >> 16) & 0xfff;

		if (len < sizeof(*data) || len > size || len % sizeof(*data))
			return -EINVAL;
		if (header >> 28 == 2) {
			if (len < sizeof(*data) + sizeof(*event))
				return -EINVAL;
			memcpy(event, data + 1, sizeof(*event));
			return READ_ONCE(*data) == header ? 0 : -EAGAIN;
		}
		size -= len;
		data += len / sizeof(*data);
	}
	return -ENOENT;
}

/* Passive snapshots only. No DSP RPC or clock requests at either boundary. */
static void cdsp_boundary(const char *phase, u32 seq)
{
	struct cdsp_event event = {};
	struct {
		u32 version, latency, stamp;
		struct { u32 pd, active; } clients[5];
	} pm;
	struct {
		u32 type, count;
		u64 entered, exited, ticks;
	} sleep;
	size_t size;
	void *p;
	int ret;

#ifdef CONFIG_XIAOMI_VERMEER_ADSPRPC_COMPAT
	vermeer_adsprpc_snapshot(phase, seq);
#endif
	p = qcom_smem_get(5, 607, &size);
	if (!IS_ERR_OR_NULL(p) && size >= sizeof(sleep)) {
		memcpy(&sleep, p, sizeof(sleep));
		pr_info("K70CDSPSleep: seq=%u phase=%s count=%u entered=%llu exited=%llu ticks=%llu now=%llu\n",
			seq, phase, sleep.count, sleep.entered, sleep.exited, sleep.ticks,
			arch_timer_read_counter());
	}

	p = qcom_smem_get(5, 634, &size);
	ret = IS_ERR_OR_NULL(p) ? -ENODATA : cdsp_read_event(p, size, &event);
	if (ret)
		pr_info("K70CDSPVote: seq=%u phase=%s err=%d\n", seq, phase, ret);
	else
		pr_info("K70CDSPVote: seq=%u phase=%s khz=%u ab=%llu ib=%llu latency_raw=%u\n",
			seq, phase, event.khz, ((u64)event.ab_hi << 32) | event.ab_lo,
			((u64)event.ib_hi << 32) | event.ib_lo, event.latency);

	p = qcom_smem_get(5, 624, &size);
	if (IS_ERR_OR_NULL(p) || size < sizeof(pm))
		return;
	memcpy(&pm, p, sizeof(pm));
	pr_info("K70CDSPPM: seq=%u phase=%s version=%u stamp=%u latency_raw=%u active=%u/%u/%u/%u/%u\n",
		seq, phase, pm.version, pm.stamp, pm.latency, pm.clients[0].active,
		pm.clients[1].active, pm.clients[2].active, pm.clients[3].active,
		pm.clients[4].active);
}
#endif

/* Observe the validated firmware table before QMP. Never force freqsync here. */
void vermeer_ddr_boundary(struct vermeer_votes *v, const char *phase)
{
	u32 soc, ddr, modes, i, freq_count = 0, lpm_count = 0;
	u64 freq_ticks = 0, lpm_ticks = 0;
	int off;

	if (!v)
		return;
	guard(mutex)(&v->lock);
	vermeer_cpuss_boundary(phase, v->seq + !strcmp(phase, "late"));
#if IS_BUILTIN(CONFIG_QCOM_SMEM)
	cdsp_boundary(phase, v->seq + !strcmp(phase, "late"));
#endif
	soc = msg_offset(readl(v->base + 4));
	ddr = msg_offset(readl(v->base + 0x1c));
	off = vote_offset(v->base);
	if (soc != 0x48 || ddr != 0xb8 || off < 0) {
		pr_info("K70DDRTable: phase=%s soc=%#x ddr=%#x invalid\n", phase, soc, ddr);
		return;
	}
	modes = (off - ddr - 8) / 16;
	vermeer_changes(v, phase, off, modes);
	for (i = 0; i < modes; i++) {
		void __iomem *p = v->base + ddr + 8 + i * 16;
		u32 name = readl(p);

		if (!(name & 0xff00)) {
			u32 count = readl(p + 4);
			u64 ticks = readq(p + 8);

			lpm_count += count;
			lpm_ticks += ticks;
			pr_info("K70LPMEdge: phase=%s seq=%u row=%u name=%#x count=%u ticks=%llu\n",
				phase, v->saved_seq, i, name, count, ticks);
		} else if ((name & 0xff00) == 0x100) {
			freq_count += readl(p + 4);
			freq_ticks += readq(p + 8);
		}
	}
	pr_info("K70DDRTable: phase=%s soc=%#x ddr=%#x modes=%u stable=%d lpm=%u/%llu freq=%u/%llu counter=%llu\n",
		phase, soc, ddr, modes, vote_offset(v->base) == off &&
		msg_offset(readl(v->base + 4)) == soc, lpm_count, lpm_ticks,
		freq_count, freq_ticks, arch_timer_read_counter());
}
