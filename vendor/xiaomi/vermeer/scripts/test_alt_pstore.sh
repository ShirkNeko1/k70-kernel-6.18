#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Source contracts for the Vermeer panic log dumper and debug defaults.
set -euo pipefail
cd "$(dirname "$0")/../../../.."
perl - <<'PERL'
use strict;
use warnings;

sub slurp {
    my ($path) = @_;
    open my $fh, '<', $path or die "open $path: $!\n";
    local $/;
    my $data = <$fh>;
    close $fh;
    return $data;
}

sub has {
    my ($text, $needle, $label) = @_;
    die "missing $label\n" unless index($text, $needle) >= 0;
}

sub before {
    my ($a, $b, $label) = @_;
    die "$label: missing position\n" if $a < 0 || $b < 0;
    die "$label: wrong order\n" unless $a < $b;
}

my $panic = slurp('kernel/panic.c');
has($panic, '#include <linux/vermeer_alt_pstore.h>', 'panic include');
my $hook = index($panic, 'vermeer_alt_pstore_panic();');
before(index($panic, 'kgdb_panic(buf);'), $hook, 'panic hook after kgdb');
before($hook, index($panic, 'panic_other_cpus_shutdown(_crash_kexec_post_notifiers);'),
       'panic hook before stopping other CPUs');

my $header = slurp('include/linux/vermeer_alt_pstore.h');
has($header, '#ifdef CONFIG_XIAOMI_VERMEER_ALT_PSTORE', 'header guard');
has($header, 'static inline void vermeer_alt_pstore_panic(void) { }', 'header stub');

my $src = slurp('drivers/platform/xiaomi/vermeer/bootlog.c');
has($src, '#define VERMEER_ALT_PSTORE_BUF_SIZE', 'buffer size define');
has($src, '(256 * 1024)', '256 KiB buffer');
has($src, 'static char alt_pstore_buf[VERMEER_ALT_PSTORE_BUF_SIZE];', 'static buffer');
has($src, 'atomic_cmpxchg(&alt_pstore_dumping', 'reentrancy guard');
has($src, 'd_unlinked(file->f_path.dentry)', 'unlinked file fallback');
has($src, 'O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_NOFOLLOW, 0600', 'private append-only boot log');
has($src, 'CLASS(override_creds, old)(file->f_cred)', 'panic uses boot log opener domain');
has($src, 'file = smp_load_acquire(&bootlog)', 'panic uses shared file');

my $worker = substr($src, index($src, '/* The panic writer uses'));
$worker = substr($worker, 0, index($worker, 'static int bootlog_restart'));
before(index($worker, 'override_creds(bootlog->f_cred)'), index($worker, 'bootlog_write_direct('),
       'worker enters metadata opener domain before writing');
has($src, 'bootlog->f_op->write_iter(&kiocb, &iter)',
    'worker bypasses rw_verify_area SELinux f_cred denial via direct write_iter');
before(index($worker, 'vfs_fsync('), index($worker, 'revert_creds(old)'),
       'worker syncs in metadata opener domain');
before(index($worker, 'revert_creds(old)'), index($worker, 'fput(bootlog)'),
       'restore worker credentials before releasing file');
has($src, '#define MODULE_PARAM_PREFIX "alt_pstore."', 'stable parameter namespace');

my $helper = substr($src, index($src, 'static int bootlog_append_panic'));
$helper = substr($helper, 0, index($helper, 'void vermeer_alt_pstore_panic'));
my $dump = substr($src, index($src, 'void vermeer_alt_pstore_panic(void)'));
my $gate = index($dump, 'preempt_count() != PREEMPT_DISABLE_OFFSET');
my $rewind = index($dump, 'kmsg_dump_rewind(&iter);');
my $getbuf = index($dump, 'kmsg_dump_get_buffer(&iter, true, alt_pstore_buf');
my $save = index($dump, 'local_irq_save(flags);');
my $preempt_on = index($dump, 'preempt_enable_no_resched_notrace();');
my $irq_on = index($dump, 'local_irq_enable();');
my $write_call = index($dump, 'bootlog_append_panic(file, alt_pstore_buf, len);');
my $irq_off = index($dump, 'local_irq_disable();');
my $preempt_off = index($dump, 'preempt_disable_notrace();');
my $restore = index($dump, 'local_irq_restore(flags);');
my $kwrite = index($helper, 'kernel_write(file, buf, len, &off);');
my $fsync = index($helper, 'vfs_fsync(file, 0)');
my $backup = index($dump, 'alt_pstore_backup(alt_pstore_buf, len);');
before($getbuf, $backup, 'copy kmsg before reserved RAM backup');
before($backup, $gate, 'retain atomic panics before blocking context gate');
before($gate, $save, 'gate before enabling interrupts');
before(index($dump, 'pm_suspend_in_progress()'), $save, 'avoid sleeping UFS');
has($src, 'postcore_initcall_sync(vermeer_ramoops_init)', 'bind before arm64 resource reservation');
has($src, 'platform_device_register_data(NULL, "ramoops"', 'dynamic ramoops');
has($src, 'len > sizeof(r->data)', 'retained payload length bound');
has($src, 'crc32_le(0, buf, len) != readl(&r->crc)', 'retained payload CRC');
before(index($src, 'alt_pstore_recover(file)'), index($src, 'smp_store_release(&bootlog'),
       'recover before arming next panic slot');
before($rewind, $getbuf, 'kmsg_dump rewind before get_buffer');
before($getbuf, $save, 'buffer copy before IRQ handling');
before($save, $preempt_on, 'IRQ save before preemption restore');
before($preempt_on, $irq_on, 'preemption restore before IRQ enable');
before($irq_on, $write_call, 'IRQ enable before dump loop');
before($write_call, $irq_off, 'dump loop before IRQ disable');
before($irq_off, $preempt_off, 'IRQ disable before preemption disable');
before($preempt_off, $restore, 'preemption disable before IRQ restore');
before($kwrite, $fsync, 'sync after panic append');

my $boot = slurp('drivers/platform/xiaomi/vermeer/boot.c');
has($boot, '"kasan="', 'ABL KASAN filter');
has($boot, '"kasan."', 'ABL KASAN mode filter');
has($boot, 'kasan_filtered', 'KASAN filter counter');
die "boot.c must not filter qcom_geni_serial.con_enabled=\n"
    if index($boot, 'qcom_geni_serial.con_enabled=') >= 0;

my $geni = slurp('drivers/tty/serial/qcom_geni_serial.c');
has($geni, 'module_param_named(con_enabled, console_enabled, bool, 0444);',
    'GENI console mute parameter');
has($geni, 'if (!console_enabled && !oops_in_progress && !panic_in_progress())',
    'GENI console mute guard preserves oops/panic');
has($boot, '"loglevel="', 'ABL console loglevel filter');
has($boot, 'loglevel_filtered', 'loglevel filter counter');

my $mount = slurp('drivers/platform/xiaomi/vermeer/mount.c');
before(index($mount, 'if (task_pid_nr(current) == 1)'), index($mount, 'vermeer_start_bootlog();'),
       'init opens shared boot log');
has($mount, '!strcmp(target, "/metadata")', 'metadata target');
has($mount, '!strcmp(kernel_type, "f2fs")', 'f2fs filter');
has($mount, '!strcmp(kernel_type, "mifs")', 'mifs filter');

has(slurp('drivers/platform/xiaomi/vermeer/Kconfig'),
    "config XIAOMI_VERMEER_ALT_PSTORE\n\tbool", 'Kconfig symbol');
has(slurp('drivers/platform/xiaomi/vermeer/Makefile'),
    'ifneq ($(filter y,$(CONFIG_XIAOMI_VERMEER_BOOT_LOG) $(CONFIG_XIAOMI_VERMEER_ALT_PSTORE)),)', 'board Makefile');

my $board = slurp('arch/arm64/configs/vermeer/board.config');
for my $option (
    'CONFIG_XIAOMI_VERMEER_ALT_PSTORE',
    'CONFIG_DEBUG_INFO',
    'CONFIG_DEBUG_INFO_DWARF5',
    'CONFIG_KALLSYMS',
    'CONFIG_KALLSYMS_ALL',
    'CONFIG_MAGIC_SYSRQ',
    'CONFIG_PSTORE',
    'CONFIG_PSTORE_RAM',
    'CONFIG_PSTORE_CONSOLE',
    'CONFIG_PSTORE_PMSG',
    'CONFIG_DEBUG_KERNEL',
    'CONFIG_FRAME_POINTER',
    'CONFIG_STACKTRACE',
    'CONFIG_SERIAL_QCOM_GENI',
    'CONFIG_SERIAL_QCOM_GENI_CONSOLE',
    'CONFIG_SERIAL_EARLYCON',
) {
    has($board, "$option=y\n", "board.config $option");
}
has($board, 'console=ttynull earlycon loglevel=3',
    'normal console disabled, earlycon retained');
has($board, "CONFIG_CONSOLE_LOGLEVEL_DEFAULT=3\n",
    'critical-only normal console loglevel');
has(slurp('arch/arm64/configs/gki_defconfig'), "CONFIG_NULL_TTY=y\n",
    'built-in ttynull console');
die "synchronous UART console selected\n" if index($board, 'console=ttyMSM') >= 0;

my $build_mk = slurp('build.mk');
has($build_mk, "VERMEER_DEBUG ?= 1\n", 'default debug build');
has($build_mk, "VERMEER_KASAN ?= 1\n", 'default KASAN');
has($build_mk, 'VERMEER_BOOT_LOG := $(if $(filter 1,$(split)),1,0)',
    'boot log default follows split layout');
my $build_sh = slurp('build.sh');
has($build_sh, "1|'') mode=debug; break ;;", 'menu default debug');
has($build_sh, 'VERMEER_KASAN=${VERMEER_KASAN-$kasan}', 'build.sh KASAN switch');

print "Vermeer alt_pstore and debug defaults contracts OK\n";
PERL