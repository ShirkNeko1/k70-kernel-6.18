#!/usr/bin/env python3
"""Vermeer face-unlock Composer3 preload shim and allocator ACL helpers."""

import hashlib
import os
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from camera_compat import P010_SHA256

NATIVE = Path(__file__).with_name("native")
SHIM_SRC = NATIVE / "k70_c3_shim.c"
WRAP_SRC = NATIVE / "k70_c3_wrap.c"
TARGET = "aarch64-linux-android33"

SHIM_NAME = "libk70_c3_shim.so"
WRAP_NAME = "k70_c3_wrap"
WRAP_PATH = f"/vendor/vm-system/{WRAP_NAME}"
COMPOSER_BIN = "/vendor/bin/hw/vendor.qti.hardware.display.composer-service"
COMPOSER_LINE = f"service vendor.qti.hardware.display.composer {COMPOSER_BIN}"
WRAP_LINE = f"service vendor.qti.hardware.display.composer {WRAP_PATH}"

SECURE_CAM_SHA256 = "2d71147c74c360f3e7b15ff558296aa90065e50de4d04c03db26beba229d1bce"
ALLOCATOR_HEAP_FLAG_OFFSET = 0xA718
ALLOCATOR_HEAP_FLAG_MARKER = (
    b"\x10\x00\x00\x00\x00\x00\x00\x00\x00\x10\x00\x00\x00\x00\x00\x00"
    b"\x0c\x00\x00\x00\x02\x00\x00\x00BGMV"
)

FILE_CONTEXT_LINE = f"{WRAP_PATH}    u:object_r:hal_graphics_composer_default_exec:s0"
SEPOLICY_RULE = (
    "; Composer3 in-domain wrapper for protected camera preview scanout\n"
    "(allow hal_graphics_composer_default hal_graphics_composer_default_exec "
    "(file (execute_no_trans)))"
)


def _build_versioned_stub(work, soname, version_symbols):
    symbols = [sym for syms in version_symbols.values() for sym in syms]
    cfile = work / f"{soname}.c"
    cfile.write_text("".join(f"void {sym}(void) {{}}\n" for sym in symbols))
    mapfile = work / f"{soname}.map"
    blocks = []
    for tag, syms in version_symbols.items():
        body = "".join(f"    {sym};\n" for sym in syms)
        blocks.append(f"{tag} {{\n  global:\n{body}}};\n")
    mapfile.write_text("\n".join(blocks))
    out = work / soname
    subprocess.run([
        "clang", f"--target={TARGET}", "-O2", "-fPIC", "-fno-builtin",
        "-nostdlib", "-shared", "-fuse-ld=lld", f"-Wl,-soname,{soname}",
        f"-Wl,--version-script={mapfile}", str(cfile), "-o", str(out),
    ], check=True)
    return out


def build_composer_shim(output):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=output.parent) as tmp:
        work = Path(tmp)
        binder = _build_versioned_stub(work, "libbinder_ndk.so", {
            "LIBBINDER_NDK": [
                "AParcel_delete",
                "AParcel_getDataPosition",
                "AParcel_readBool",
                "AParcel_readFloat",
                "AParcel_readInt32",
                "AParcel_readInt64",
                "AParcel_readParcelFileDescriptor",
                "AParcel_setDataPosition",
                "AParcel_writeInt32",
                "AParcel_writeInt64",
            ],
            "LIBBINDER_NDK31": [
                "AParcel_appendFrom",
                "AParcel_create",
                "AParcel_getDataSize",
                "AParcel_reset",
            ],
        })
        log = _build_versioned_stub(work, "liblog.so", {
            "LIBLOG": ["__android_log_print"],
        })
        dl = _build_versioned_stub(work, "libdl.so", {
            "LIBC": ["dlsym"],
        })
        libc = _build_versioned_stub(work, "libc.so", {
            "LIBC": ["__errno", "close", "dup", "memcpy", "memset", "pthread_mutex_lock", "pthread_mutex_unlock", "strcmp"],
        })
        built = work / SHIM_NAME
        subprocess.run([
            "clang", f"--target={TARGET}", "-std=c11", "-ffreestanding", "-nostdlib",
            "-fPIC", "-shared", "-fuse-ld=lld", "-O2", "-Wall", "-Werror",
            "-Wno-unused-but-set-variable", "-ffixed-x18",
            "-mbranch-protection=standard", "-Wl,-z,defs,-z,max-page-size=16384",
            f"-Wl,-soname,{SHIM_NAME}", str(SHIM_SRC),
            str(binder), str(log), str(dl), str(libc), "-o", str(built),
        ], check=True)
        if output.exists():
            output.write_bytes(built.read_bytes())
        else:
            built.replace(output)


def build_composer_wrap(output):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=output.parent) as tmp:
        built = Path(tmp) / WRAP_NAME
        subprocess.run([
            "clang", f"--target={TARGET}", "-std=c11", "-ffreestanding", "-nostdlib",
            "-static", "-fno-pie", "-fuse-ld=lld", "-O2", "-Wall", "-Werror",
            "-ffixed-x18", "-mbranch-protection=standard",
            "-Wl,-e,_start,-z,max-page-size=16384",
            str(WRAP_SRC), "-o", str(built),
        ], check=True)
        if output.exists():
            output.write_bytes(built.read_bytes())
        else:
            built.replace(output)


def patch_allocator_secure_cam(data):
    """Switch Vermeer qcom,secure-pixel heap_flags from 0x10 to stock ACL 0x30."""
    if hashlib.sha256(data).hexdigest() != P010_SHA256:
        raise ValueError("Unexpected allocator before secure camera preview patch")
    off = ALLOCATOR_HEAP_FLAG_OFFSET
    if data[off:off + len(ALLOCATOR_HEAP_FLAG_MARKER)] != ALLOCATOR_HEAP_FLAG_MARKER:
        raise ValueError("Unexpected allocator heap_flags literal layout")
    patched = bytearray(data)
    patched[off] = 0x30
    result = bytes(patched)
    if hashlib.sha256(result).hexdigest() != SECURE_CAM_SHA256:
        raise ValueError("Unexpected secure camera preview allocator output")
    return result


def patch_composer_rc(text):
    lines = text.splitlines()
    if lines.count(COMPOSER_LINE) != 1:
        raise ValueError("Unexpected composer.rc service declaration")
    return text.replace(COMPOSER_LINE, WRAP_LINE, 1)


def install_face_unlock(root):
    root = Path(root)
    shim = root / SHIM_NAME
    wrap = root / WRAP_NAME
    subprocess.run(["cp", "-a", root / "lib64/hw/mapper.vermeer.so", shim], check=True)
    build_composer_shim(shim)
    os.chown(shim, 0, 0)
    shim.chmod(0o644)

    subprocess.run(["cp", "-a", root / "composer3-service", wrap], check=True)
    build_composer_wrap(wrap)
    os.chown(wrap, 0, 0)
    wrap.chmod(0o755)

    rc = root / "composer.rc"
    rc.write_text(patch_composer_rc(rc.read_text()))

    fc = root / "vendor_file_contexts"
    fc_text = fc.read_text()
    if FILE_CONTEXT_LINE not in fc_text.splitlines():
        fc.write_text(fc_text.rstrip() + "\n" + FILE_CONTEXT_LINE + "\n")

    policy = root / "vendor_sepolicy.cil"
    policy_text = policy.read_text()
    if SEPOLICY_RULE.splitlines()[-1] not in policy_text.splitlines():
        policy.write_text(policy_text.rstrip() + "\n\n" + SEPOLICY_RULE + "\n")
