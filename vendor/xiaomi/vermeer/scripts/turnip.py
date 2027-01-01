# SPDX-License-Identifier: GPL-2.0-only
"""Install only the tested arm64 Android HAL and verify its EROFS readback."""
import hashlib
from pathlib import Path
import re
import subprocess

HAL = Path('lib64/hw/vulkan.freedreno.so')
NOTICE = 'turnip-NOTICE'
LABEL = b'u:object_r:same_process_hal_file:s0'
DEPS = {'libhardware.so', 'liblog.so', 'libnativewindow.so', 'libsync.so',
        'libm.so', 'libz.so', 'libdl.so', 'libc.so'}


def check_abi(data, info):
    if (data[:7] != b'\x7fELF\x02\x01\x01' or data[16:20] != b'\x03\x00\xb7\x00' or
            not re.search(r'\bOBJECT\s+GLOBAL\s+DEFAULT\s+\d+\s+HMI$', info, re.M) or
            set(re.findall(r'\(NEEDED\).*?\[(.*?)\]', info)) != DEPS or
            re.search(r'\((?:RUNPATH|RPATH|TEXTREL)\)', info)):
        raise ValueError('Unexpected Android arm64 Turnip HAL ABI or dependencies')


def checked_file(directory, name):
    path = directory / name
    data = path.read_bytes()
    record = f'{hashlib.sha256(data).hexdigest()}  {name}'
    if record not in (directory / 'SHA256SUMS').read_text().splitlines():
        raise ValueError(f'Turnip hash mismatch for {name}')
    return data


def candidate(directory):
    path = directory / HAL.name
    data = checked_file(directory, HAL.name)
    info = subprocess.check_output(['llvm-readelf', '-W', '-d', '--dyn-syms', path], text=True)
    check_abi(data, info)
    return data


def install(root, directory, os402):
    if not os402:
        raise ValueError('Turnip requires the OS4.0.2.0 vendor image')
    target = root / HAL
    if target.is_symlink() or not target.is_file() or target.stat().st_nlink != 1:
        raise ValueError('Unexpected original Turnip file')
    target.write_bytes(candidate(directory))
    subprocess.run(['cp', '-a', root / 'hevc-init.rc', root / NOTICE], check=True)
    (root / NOTICE).write_bytes(checked_file(directory, NOTICE))


def verify(labels, directory, image, read):
    if labels.get(HAL) != LABEL or read(image, '/' + str(HAL)) != candidate(directory):
        raise ValueError('Turnip HAL or SELinux label mismatch in overlay')
    if read(image, '/' + NOTICE) != checked_file(directory, NOTICE):
        raise ValueError('Turnip notice mismatch in overlay')


# Matched OS4 arm64 allocator after the independent P010 fix. x27 holds the
# complete usage mask. Both successful open and cached fd paths enter the same
# selector. Keep all camera, codec and vendor-private combinations unchanged.
GPU_ALLOCATOR_SHA256 = '11dd5bc9785b8e003bbf715965861a6dd78f3a8d4a2b245e670f3bc070b7e56a'
GPU_SELECTOR = bytes.fromhex(
    '692f0b53'  # ubfx w9,w27,#11,#1  (HW_COMPOSER)
    '29691b53'  # lsl w9,w9,#5
    '29011c32'  # orr w9,w9,#0x10    (CAMERA, optional CAMERA_PREVIEW)
    '6afb7492'  # bic x10,x27,#0x800
    '4af97792'  # bic x10,x10,#0x100 (GPU_SAMPLED_IMAGE)
    '0b408852'  # mov w11,#0x4200    (PROTECTED_CONTENT | GPU_COLOR_OUTPUT)
    '5f010beb'  # cmp x10,x11
    '8a008052'  # mov w10,#4         (CP_PIXEL)
    '4901899a'  # csel x9,x10,x9,eq
    'e81340f9'  # ldr x8,[sp,#0x20]  (fd flags)
    '0f000014'  # b 0x19a70
)
GPU_CACHED = bytes.fromhex('e8ffff17')  # b 0x19a0c
GPU_STORE = bytes.fromhex('e8270aa9')   # stp x8,x9,[sp,#0xa0]


def gpu_allocator(data):
    from camera_compat import P010_SHA256
    if hashlib.sha256(data).hexdigest() != P010_SHA256:
        raise ValueError('Unexpected OS4 allocator before GPU usage selection')
    result = bytearray(data)
    for offset, patch in ((0x18A0C, GPU_SELECTOR), (0x18A6C, GPU_CACHED), (0x18A80, GPU_STORE)):
        result[offset:offset + len(patch)] = patch
    if hashlib.sha256(result).hexdigest() != GPU_ALLOCATOR_SHA256:
        raise ValueError('Unexpected OS4 GPU allocator output')
    return bytes(result)
