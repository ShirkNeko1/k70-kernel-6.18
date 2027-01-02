// SPDX-License-Identifier: GPL-2.0-only
/* Guard the physical partitions during Vermeer first-stage init. */
#include <crypto/sha2.h>
#include <linux/bio.h>
#include <linux/magic.h>
#include <linux/delay.h>
#include <linux/device-mapper.h>
#include <linux/file.h>
#include <linux/sched/signal.h>
#include <linux/task_work.h>
#include <linux/init_syscalls.h>
#include <linux/soc/qcom/vermeer.h>
#include <linux/blkdev.h>
#include <linux/initrd.h>
#include <linux/namei.h>
#include <linux/sizes.h>
#include <linux/soc/qcom/vermeer_block.h>
#include <linux/vermeer_diag.h>

#ifdef CONFIG_SCSI_UFSHCD
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <ufs/ufshcd.h>
#include <linux/timekeeping.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_host.h>
#include <scsi/scsi_eh.h>
#include <trace/events/scsi.h>

/*
 * The first completion closes admission, not the whole batch. A GOOD
 * response can overtake the power-on UA on another completion queue.
 * Keep the reset timestamp through dispatch, completion and sense handling.
 */
#define POR_CLOSED BIT_ULL(63)
#define POR_MATCHED BIT_ULL(62)
#define POR_STAMP_MASK (~(POR_CLOSED | POR_MATCHED))

enum vermeer_ufs_pm_stage {
	POR_UNMONITORED,
	POR_IDLE,
	POR_SUSPENDING,
	POR_VCC_DISABLING,
	POR_VCC_OFF,
	POR_VCC_RESTORED,
};

static bool por_tracking __ro_after_init;

void vermeer_ufs_reset_locked(struct device *dev, struct Scsi_Host *host, bool resumed)
{
	struct scsi_device *sdev;
	u64 stamp;

	lockdep_assert_held(host->host_lock);
	if (!por_tracking || !of_device_is_compatible(dev->of_node, "qcom,sm8550-ufshc"))
		return;

	if (host->vermeer_ufs_pm_stage == POR_UNMONITORED)
		return;
	resumed = resumed && !host->vermeer_vcc_owner &&
		  host->vermeer_ufs_pm_stage == POR_VCC_RESTORED;
	host->vermeer_vcc_owner = 0;
	host->vermeer_ufs_pm_stage = POR_IDLE;
	stamp = resumed ? ktime_get_boottime_ns() : 0;
	__shost_for_each_device(sdev, host) {
		u64 cookie = 0;

		if (resumed && sdev->type == TYPE_DISK && sdev->silence_suspend &&
		    sdev->expecting_cc_ua && !scsi_host_in_recovery(host))
			cookie = stamp;
		WRITE_ONCE(sdev->vermeer_por_cookie, cookie);
	}
}

/* Only a new system power-down can start a clean observation window. */
void vermeer_ufs_suspend_locked(struct device *dev, struct Scsi_Host *host, bool eligible)
{
	vermeer_ufs_reset_locked(dev, host, false);
	if (por_tracking && eligible && host->vermeer_ufs_pm_stage == POR_IDLE &&
	    !scsi_host_in_recovery(host))
		host->vermeer_ufs_pm_stage = POR_SUSPENDING;
}

/*
 * Notifiers belong to the rail, not to a consumer. Only accept a transition
 * synchronously reported by our own PM task. Never hold host_lock across
 * regulator calls; the blocking notifier runs under the regulator mutex.
 */
void vermeer_ufs_vcc_begin(struct ufs_hba *hba, bool enable)
{
	struct Scsi_Host *host = hba->host;
	u32 expected = enable ? POR_VCC_OFF : POR_SUSPENDING;

	guard(spinlock_irqsave)(host->host_lock);
	if (host->vermeer_ufs_pm_stage <= POR_IDLE)
		return;
	if (host->vermeer_vcc_owner || host->vermeer_ufs_pm_stage != expected)
		vermeer_ufs_reset_locked(hba->dev, host, false);
	else
		host->vermeer_vcc_owner = task_pid_nr(current);
}

void vermeer_ufs_vcc_end(struct ufs_hba *hba, bool enable)
{
	struct Scsi_Host *host = hba->host;
	u32 expected = enable ? POR_VCC_RESTORED : POR_VCC_OFF;

	guard(spinlock_irqsave)(host->host_lock);
	if (host->vermeer_ufs_pm_stage <= POR_IDLE)
		return;
	/* Shared or already enabled rails can skip the transition entirely. */
	if (host->vermeer_vcc_owner != task_pid_nr(current) ||
	    host->vermeer_ufs_pm_stage != expected)
		vermeer_ufs_reset_locked(hba->dev, host, false);
	else
		host->vermeer_vcc_owner = 0;
}

/* These are regulator operations, not physical voltage measurements. */
static void por_rail_event_locked(struct device *dev, struct Scsi_Host *host,
				  bool vcc, unsigned long event)
{
	lockdep_assert_held(host->host_lock);
	if (event & (REGULATOR_EVENT_UNDER_VOLTAGE | REGULATOR_EVENT_OVER_CURRENT |
		     REGULATOR_EVENT_REGULATION_OUT | REGULATOR_EVENT_FAIL |
		     REGULATOR_EVENT_OVER_TEMP | REGULATOR_EVENT_WARN_MASK |
		     REGULATOR_EVENT_FORCE_DISABLE | REGULATOR_EVENT_ABORT_DISABLE |
		     REGULATOR_EVENT_ABORT_VOLTAGE_CHANGE)) {
		vermeer_ufs_reset_locked(dev, host, false);
		return;
	}

	if (!vcc || !(event & (REGULATOR_EVENT_PRE_DISABLE | REGULATOR_EVENT_DISABLE |
			       REGULATOR_EVENT_ENABLE)))
		return;

	if (!host->vermeer_vcc_owner || host->vermeer_vcc_owner != task_pid_nr(current)) {
		vermeer_ufs_reset_locked(dev, host, false);
		return;
	}

	/* Revoke before a new disable can race a delayed sense completion. */
	if (event == REGULATOR_EVENT_PRE_DISABLE && host->vermeer_ufs_pm_stage == POR_SUSPENDING)
		host->vermeer_ufs_pm_stage = POR_VCC_DISABLING;
	else if (event == REGULATOR_EVENT_DISABLE &&
		 host->vermeer_ufs_pm_stage == POR_VCC_DISABLING)
		host->vermeer_ufs_pm_stage = POR_VCC_OFF;
	else if (event == REGULATOR_EVENT_ENABLE && host->vermeer_ufs_pm_stage == POR_VCC_OFF)
		host->vermeer_ufs_pm_stage = POR_VCC_RESTORED;
	else
		vermeer_ufs_reset_locked(dev, host, false);
}

static bool por_expired(u64 stamp)
{
	return ktime_get_boottime_ns() - stamp >= 5ULL * NSEC_PER_SEC;
}

static void vermeer_por_start(void *unused, struct scsi_cmnd *cmd)
{
	struct scsi_device *sdev = cmd->device;
	u64 cookie = READ_ONCE(sdev->vermeer_por_cookie);

	/* Coarse time suffices for cleanup. Matching checks the exact deadline. */
	if (unlikely(cookie) && ktime_get_coarse_boottime_ns() >=
	    (cookie & POR_STAMP_MASK) + 5ULL * NSEC_PER_SEC) {
		cmpxchg(&sdev->vermeer_por_cookie, cookie, 0);
		cookie = 0;
	}
	/* Reused tags and retries must never inherit a previous match. */
	WRITE_ONCE(cmd->vermeer_por_cookie, cookie & ~POR_MATCHED);
}

/* Never invalidate a later resume from a delayed completion or timeout. */
static void vermeer_por_revoke(void *unused, struct scsi_cmnd *cmd)
{
	u64 *state = &cmd->device->vermeer_por_cookie;
	u64 stamp = READ_ONCE(cmd->vermeer_por_cookie) & POR_STAMP_MASK;
	u64 old = READ_ONCE(*state);

	while (stamp && (old & POR_STAMP_MASK) == stamp)
		if (try_cmpxchg(state, &old, 0))
			break;
}

static bool por_candidate(struct scsi_cmnd *cmd)
{
	struct scsi_sense_hdr sense;

	return cmd->result == SAM_STAT_CHECK_CONDITION &&
	       cmd->submitter == SUBMITTED_BY_BLOCK_LAYER &&
	       !blk_rq_is_passthrough(scsi_cmd_to_rq(cmd)) &&
	       scsi_command_normalize_sense(cmd, &sense) &&
	       !scsi_sense_is_deferred(&sense) && sense.sense_key == UNIT_ATTENTION &&
	       sense.asc == 0x29 && sense.ascq == 0x01;
}

static void vermeer_por_done(void *unused, struct scsi_cmnd *cmd)
{
	struct scsi_device *sdev = cmd->device;
	u64 cookie = READ_ONCE(cmd->vermeer_por_cookie);
	u64 stamp = cookie & POR_STAMP_MASK;
	u64 closed = stamp | POR_CLOSED;
	u64 matched = closed | POR_MATCHED;

	if (!cookie)
		return;

	if (cookie == stamp && READ_ONCE(sdev->vermeer_por_cookie) == stamp)
		cmpxchg(&sdev->vermeer_por_cookie, stamp, closed);
	if (!cmd->result)
		return;

	/* Conflicting sense or more than one reset makes attribution unsafe. */
	if (cookie != stamp || !por_candidate(cmd) || por_expired(stamp) ||
	    scsi_host_in_recovery(sdev->host)) {
		vermeer_por_revoke(NULL, cmd);
		return;
	}
	if (cmpxchg(&sdev->vermeer_por_cookie, closed, matched) == closed)
		WRITE_ONCE(cmd->vermeer_por_cookie, matched);
	else
		vermeer_por_revoke(NULL, cmd);
}

bool vermeer_ufs_expected_por(struct scsi_cmnd *cmd, u8 ascq, bool deferred)
{
	struct scsi_device *sdev = cmd->device;
	u64 cookie = READ_ONCE(cmd->vermeer_por_cookie);
	unsigned long flags;
	bool expected;

	if (!(cookie & POR_MATCHED))
		return false;

	/*
	 * Serialize with UFS error reporting and reset publication. Never
	 * wait for a host lock from a completion or error handling path.
	 */
	if (!spin_trylock_irqsave(sdev->host->host_lock, flags)) {
		cmpxchg(&sdev->vermeer_por_cookie, cookie, 0);
		return false;
	}
	expected = cmpxchg(&sdev->vermeer_por_cookie, cookie, 0) == cookie &&
		   !deferred && ascq == 0x01 && sdev->expecting_cc_ua &&
		   cmd->submitter == SUBMITTED_BY_BLOCK_LAYER &&
		   cmd->result == SAM_STAT_CHECK_CONDITION &&
		   !scsi_host_in_recovery(sdev->host) && !por_expired(cookie & POR_STAMP_MASK);
	spin_unlock_irqrestore(sdev->host->host_lock, flags);
	return expected;
}

static int __init vermeer_por_init(void)
{
	int ret;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;

	ret = register_trace_scsi_dispatch_cmd_start(vermeer_por_start, NULL);
	if (ret)
		return ret;
	ret = register_trace_scsi_dispatch_cmd_done(vermeer_por_done, NULL);
	if (ret)
		goto unregister_start;
	ret = register_trace_scsi_dispatch_cmd_timeout(vermeer_por_revoke, NULL);
	if (ret)
		goto unregister_done;
	por_tracking = true;
	return 0;

unregister_done:
	unregister_trace_scsi_dispatch_cmd_done(vermeer_por_done, NULL);
unregister_start:
	unregister_trace_scsi_dispatch_cmd_start(vermeer_por_start, NULL);
	return ret;
}
subsys_initcall(vermeer_por_init);

struct por_rail_watch {
	struct notifier_block nb;
	struct ufs_hba *hba;
	bool vcc;
};

static int por_rail_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct por_rail_watch *watch = container_of(nb, struct por_rail_watch, nb);
	struct ufs_hba *hba = watch->hba;

	/* Regulator core holds its own locks. Do not query a regulator here. */
	guard(spinlock_irqsave)(hba->host->host_lock);
	por_rail_event_locked(hba->dev, hba->host, watch->vcc, event);
	return NOTIFY_DONE;
}

void vermeer_ufs_watch_rails(struct ufs_hba *hba)
{
	struct ufs_vreg_info *info = &hba->vreg_info;
	struct ufs_vreg *rails[] = { info->vcc, info->vccq, info->vdd_hba };
	struct por_rail_watch *watch;
	int i;

	if (!of_machine_is_compatible("xiaomi,vermeer") ||
	    !of_device_is_compatible(hba->dev->of_node, "qcom,sm8550-ufshc"))
		return;

	/* Devres unregisters the callbacks before releasing regulators and host. */
	watch = devm_kcalloc(hba->dev, ARRAY_SIZE(rails), sizeof(*watch), GFP_KERNEL);
	if (!watch)
		return;
	for (i = 0; i < ARRAY_SIZE(rails); i++) {
		if (!rails[i] || !rails[i]->reg)
			goto unwind;
		watch[i].hba = hba;
		watch[i].vcc = rails[i] == info->vcc;
		watch[i].nb.notifier_call = por_rail_notify;
		if (devm_regulator_register_notifier(rails[i]->reg, &watch[i].nb))
			goto unwind;
	}

	scoped_guard(spinlock_irqsave, hba->host->host_lock)
		hba->host->vermeer_ufs_pm_stage = POR_IDLE;
	return;

unwind:
	while (i--)
		devm_regulator_unregister_notifier(rails[i]->reg, &watch[i].nb);
	dev_warn(hba->dev, "UFS rail monitoring unavailable, keeping reset notifications\n");
}

#endif

static bool vermeer_recovery __ro_after_init;
static bool vermeer_android_ready __read_mostly;

static bool __init vermeer_ramdisk_file(const char *name, umode_t required)
{
	struct path path;
	umode_t mode;

	if (kern_path(name, LOOKUP_NO_SYMLINKS, &path))
		return false;
	mode = d_inode(path.dentry)->i_mode;
	path_put(&path);
	return S_ISREG(mode) && (mode & required) == required;
}

bool vermeer_skyward __ro_after_init;

static bool vermeer_skyward_verified __ro_after_init;

/*
 * During sideload, ueventd can still be removing the old dm-N node when
 * the next COW image is mapped. Avoid immediate reuse of dynamic minors
 * in this recovery, without sleeping under the DM minor lock.
 */
bool vermeer_cycle_dm_minors(void)
{
	return READ_ONCE(vermeer_skyward_verified);
}

#if IS_BUILTIN(CONFIG_BLK_DEV_DM)
struct vermeer_cow_work {
	struct callback_head work;
	dev_t dev;
};

static bool vermeer_cow_name(const char *name)
{
	const char *suffix = strstr(name, "-cow");

	return suffix && suffix != name &&
	       (!strcmp(suffix, "-cow-img") || !strcmp(suffix, "-cow"));
}

static bool vermeer_cow_ready(const char *node, dev_t dev)
{
	struct path path;
	struct inode *inode;
	bool ready;

	if (kern_path(node, LOOKUP_NO_SYMLINKS, &path))
		return false;
	inode = d_inode(path.dentry);
	ready = S_ISBLK(inode->i_mode) && inode->i_rdev == dev;
	path_put(&path);
	return ready;
}

/*
 * do_resume() emits KOBJ_CHANGE after dm_resume(). Wait on the way back
 * to userspace so ueventd can query DM without contending with the ioctl.
 * Keep only the device number, never a pointer to the mapping or its table.
 */
static void vermeer_wait_cow(struct callback_head *work)
{
	struct vermeer_cow_work *cow = container_of(work, struct vermeer_cow_work, work);
	unsigned long deadline = jiffies + msecs_to_jiffies(1000);
	char node[sizeof("/dev/block/dm-") + 10];

	snprintf(node, sizeof(node), "/dev/block/dm-%u", MINOR(cow->dev));
	while (!(current->flags & PF_EXITING) && !fatal_signal_pending(current)) {
		if (vermeer_cow_ready(node, cow->dev))
			break;
		if (time_after_eq(jiffies, deadline)) {
			pr_warn_ratelimited("Vermeer: timed out waiting for %s\n", node);
			break;
		}
		usleep_range(1000, 2000);
	}
	kfree(cow);
}

void vermeer_dm_resumed(struct mapped_device *md)
{
	struct vermeer_cow_work *cow;
	char name[DM_NAME_LEN];

	if (!READ_ONCE(vermeer_skyward_verified) || !current->mm ||
	    dm_copy_name_and_uuid(md, name, NULL) || !vermeer_cow_name(name))
		return;

	cow = kmalloc(sizeof(*cow), GFP_KERNEL);
	if (!cow)
		return;
	cow->dev = disk_devt(dm_disk(md));
	init_task_work(&cow->work, vermeer_wait_cow);
	if (task_work_add(current, &cow->work, TWA_RESUME))
		kfree(cow);
}
#endif

static bool __init vermeer_ramdisk_matches(const char *name, const char *hash)
{
	struct file *file __free(fput) = filp_open(name, O_RDONLY | O_NOFOLLOW, 0);
	struct sha256_ctx ctx;
	u8 expected[SHA256_DIGEST_SIZE], digest[SHA256_DIGEST_SIZE];
	u8 *buf __free(kfree) = NULL;
	loff_t pos = 0, size;

	if (IS_ERR(file) || !S_ISREG(file_inode(file)->i_mode))
		return false;
	size = i_size_read(file_inode(file));
	if (size <= 0 || size > SZ_4M)
		return false;
	buf = kmalloc(min_t(loff_t, SZ_4K, size), GFP_KERNEL);
	if (!buf)
		return false;
	sha256_init(&ctx);
	while (pos < size) {
		size_t len = min_t(loff_t, SZ_4K, size - pos);

		if (kernel_read(file, buf, len, &pos) != len)
			return false;
		sha256_update(&ctx, buf, len);
	}
	sha256_final(&ctx, digest);
	return !hex2bin(expected, hash, sizeof(expected)) &&
	       !memcmp(expected, digest, sizeof(digest));
}

/* Recovery owns its services. Expose its init rules only on the matching
 * board profile, before init parses /system/etc/init.
 */
static void __init vermeer_setup_skyward(void)
{
	if (!vermeer_ramdisk_matches("/skyward/device.toml",
			"c3f437b1699ff1dc981d12c04fc96a271b0a66f406d36f024606f81e38d38774"))
		return;
	if (!vermeer_ramdisk_matches("/system/etc/recovery.fstab",
			"176328ecdc5f0d49a86c46b617df1d6084b5715bbc253521781abad54a2a35f3") ||
	    !vermeer_ramdisk_matches("/skyward/vermeer.rc",
			"135d1ee105e693fad71ebb3b6645bd8b78ebb35b0046dac9a03076f41195e4da") ||
	    !vermeer_ramdisk_file("/skyward/vermeer-skyward.sh", 0) ||
	    init_link("/skyward/vermeer.rc", "/system/etc/init/vermeer-skyward.rc")) {
		pr_warn("Vermeer: incomplete Skyward profile, keeping userdata protected\n");
		return;
	}
	vermeer_skyward = true;
	WRITE_ONCE(vermeer_skyward_verified, true);
	pr_info("Vermeer: Skyward 0.7 profile verified\n");
}

/* Skyward has no boot mode flag. Check the ramdisk before userspace mounts. */
static int __init vermeer_detect_recovery(void)
{
	wait_for_initramfs();
	if (vermeer_ramdisk_file("/system/bin/recovery", S_IXUSR) &&
	    vermeer_ramdisk_file("/system/etc/recovery.fstab", 0)) {
		WRITE_ONCE(vermeer_recovery, true);
		vermeer_setup_skyward();
		pr_info("Vermeer: recovery ramdisk, allowing misc BCB updates\n");
	}
	return 0;
}
late_initcall_sync(vermeer_detect_recovery);

void vermeer_protect_userdata(struct block_device *bdev)
{
	if (!bdev->bd_meta_info || strcmp(bdev->bd_meta_info->volname, "userdata"))
		return;
	bdev_set_flag(bdev, BD_VERMEER_USERDATA);
	vermeer_ice_note("userdata_part(%pg); ", bdev);
	if (!READ_ONCE(vermeer_skyward_verified))
		pr_info("Vermeer: %pg protected until fstab is verified\n", bdev);
}

static int vermeer_is_partition_named(struct device *dev, const void *name)
{
	struct block_device *bdev = dev_to_bdev(dev);

	return bdev_is_partition(bdev) && bdev->bd_meta_info &&
	       !strcmp(bdev->bd_meta_info->volname, name);
}

/* The key directory may contain backup or partially written keys. Treat
 * every entry other than dot and dot-dot as evidence against provisioning.
 */
struct vermeer_key_scan {
	struct dir_context ctx;
	bool found;
};

static bool vermeer_key_entry(struct dir_context *ctx, const char *name,
			      int len, loff_t pos, u64 ino, unsigned int type)
{
	struct vermeer_key_scan *scan = container_of(ctx, struct vermeer_key_scan, ctx);

	if ((len == 1 && name[0] == '.') ||
	    (len == 2 && name[0] == '.' && name[1] == '.'))
		return true;
	scan->found = true;
	return false;
}

static bool vermeer_no_keys(void)
{
	const int flags = O_DIRECTORY | O_NOFOLLOW | O_RDONLY;
	struct file *meta __free(fput) = filp_open("/metadata", flags, 0);
	struct file *vold __free(fput) = NULL;
	struct file *keys __free(fput) = NULL;
	struct vermeer_key_scan scan = { .ctx.actor = vermeer_key_entry };
	struct super_block *sb;

	if (IS_ERR(meta))
		return false;
	sb = file_inode(meta)->i_sb;
	if (sb->s_magic != F2FS_SUPER_MAGIC || sb_rdonly(sb) || !sb->s_bdev ||
	    !vermeer_is_partition_named(&sb->s_bdev->bd_device, "metadata") ||
	    meta->f_path.dentry != sb->s_root)
		return false;

	vold = file_open_root(&meta->f_path, "vold", flags, 0);
	if (IS_ERR(vold))
		return PTR_ERR(vold) == -ENOENT;
	if (vold->f_path.mnt != meta->f_path.mnt)
		return false;
	keys = file_open_root(&vold->f_path, "metadata_encryption", flags, 0);
	if (IS_ERR(keys))
		return PTR_ERR(keys) == -ENOENT;
	return keys->f_path.mnt == meta->f_path.mnt &&
	       !iterate_dir(keys, &scan.ctx) && !scan.found;
}

/*
 * Skyward clears the first MiB including both F2FS superblocks. Also
 * reject a surviving first checkpoint at the 2 MiB segment boundary or
 * a nonzero final block. This is a bounded wipe signature, not a scan
 * of the data area.
 */
static bool vermeer_wipe_signature(struct block_device *bdev)
{
	const sector_t end = bdev_nr_sectors(bdev);
	const sector_t block = SZ_4K >> SECTOR_SHIFT;
	const sector_t checkpoint = SZ_2M >> SECTOR_SHIFT;
	void *buf __free(kfree) = kmalloc(SZ_64K, GFP_KERNEL);
	sector_t sector;

	if (!buf || end < checkpoint + 2 * block || end % block)
		return false;
	for (sector = 0; sector < (SZ_1M >> SECTOR_SHIFT);
	     sector += SZ_64K >> SECTOR_SHIFT) {
		if (bdev_rw_virt(bdev, sector, buf, SZ_64K, REQ_OP_READ) ||
		    memchr_inv(buf, 0, SZ_64K))
			return false;
	}
	if (bdev_rw_virt(bdev, checkpoint, buf, SZ_4K, REQ_OP_READ) ||
	    memchr_inv(buf, 0, SZ_4K))
		return false;
	return !bdev_rw_virt(bdev, end - block, buf, SZ_4K, REQ_OP_READ) &&
	       !memchr_inv(buf, 0, SZ_4K) && end == bdev_nr_sectors(bdev);
}

/* Called by first-stage init before the vendor fstab unlocks userdata.
 * No format on a missing mount, a failed read, or a zero prefix alone.
 */
bool vermeer_blank_userdata(void)
{
	struct file *file __free(fput) = NULL;
	struct block_device *bdev;
	struct device *dev;
	static int holder;
	dev_t id;

	if (READ_ONCE(vermeer_recovery) || READ_ONCE(vermeer_android_ready) ||
	    !vermeer_no_keys())
		return false;
	dev = class_find_device(&block_class, NULL, "userdata", vermeer_is_partition_named);
	if (!dev)
		return false;
	id = dev_to_bdev(dev)->bd_dev;
	put_device(dev);
	file = bdev_file_open_by_dev(id, BLK_OPEN_READ, &holder, NULL);
	if (IS_ERR(file))
		return false;
	bdev = file_bdev(file);
	if (!vermeer_is_partition_named(&bdev->bd_device, "userdata") ||
	    !bdev_test_flag(bdev, BD_VERMEER_USERDATA) ||
	    bdev_test_flag(bdev, BD_READ_ONLY) || get_disk_ro(bdev->bd_disk))
		return false;
	pr_info("VERMEER FSTAB: checking userdata wipe signature\n");
	if (!vermeer_wipe_signature(bdev) || !vermeer_no_keys()) {
		pr_warn("VERMEER FSTAB: userdata setup checks failed, keep protected policy\n");
		return false;
	}
	pr_info("VERMEER FSTAB: userdata wipe signature and no keys, allow first setup\n");
	return true;
}

#define VERMEER_VAB_SECTOR (SZ_32K >> SECTOR_SHIFT)

static dev_t vermeer_misc_dev;
static const u8 *vermeer_misc_block;

/*
 * PID 1 runs this after vendor fstab verification, outside mount locks.
 * Other misc records share the UFS block. Read them once from the device,
 * not from a potentially dirty page cache or inside submit_bio().
 */
static int vermeer_prepare_misc(void)
{
	struct file *file __free(fput) = NULL;
	u8 *block __free(kfree) = NULL;
	struct device *dev;
	dev_t devt;
	int ret;

	if (READ_ONCE(vermeer_misc_block))
		return 0;
	dev = class_find_device(&block_class, NULL, "misc", vermeer_is_partition_named);
	if (!dev)
		return -ENODEV;
	devt = dev_to_bdev(dev)->bd_dev;
	put_device(dev);

	file = bdev_file_open_by_dev(devt, BLK_OPEN_READ, NULL, NULL);
	if (IS_ERR(file))
		return PTR_ERR(file);
	block = kmalloc(SZ_4K, GFP_KERNEL);
	if (!block)
		return -ENOMEM;
	ret = bdev_rw_virt(file_bdev(file), VERMEER_VAB_SECTOR, block, SZ_4K, REQ_OP_READ);
	if (ret)
		return ret;

	/* Single writer, immutable for the rest of this boot. */
	vermeer_misc_dev = devt;
	smp_store_release(&vermeer_misc_block, no_free_ptr(block));
	return 0;
}

void vermeer_enable_writable_userdata(void)
{
	struct device *dev;
	int ret;

	/* Recovery writes are authorized per bio, never by a vendor mount. */
	if (READ_ONCE(vermeer_recovery))
		return;

	dev = class_find_device(&block_class, NULL, "userdata", vermeer_is_partition_named);
	if (!dev) {
		vermeer_ice_note("userdata_unlock(rc=%d); ", -ENODEV);
		return;
	}
	bdev_clear_flag(dev_to_bdev(dev), BD_VERMEER_USERDATA);
	ret = vermeer_prepare_misc();
	if (ret)
		pr_warn("Vermeer: misc read failed (%d), keeping merge status protected\n", ret);
	WRITE_ONCE(vermeer_android_ready, true);
	put_device(dev);
	pr_info("VERMEER FSTAB: userdata writable after fstab verification\n");
	vermeer_ice_note("userdata_unlock(rc=0); ");
}

/*
 * Skyward discards userdata and writes a zero prefix before Android
 * recreates it. Ignore only the board guard, never a real read-only flag.
 * Android clears the guard separately after vendor fstab verification.
 */
bool vermeer_skyward_userdata(struct block_device *bdev)
{
	return READ_ONCE(vermeer_skyward_verified) &&
	       bdev_is_partition(bdev) &&
	       bdev_test_flag(bdev, BD_VERMEER_USERDATA) &&
	       !bdev_test_flag(bdev, BD_READ_ONLY) &&
	       !get_disk_ro(bdev->bd_disk);
}

static bool vermeer_protected_partition(struct block_device *bdev)
{
	const struct partition_meta_info *info = bdev->bd_meta_info;

	/* Keep whole-disk aliases and unrelated misc writes protected. */
	return bdev_test_flag(bdev, BD_VERMEER_USERDATA) ||
	       (info && !strcmp(info->volname, "misc"));
}

/* Android's recovery field is 768 bytes including the terminating NUL. */
static bool vermeer_recovery_args(const char *args)
{
	static const char header[] = "recovery\n";
	static const char * const flags[] = {
		"--wipe_data", "--format_data", "--prompt_and_wipe_data",
		"--shutdown_after", "--keep_memtag_mode", "--reason=", "--locale=",
	};
	unsigned int seen = 0;
	bool wipe = false;
	const char *end = memchr(args, '\0', 768);

	if (!end)
		return false;
	if (args == end)
		return true;
	if (strncmp(args, header, sizeof(header) - 1))
		return false;
	args += sizeof(header) - 1;
	while (args < end) {
		const char *nl = memchr(args, '\n', end - args);
		unsigned int i;

		if (!nl || memchr(args, '\r', nl - args))
			return false;
		for (i = 0; i < ARRAY_SIZE(flags); i++) {
			size_t len = strlen(flags[i]);

			if (strncmp(args, flags[i], len))
				continue;
			if (flags[i][len - 1] == '=' ? nl <= args + len : nl != args + len)
				return false;
			break;
		}
		if (i == ARRAY_SIZE(flags) || (seen & BIT(i)))
			return false;
		if (i < 3) {
			if (wipe)
				return false;
			wipe = true;
		}
		seen |= BIT(i);
		args = nl + 1;
	}
	/* Never accept metadata alone or combine a prompt with an unconditional wipe. */
	return !seen || wipe;
}

/* Buffered Android BCB writes reach UFS as a single 4 KiB logical block. */
static bool vermeer_android_recovery(struct bio *bio)
{
	static const char command[] = "boot-recovery";
	const char *data, *end;

	if (!READ_ONCE(vermeer_android_ready) || bio->bi_iter.bi_size != SZ_4K ||
	    bio_iovec(bio).bv_len != SZ_4K)
		return false;
	data = bio_data(bio);
	if (!data || memcmp(data, command, sizeof(command)) ||
	    memchr_inv(data + sizeof(command), 0, 64 - sizeof(command)) ||
	    !vermeer_recovery_args(data + 64))
		return false;
	/* Keep stage, reserved bytes and the A/B tail protected. */
	end = data + 64 + strlen(data + 64);
	return !memchr_inv(end, 0, data + SZ_4K - end);
}

/* Android misc_virtual_ab_message v2, packed little-endian header. */
static bool vermeer_android_merge(struct bio *bio)
{
	static const u8 header[] = { 2, 0xb0, 0x0a, 0x74, 0x56 };
	const u8 *saved = smp_load_acquire(&vermeer_misc_block);
	const u8 *data;

	if (!saved || !READ_ONCE(vermeer_android_ready) ||
	    bio->bi_bdev->bd_dev != vermeer_misc_dev || bio_iovec(bio).bv_len != SZ_4K)
		return false;
	data = bio_data(bio);
	if (!data || memcmp(data, header, sizeof(header)))
		return false;
	/* IBootControl 1.1 MergeStatus NONE..CANCELLED and source slot A/B. */
	if (data[5] > 4 || data[6] > 1)
		return false;
	/* Preserve all reserved bytes and adjacent system-space records. */
	return !memcmp(data + 7, saved + 7, SZ_4K - 7);
}

static bool bio_writes_vermeer_protected_partition(struct bio *bio)
{
	struct block_device *bdev = bio->bi_bdev;
	sector_t sector = bio->bi_iter.bi_sector;
	unsigned int sectors = bio_sectors(bio);
	struct block_device *part;
	unsigned long index;
	bool blocked = false;

	if (!op_is_write(bio_op(bio)) || !sectors)
		return false;
	if (bdev_is_partition(bdev)) {
		/* Keep whole-disk access guarded even in the verified recovery. */
		if (unlikely(READ_ONCE(vermeer_skyward_verified)) &&
		    bdev_test_flag(bdev, BD_VERMEER_USERDATA))
			return false;
		if (unlikely(!sector || sector == VERMEER_VAB_SECTOR) &&
		    bio_op(bio) == REQ_OP_WRITE && bdev->bd_meta_info &&
		    !strcmp(bdev->bd_meta_info->volname, "misc")) {
			/* The bootloader message shares the first UFS block. */
			if (!sector && bio->bi_iter.bi_size <= SZ_4K)
				return !READ_ONCE(vermeer_recovery) &&
				       !vermeer_android_recovery(bio);
			/* Virtual A/B merge status starts at misc system space. */
			if (sector == VERMEER_VAB_SECTOR && bio->bi_iter.bi_size == SZ_4K) {
				if (READ_ONCE(vermeer_recovery))
					return !READ_ONCE(vermeer_skyward_verified);
				return !vermeer_android_merge(bio);
			}
		}
		return vermeer_protected_partition(bdev);
	}

	/* Also protect the partition when I/O addresses the entire disk. */
	rcu_read_lock();
	xa_for_each_start(&bdev->bd_disk->part_tbl, index, part, 1) {
		sector_t start, size;

		if (!vermeer_protected_partition(part))
			continue;
		start = get_start_sect(part);
		size = bdev_nr_sectors(part);
		if (size && (sector < start ? start - sector < sectors :
			     sector - start < size)) {
			blocked = true;
			break;
		}
	}
	rcu_read_unlock();
	return blocked;
}

bool vermeer_block_write_denied(struct bio *bio)
{
	if (!bio_writes_vermeer_protected_partition(bio))
		return false;
	pr_warn_ratelimited("VERMEER FSTAB: blocked protected partition write via %pg\n",
			    bio->bi_bdev);
	return true;
}
