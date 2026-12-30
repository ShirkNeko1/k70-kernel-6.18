#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Manual only. Never run from init, OTA, or an AnyKernel installation.
set -eu
umask 077
export PATH=/system/bin:/sbin
mapper=/dev/block/mapper/userdata
guard=/tmp/vermeer-fscompress/check_userdata
mode=${1:-probe}
die() { echo "Stopped: $*" >&2; exit 1; }

case "$mode" in
    probe|rebuild-userdata-b) ;;
    *) die "expected probe or rebuild-userdata-b" ;;
esac
[ "$#" -le 1 ] || die "unexpected argument"
[ "$(id -u)" = 0 ] && [ "$(getprop ro.product.device)" = vermeer ] &&
    [ "$(getprop ro.boot.slot_suffix)" = _b ] &&
    [ "$(uname -r)" = 6.18.70-android17-6-4k-vermeer-mifs4 ] &&
    [ "$(getprop ro.twrp.version)" = 3.7.1_12-RedmiK70_v9.0_A15 ] ||
    die "wrong device, slot, kernel or recovery"
[ ! -d /postinstall/tmp ] && [ -d /metadata/vold/metadata_encryption ] &&
    [ "$(cat /sys/class/power_supply/battery/capacity)" -ge 60 ] ||
    die "check OTA state, metadata and battery"
dmesg | grep -Fq 'Vermeer: TWRP verified, wrapped userdata writes only' ||
    die "kernel did not verify this recovery"
sha256sum -c - <<'SUMS'
c47477e2cf957b4d156487e629d7033b0fb943eb56d37dfe2772d4f681203ed6  /system/etc/recovery.fstab
9646e944f20bfc4d06b8562d7260945c1b8e60f0322c8c8b35469feb2bd59f66  /system/etc/twrp.flags
8dac5e42089a6c9599b3a4b235f5ef022a498cf25465693e50628fb24088d48b  /system/bin/make_f2fs
135a12998dc71e9729f64c4c7ac2b6b8263595de54877965fcf5ec28dbd14361  /system/bin/fsck.f2fs
SUMS

[ "$(cat /sys/fs/f2fs/features/compression)" = supported ] &&
    grep -qw mifs /proc/filesystems || die "kernel feature missing"
target=$(readlink -f "$mapper")
metadata=$(readlink -f /dev/block/by-name/metadata)
mounted() {
    [ "$(awk -v path="$1" '$2 == path {print $1}' /proc/mounts)" = "$2" ]
}
mounted /metadata "$metadata" && mounted /data "$target" || die "unexpected mounts"
"$guard" mounted

# Keep all diagnostics and the test image off the volumes being inspected.
grep -q '^tmpfs /dev tmpfs ' /proc/mounts || die "missing tmpfs"
work=$(mktemp -d /dev/vermeer-fscompress.XXXXXXXX)
loop=
cleanup() {
    if grep -q " $work/mnt " /proc/mounts; then
        umount -D "$work/mnt" || return
    fi
    if [ -n "$loop" ] &&
        [ "$(cat /sys/block/${loop##*/}/loop/backing_file)" = "$work/sample.img" ]; then
        losetup -d "$loop" || return
    fi
    rmdir "$work/mnt" 2>/dev/null || true
    rm -f "$work/format" "$work/check" "$work/sample.img" "$work/hash"
    rmdir "$work"
}
trap cleanup EXIT
create() {
    /system/bin/make_f2fs -f -g android -O compression -O extra_attr \
        -O casefold -C utf8 -b 4096 -t 0 "$1" >"$work/format" 2>&1 ||
        die "make_f2fs failed"
    grep -q 'format successful' "$work/format" || die "no format confirmation"
}
check() {
    /system/bin/fsck.f2fs --dry-run --no-kernel-check "$1" </dev/null >"$work/check" 2>&1 ||
        die "fsck failed"
    grep -q "superblock features = $2 :" "$work/check" &&
        grep -q 'other corrupted bugs .*\[Ok\.\.\]' "$work/check" &&
        grep -q 'Done:' "$work/check" || die "unexpected features or incomplete fsck"
}

test_volume() {
    local dev=${1##*/} dir="$work/mnt"
    mount -t mifs -o nosuid,nodev,noexec,noatime,inlinecrypt,nodiscard,gc_merge "$1" "$dir"
    mounted "$dir" "$1" || die "unexpected test mount"
    grep -qw compression "/sys/fs/f2fs/$dev/features" || die "no compression"
    mkdir "$dir/.vermeer-test"
    chattr +c "$dir/.vermeer-test"
    yes vermeer | head -c 4194304 >"$dir/.vermeer-test/payload"
    [ "$(stat -c%s "$dir/.vermeer-test/payload")" = 4194304 ] || die "short write"
    sha256sum "$dir/.vermeer-test/payload" >"$work/hash"
    sync
    saved=$(cat "/sys/fs/f2fs/$dev/compr_saved_block")
    [ "$saved" -gt 0 ] || die "no compressed blocks"
    echo "Compressed write saved $saved blocks on $dev"
    # Toybox would detach the loop device on a normal unmount.
    umount -D "$dir"
    mount -t mifs -o nosuid,nodev,noexec,noatime,inlinecrypt,nodiscard,gc_merge "$1" "$dir"
    mounted "$dir" "$1" || die "unexpected test remount"
    sha256sum -c "$work/hash"
    rm "$dir/.vermeer-test/payload"
    rmdir "$dir/.vermeer-test"
    umount -D "$dir"
}

mkdir "$work/mnt"
truncate -s 134217728 "$work/sample.img"
create "$work/sample.img"
check "$work/sample.img" 3499
loop=$(losetup -fs "$work/sample.img")
case "$loop" in /dev/block/loop[0-9]*|/dev/loop[0-9]*) ;; *) die "invalid loop" ;; esac
[ "$(cat /sys/block/${loop##*/}/loop/backing_file)" = "$work/sample.img" ] ||
    die "wrong loop backing file"
test_volume "$loop"
losetup -d "$loop"
loop=
check "$work/sample.img" 3499
echo 'RAM image verified with compression and encryption features'
[ "$mode" = rebuild-userdata-b ] || exit 0

# No lazy unmount, no deletion of encryption metadata, no physical fallback.
mounted /data "$target" && mounted /metadata "$metadata" || die "mount changed"
sync
umount /data || die "userdata busy"
"$guard" offline
check "$target" 1499
[ "$(readlink -f "$mapper")" = "$target" ] &&
    mounted /metadata "$metadata" || die "mapping or metadata changed"
"$guard" offline
echo 'Rebuilding encrypted userdata'
create "$target"
sync
"$guard" created
check "$target" 3499
test_volume "$target"
"$guard" created
check "$target" 3499
echo 'Verified new encrypted userdata with compression'
