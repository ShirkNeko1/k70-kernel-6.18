// SPDX-License-Identifier: GPL-2.0-only
/* Vermeer fs_mgr also requests "mifs" for /metadata and /data. */
#include <linux/fs.h>
#include <linux/fs_context.h>
#include <linux/init.h>
#include <linux/kernfs.h>
#include <linux/kobject.h>
#include <linux/of.h>

static struct file_system_type *vermeer_f2fs __ro_after_init;

static int vermeer_mifs_init_context(struct fs_context *fc)
{
	/*
	 * Use the canonical type before parsing options or looking up a
	 * superblock. Both names must share the same block device claim,
	 * SELinux filesystem type and F2FS on-disk checks.
	 */
	put_filesystem(fc->fs_type);
	fc->fs_type = get_filesystem(vermeer_f2fs);
	return fc->fs_type->init_fs_context(fc);
}

static struct file_system_type vermeer_mifs = {
	.name = "mifs",
	.init_fs_context = vermeer_mifs_init_context,
};

static void __init vermeer_mifs_link_sysfs(void)
{
	struct kernfs_node *f2fs_kn, *link;

	if (!IS_ENABLED(CONFIG_SYSFS) || !fs_kobj || !fs_kobj->sd)
		return;

	f2fs_kn = kernfs_find_and_get(fs_kobj->sd, "f2fs");
	if (!f2fs_kn) {
		pr_warn("Vermeer: missing /sys/fs/f2fs node for mifs alias\n");
		return;
	}

	link = kernfs_create_link(fs_kobj->sd, "mifs", f2fs_kn);
	kernfs_put(f2fs_kn);
	if (IS_ERR(link) && PTR_ERR(link) != -EEXIST)
		pr_warn("Vermeer: failed to link /sys/fs/mifs -> f2fs: %pe\n",
			link);
}

static int __init vermeer_mifs_init(void)
{
	int err;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;

	/* Built-in F2FS registers at device_initcall, before this alias. */
	vermeer_f2fs = get_fs_type("f2fs");
	if (!vermeer_f2fs)
		return -ENODEV;

	vermeer_mifs.fs_flags = vermeer_f2fs->fs_flags;
	err = register_filesystem(&vermeer_mifs);
	if (err) {
		put_filesystem(vermeer_f2fs);
		return err;
	}

	/*
	 * Callers mounting via "mifs" may look up /sys/fs/mifs/<dev>, while
	 * the superblock uses canonical "f2fs" sysfs nodes.
	 */
	vermeer_mifs_link_sysfs();
	return 0;
}
late_initcall(vermeer_mifs_init);
