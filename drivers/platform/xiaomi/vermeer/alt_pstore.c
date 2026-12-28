// SPDX-License-Identifier: GPL-2.0-only
/*
 * Vermeer ramoops, PM progress and rotating panic logs.
 *
 * Inspired by Ynkcc/kpm_alt_pstore: before panic() stops the secondary CPUs,
 * copy the kernel log ring buffer into a static buffer and persist it to one
 * of up to 10 rotating slots, /data/unencrypted/kmsg_panic_1.txt through
 * /data/unencrypted/kmsg_panic_10.txt (or the same names under /metadata
 * when /data is not available). The /data slots live under /data/unencrypted
 * because the device SELinux policy does not allow creating regular files in
 * the /data root (system_data_root_file). At mount time the mounting task
 * picks the next slot: an existing empty placeholder first, then the lowest
 * missing slot, then the slot with the oldest modification time, so at most
 * 10 panic logs are kept across reboots.
 * Blocking filesystem I/O needs working interrupts, so direct file I/O only runs
 * when vpanic() was entered from plain task context and temporarily restores
 * the IRQs and preemption that panic disabled.
 */
#include <linux/atomic.h>
#include <linux/crc32.h>
#include <linux/cred.h>
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/io.h>
#include <linux/irqflags.h>
#include <linux/kernel.h>
#include <linux/kmsg_dump.h>
#include <linux/moduleparam.h>
#include <linux/namei.h>
#include <linux/of_reserved_mem.h>
#include <linux/path.h>
#include <linux/pid.h>
#include <linux/platform_device.h>
#include <linux/preempt.h>
#include <linux/printk.h>
#include <linux/pstore_ram.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/stat.h>
#include <linux/string.h>
#include <linux/suspend.h>
#include <linux/time64.h>
#include <linux/types.h>
#include <linux/vermeer_alt_pstore.h>

#define VERMEER_ALT_PSTORE_BUF_SIZE	(256 * 1024)
#define VERMEER_ALT_PSTORE_MAX_LOGS	10
#define VERMEER_ALT_PSTORE_FILE_FMT	"kmsg_panic_%d.txt"
#define VERMEER_ALT_PSTORE_PATH_LEN	64

struct vermeer_alt_pstore_target {
	const char *mount;
	const char *dir;
	char path[VERMEER_ALT_PSTORE_PATH_LEN];
	struct file *file;
	const struct cred *cred;
};

static struct vermeer_alt_pstore_target alt_pstore_targets[] = {
	{ .mount = "/data", .dir = "/data/unencrypted",
	  .path = "/data/unencrypted/kmsg_panic_1.txt" },
	{ .mount = "/metadata", .dir = "/metadata",
	  .path = "/metadata/kmsg_panic_1.txt" },
};

/* Keep the panic path free of large allocations. */
static char alt_pstore_buf[VERMEER_ALT_PSTORE_BUF_SIZE];
static atomic_t alt_pstore_dumping = ATOMIC_INIT(0);

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(VERMEER_KIWI_MODE1)
#define VERMEER_PM_CHECK
#define PM_COOKIE 0x564d3201U
struct vermeer_pm_check {
	u32 cookie;
	u32 cookie_inv;
	u32 phase_inv;
	u32 confirmed;
};
#endif

/* Last 256 KiB, disjoint from ramoops. Publish magic after payload. */
#define VERMEER_PM_TAG 0x564d0100U
#define VERMEER_DUMP_MAGIC 0x564b0101U
struct vermeer_retained {
	u32 phase;
	u32 magic;
	u32 len;
	u32 crc;
	union {
		u8 data[SZ_256K - 4 * sizeof(u32)];
#ifdef VERMEER_PM_CHECK
		struct {
			u8 payload[SZ_256K - 4 * sizeof(u32) -
				   sizeof(struct vermeer_pm_check)];
			struct vermeer_pm_check check;
		};
#endif
	};
};

static_assert(sizeof(struct vermeer_retained) == SZ_256K);
static struct vermeer_retained __iomem *retained;
static atomic_t recovering = ATOMIC_INIT(0);

/* Remain readable after early boot messages rotate out of the printk ring. */
static unsigned int previous_pm_phase;
module_param(previous_pm_phase, uint, 0400);

#ifdef VERMEER_PM_CHECK
/* An older kernel may have filled the entire panic payload. */
static struct vermeer_pm_check old_tail;
static unsigned int previous_pm_raw;
static unsigned int previous_pm_confirmed;
static bool pm_readback_failed;
static char *previous_pm_state = "unmapped";
module_param(previous_pm_raw, uint, 0400);
module_param(previous_pm_confirmed, uint, 0400);
module_param(pm_readback_failed, bool, 0400);
module_param(previous_pm_state, charp, 0400);

static char *vermeer_pm_validate(u32 phase, const struct vermeer_pm_check *c)
{
	if (!phase && !c->cookie && !c->cookie_inv && !c->phase_inv &&
	    !c->confirmed)
		return "markers-zero";
	if (c->cookie != PM_COOKIE || c->cookie_inv != ~PM_COOKIE)
		return "legacy-or-bad-cookie";
	if (c->phase_inv != ~phase)
		return "phase-mismatch";
	if ((phase & ~0xffU) != VERMEER_PM_TAG ||
	    (phase & 0xff) < VERMEER_PM_BOOT || (phase & 0xff) > VERMEER_PM_POST)
		return "bad-phase";
	return c->confirmed == phase ? "valid" : "unconfirmed";
}
#endif

static void alt_pstore_backup(const char *buf, size_t len)
{
	struct vermeer_retained __iomem *r = READ_ONCE(retained);
#ifdef VERMEER_PM_CHECK
	const size_t capacity = sizeof(r->payload);
#else
	const size_t capacity = sizeof(r->data);
#endif

	if (!r)
		return;
	if (len > capacity) {
		buf += len - capacity;
		len = capacity;
	}
	writel(0, &r->magic);
	memcpy_toio(r->data, buf, len);
	writel(len, &r->len);
	writel(crc32_le(0, buf, len), &r->crc);
	writel(VERMEER_DUMP_MAGIC, &r->magic);
}

/* Called with the mount task's credentials before publishing the slot.
 * Never wait for this reader from panic context.
 */
static bool alt_pstore_recover(struct file *file)
{
	struct vermeer_retained __iomem *r = retained;
	loff_t pos = 0;
	char *buf;
	u32 len;
	bool saved = false;

	if (!r || readl(&r->magic) != VERMEER_DUMP_MAGIC ||
	    atomic_cmpxchg(&recovering, 0, 1))
		return false;

	len = readl(&r->len);
	if (!len || len > sizeof(r->data))
		goto out;
	buf = kvmalloc(len, GFP_KERNEL);
	if (!buf)
		goto out;
	memcpy_fromio(buf, r->data, len);
#ifdef VERMEER_PM_CHECK
	if (len > sizeof(r->payload))
		memcpy(buf + sizeof(r->payload), &old_tail,
		       len - sizeof(r->payload));
#endif
	if (crc32_le(0, buf, len) != readl(&r->crc) ||
	    atomic_read(&alt_pstore_dumping))
		goto free;
	if (kernel_write(file, buf, len, &pos) != len ||
	    (i_size_read(file_inode(file)) > len &&
	     vfs_truncate(&file->f_path, len)) || vfs_fsync(file, 0))
		goto free;
	if (!atomic_read(&alt_pstore_dumping))
		writel(0, &r->magic);
	saved = true;
free:
	kvfree(buf);
out:
	atomic_set(&recovering, 0);
	return saved;
}

static void alt_pstore_slot_path(const struct vermeer_alt_pstore_target *t,
				 int slot, char *buf, size_t size)
{
	snprintf(buf, size, "%s/" VERMEER_ALT_PSTORE_FILE_FMT, t->dir,
		 slot);
}

/*
 * Pick the slot to arm for this boot. Reuse an existing empty placeholder
 * first, then the lowest free slot, and once all 10 slots hold dumps recycle
 * the one with the oldest modification time.
 */
static int alt_pstore_pick_slot(const struct vermeer_alt_pstore_target *t)
{
	char slot_path[VERMEER_ALT_PSTORE_PATH_LEN];
	struct timespec64 oldest = { };
	struct kstat st;
	struct path path;
	bool have_empty = false, have_oldest = false;
	int empty_slot = 0, free_slot = 0, oldest_slot = 0;
	int slot, ret;

	for (slot = 1; slot <= VERMEER_ALT_PSTORE_MAX_LOGS; slot++) {
		alt_pstore_slot_path(t, slot, slot_path, sizeof(slot_path));
		ret = kern_path(slot_path, 0, &path);
		if (ret == -ENOENT) {
			if (!free_slot)
				free_slot = slot;
			continue;
		}
		if (ret)
			continue;
		ret = vfs_getattr(&path, &st, STATX_BASIC_STATS,
				  AT_STATX_SYNC_AS_STAT);
		path_put(&path);
		if (ret)
			continue;
		if (!st.size) {
			if (!have_empty) {
				have_empty = true;
				empty_slot = slot;
			}
			continue;
		}
		if (!have_oldest ||
		    timespec64_compare(&st.mtime, &oldest) < 0) {
			oldest = st.mtime;
			oldest_slot = slot;
			have_oldest = true;
		}
	}

	if (have_empty)
		return empty_slot;
	if (free_slot)
		return free_slot;
	if (have_oldest)
		return oldest_slot;
	return 1;
}

/*
 * Called after a writable F2FS /data or /metadata mount, regardless of which
 * task performed it (/metadata is mounted by PID 1, while /data is mounted by
 * vold on this platform). Opening the slot file here, with the credentials
 * that mounted the filesystem, keeps the panic path independent of path
 * lookup and of whichever task panics. Save the credentials even when the
 * open fails, so the panic path can retry through PID 1's root after the
 * target directory exists.
 */
void vermeer_alt_pstore_mount(const char *mount)
{
	struct vermeer_alt_pstore_target *t;
	struct file *file;
	const struct cred *cred;
	bool restored = false;
	int slot, i;

	for (i = 0; i < ARRAY_SIZE(alt_pstore_targets); i++) {
		t = &alt_pstore_targets[i];
		if (strcmp(t->mount, mount))
			continue;
		if (smp_load_acquire(&t->file))
			return;

		if (!READ_ONCE(t->cred)) {
			cred = get_current_cred();
			WRITE_ONCE(t->cred, cred);
		}

pick_slot:
		slot = alt_pstore_pick_slot(t);
		alt_pstore_slot_path(t, slot, t->path, sizeof(t->path));
		file = filp_open(t->path, O_WRONLY | O_CREAT | O_NOFOLLOW,
				 0644);
		if (IS_ERR(file)) {
			pr_warn("Vermeer alt_pstore: cannot arm %s: %pe\n",
				t->path, file);
			return;
		}
		if (!restored && alt_pstore_recover(file)) {
			pr_info("Vermeer alt_pstore: recovered %s\n", t->path);
			filp_close(file, NULL);
			restored = true;
			goto pick_slot;
		}
		/* Publish the credentials before the file handle. */
		smp_store_release(&t->file, file);
		pr_info("Vermeer alt_pstore: armed %s\n", t->path);
		return;
	}
}

static int alt_pstore_write_target(struct vermeer_alt_pstore_target *t,
				   const char *buf, size_t len)
{
	struct file *file = smp_load_acquire(&t->file);
	const struct cred *cred = READ_ONCE(t->cred);
	const struct cred *old;
	struct task_struct *init1 = NULL;
	struct path root = { };
	bool on_demand = false;
	loff_t pos = 0;
	ssize_t written;
	int ret;

	if (file && d_unlinked(file->f_path.dentry))
		file = NULL;

	if (!file) {
		/*
		 * Fallback: resolve through PID 1's root using the saved mount
		 * credentials (vold for /data, init for /metadata), or PID 1's
		 * credentials for an early mount that had none saved.
		 */
		rcu_read_lock();
		init1 = pid_task(find_vpid(1), PIDTYPE_PID);
		if (init1)
			get_task_struct(init1);
		rcu_read_unlock();
		if (!init1)
			return -ENOENT;

		if (cred)
			cred = get_cred(cred);
		else
			cred = get_task_cred(init1);
		task_lock(init1);
		if (init1->fs)
			get_fs_root(init1->fs, &root);
		task_unlock(init1);
		put_task_struct(init1);
		if (!root.dentry) {
			put_cred(cred);
			return -ENOENT;
		}
		on_demand = true;
	}

	if (!cred) {
		ret = -EINVAL;
		goto out_put;
	}

	old = override_creds(cred);
	if (on_demand)
		file = file_open_root(&root, t->path,
				      O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (IS_ERR(file)) {
		ret = PTR_ERR(file);
		goto out_revert;
	}

	written = kernel_write(file, buf, len, &pos);
	if (written != len) {
		ret = written < 0 ? written : -EIO;
		goto out_close;
	}
	/* Drop any tail left by a longer previous dump in this slot. */
	if (i_size_read(file_inode(file)) > (loff_t)len) {
		ret = vfs_truncate(&file->f_path, len);
		if (ret) {
			pr_warn("Vermeer alt_pstore: truncate %s failed: %d\n",
				t->path, ret);
			ret = 0;
		}
	}
	/* Keep mtime fresh so the oldest slot can be recycled next boot. */
	file_update_time(file);
	ret = vfs_fsync(file, 0);
out_close:
	if (on_demand)
		filp_close(file, NULL);
out_revert:
	revert_creds(old);
out_put:
	if (on_demand) {
		path_put(&root);
		put_cred(cred);
	}
	return ret;
}

void vermeer_alt_pstore_panic(void)
{
	struct kmsg_dump_iter iter = { };
	struct vermeer_alt_pstore_target *t = NULL;
	unsigned long flags;
	size_t len = 0;
	bool dropped_preempt;
	int i, ret = -ENOENT;

	if (atomic_cmpxchg(&alt_pstore_dumping, 0, 1))
		return;

	kmsg_dump_rewind(&iter);
	if (!kmsg_dump_get_buffer(&iter, true, alt_pstore_buf,
				  sizeof(alt_pstore_buf), &len) || !len) {
		pr_err("Vermeer alt_pstore: no kmsg data to dump\n");
		return;
	}
	alt_pstore_backup(alt_pstore_buf, len);

	/* UFS or its workers may be suspended. Let panic reach ramoops. */
	if (pm_suspend_in_progress())
		return;

	/*
	 * vpanic() disabled local IRQs and preemption on this CPU. If it was
	 * entered from plain task context, undo only panic's own
	 * preempt_disable() so blocking VFS I/O can sleep. Panics from
	 * hardirq/NMI or while holding spinlocks only use the RAM backup here.
	 */
	if (!in_task() || preempt_count() != PREEMPT_DISABLE_OFFSET)
		return;

	pr_info("Vermeer alt_pstore: panic dump starting (%zu bytes)\n", len);

	local_irq_save(flags);
	dropped_preempt = preempt_count() == PREEMPT_DISABLE_OFFSET;
	if (dropped_preempt)
		preempt_enable_no_resched_notrace();
	local_irq_enable();

	for (i = 0; i < ARRAY_SIZE(alt_pstore_targets); i++) {
		t = &alt_pstore_targets[i];
		ret = alt_pstore_write_target(t, alt_pstore_buf, len);
		if (!ret)
			break;
	}

	local_irq_disable();
	if (dropped_preempt)
		preempt_disable_notrace();
	local_irq_restore(flags);

	if (!ret && retained)
		writel(0, &retained->magic);
	if (!ret)
		pr_info("Vermeer alt_pstore: dumped %zu bytes to %s\n",
			len, t->path);
	else
		pr_err("Vermeer alt_pstore: dump failed: %d\n", ret);
}
void vermeer_pm_mark(enum vermeer_pm_phase phase)
{
	struct vermeer_retained __iomem *r = READ_ONCE(retained);

	if (!r)
		return;
#ifdef VERMEER_PM_CHECK
	writel(~(VERMEER_PM_TAG | phase), &r->check.phase_inv);
#endif
	writel(VERMEER_PM_TAG | phase, &r->phase);
#ifdef VERMEER_PM_CHECK
	/* Complete WC writes before readback, including in noirq callbacks. */
	mb();
	if (readl(&r->phase) != (VERMEER_PM_TAG | phase) ||
	    readl(&r->check.phase_inv) != ~(VERMEER_PM_TAG | phase) ||
	    readl(&r->check.cookie) != PM_COOKIE ||
	    readl(&r->check.cookie_inv) != ~PM_COOKIE)
		WRITE_ONCE(pm_readback_failed, true);
	else {
		writel(VERMEER_PM_TAG | phase, &r->check.confirmed);
		mb();
		if (readl(&r->check.confirmed) != (VERMEER_PM_TAG | phase))
			WRITE_ONCE(pm_readback_failed, true);
	}
#endif
}
EXPORT_SYMBOL_GPL(vermeer_pm_mark);

static int vermeer_pm_notify(struct notifier_block *nb, unsigned long action,
			     void *unused)
{
	if (action == PM_SUSPEND_PREPARE)
		vermeer_pm_mark(VERMEER_PM_PREPARE);
	else if (action == PM_POST_SUSPEND)
		vermeer_pm_mark(VERMEER_PM_POST);
	return NOTIFY_DONE;
}

static struct notifier_block vermeer_pm_nb = {
	.notifier_call = vermeer_pm_notify,
};

static int __init vermeer_ramoops_init(void)
{
	struct ramoops_platform_data data = {
		.mem_size = SZ_4M - SZ_256K,
		.record_size = SZ_256K,
		.console_size = SZ_1M,
		.pmsg_size = SZ_1M,
		.max_reason = KMSG_DUMP_OOPS,
	};
	struct platform_device *pdev;
	struct reserved_mem *mem;
	struct device_node *np;
	u32 prev;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	np = of_find_node_by_path("/reserved-memory/vermeer-pstore");
	if (!np)
		return -ENODEV;
	mem = of_reserved_mem_lookup(np);
	of_node_put(np);
	if (!mem || !mem->base || mem->size != SZ_4M) {
		pr_err("Vermeer: no usable ramoops reservation\n");
		return -ENODEV;
	}

	data.mem_address = mem->base;
	retained = ioremap_wc(mem->base + data.mem_size, SZ_256K);
	if (retained) {
		prev = readl(&retained->phase);
		previous_pm_phase = (prev & ~0xffU) == VERMEER_PM_TAG ? prev & 0xff : 0;
		if (previous_pm_phase)
			pr_info("Vermeer: previous PM phase=%u\n", previous_pm_phase);
#ifdef VERMEER_PM_CHECK
		memcpy_fromio(&old_tail, &retained->check, sizeof(old_tail));
		previous_pm_raw = prev;
		previous_pm_state = vermeer_pm_validate(prev, &old_tail);
		if (old_tail.cookie == PM_COOKIE && old_tail.cookie_inv == ~PM_COOKIE &&
		    (old_tail.confirmed & ~0xffU) == VERMEER_PM_TAG &&
		    (old_tail.confirmed & 0xff) <= VERMEER_PM_POST)
			previous_pm_confirmed = old_tail.confirmed & 0xff;
		writel(0, &retained->check.confirmed);
		writel(PM_COOKIE, &retained->check.cookie);
		writel(~PM_COOKIE, &retained->check.cookie_inv);
#endif
		vermeer_pm_mark(VERMEER_PM_BOOT);
#ifdef VERMEER_PM_CHECK
		pr_info("Vermeer PM previous=%s boot_readback_failed=%d\n",
			previous_pm_state, pm_readback_failed);
#endif
		if (register_pm_notifier(&vermeer_pm_nb))
			pr_warn("Vermeer: PM notifier unavailable\n");
	} else {
		pr_warn("Vermeer: retained panic mapping unavailable\n");
	}

	pdev = platform_device_register_data(NULL, "ramoops", PLATFORM_DEVID_NONE,
					     &data, sizeof(data));
	return PTR_ERR_OR_ZERO(pdev);
}
/*
 * Bind after ramoops_init(), before arm64's arch_initcall reserves busy
 * children under dynamic no-map resources (persistent_ram_iomap needs
 * request_mem_region to succeed).
 */
postcore_initcall_sync(vermeer_ramoops_init);
