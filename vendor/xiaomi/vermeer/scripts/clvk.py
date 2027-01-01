# SPDX-License-Identifier: GPL-2.0-only
"""Optional OS4 OpenCL-on-Vulkan backend, built offline from pinned Termux packages."""
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
from tempfile import TemporaryDirectory

import camera_compat

CAMERA = Path(__file__).resolve().parents[1] / 'hal/camera'
# Termux stable aarch64, clvk 0.0.20261207.172423 and libc++ 30.
# Tuple fields: package, package digest, member under usr/lib, installed digest.
PACKAGES = {
    'libclvk.so': ('clvk.deb', 'bf7f3d2d7cb022e40b5c9b9091f83012635a7a821ac04df41b948a11e091e5d8',
                   'clvk/libOpenCL.so', 'bae4425b6a691b95f9f3fe527e2f44b018f532f791a50d8cd48a1758f9bc3efe'),
    'libcvk_cxx.so': ('libc++.deb', '53d0b84a7ba7459024257cb94d5b136fe13ef858567f65a8064b35950799f2ca',
                      'libc++_shared.so', 'a2ab430f7ce666a847226699b1fa9b54f112d2de6de9504838cb917c0e4e1563'),
}


def check_digest(data, digest, name):
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f'Unexpected clvk input or output: {name}')


def replace_string(data, old, new):
    old += b'\0'
    if len(new) >= len(old) or data.count(old) != 1:
        raise ValueError(f'Unexpected ELF string: {old!r}')
    return data.replace(old, new.ljust(len(old), b'\0'))


def prepare(directory, name):
    package, digest, member, expected = PACKAGES[name]
    archive = (directory / package).read_bytes()
    check_digest(archive, digest, package)
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / package
        path.write_bytes(archive)
        with (Path(tmp) / 'data.tar').open('w+b') as stream:
            subprocess.run(['dpkg-deb', '--fsys-tarfile', path], stdout=stream, check=True)
            stream.seek(0)
            with tarfile.open(fileobj=stream, mode='r:') as tar:
                data = tar.extractfile('./data/data/com.termux/files/usr/lib/' + member).read()
    # Keep Android's existing libc++ and camera libOpenCL out of this dependency graph.
    data = replace_string(data, b'libc++_shared.so', b'libcvk_cxx.so')
    if name == 'libclvk.so':
        data = replace_string(data, b'libOpenCL.so', b'libclvk.so')
        data = replace_string(data, b'/data/data/com.termux/files/usr/lib', b'$ORIGIN')
    check_digest(data, expected, name)
    return data


def exports(path):
    symbols = subprocess.check_output(['llvm-nm', '-D', '--defined-only', path], text=True)
    return set(re.findall(r'^[0-9a-f]+ T (cl[A-Z]\w*)\b', symbols, re.M))


def fallback(name, core):
    if name in core:
        return 'NULL'
    if name == 'clIcdGetPlatformIDsKHR':
        return 'extension("clIcdGetPlatformIDsKHR") ?: (void *)no_icd'
    if name.startswith(('clCreateFrom', 'clCreateEventFrom', 'clCreateBufferFrom',
                        'clCreatePerfMonitor', 'clNewRecording')):
        return 'unsupported_handle'
    return 'unsupported'


def build(directory, hal):
    dest = hal / 'clvk'
    dest.mkdir(exist_ok=True)
    for name in PACKAGES:
        (dest / name).write_bytes(prepare(directory, name))
    original = exports(hal / camera_compat.OPENCL_LIB)
    core = exports(dest / 'libclvk.so')
    if len(core) != 114 or not core <= original:
        raise ValueError('Unexpected clvk API or missing adapter exports')
    with TemporaryDirectory(dir=dest) as tmp:
        work = Path(tmp).resolve()
        adapter = work / 'adapter.c'
        names = sorted(original)
        # Compile the stock adapter with private names. Its internal calls
        # stay in the same implementation, including its libCB lock protocol.
        adapter.write_text(''.join(f'#define {n} camera_{n}\n' for n in names) +
                           '#include "opencl_mfsr.c"\n' +
                           ''.join(f'#undef {n}\n' for n in names) +
                           '#include "opencl_dispatch.c"\n')
        (work / 'entries.inc').write_text(''.join(
            f'ENTRY({i}, {n}, {fallback(n, core)})\n' for i, n in enumerate(names)))
        output = dest / camera_compat.OPENCL_LIB
        camera_compat.build(adapter, output, dispatch_includes=(work, CAMERA))
        if exports(output) != original:
            raise ValueError('OpenCL dispatch changed the public API')
    notice = (Path(shutil.which('clang')).resolve().parents[1] / 'NOTICE').read_bytes()
    if b'Apache License v2.0 with LLVM Exceptions' not in notice:
        raise ValueError('Expected LLVM license in ACK Clang NOTICE')
    (dest / 'clvk-NOTICE').write_bytes((CAMERA / 'CLVK-NOTICE').read_bytes() + b'\n' + notice)
    return dest


def verify(labels, directory, image, read_file):
    context = b'u:object_r:same_process_hal_file:s0'
    if directory and labels.get(Path('lib64') / camera_compat.OPENCL_LIB) != context:
        raise ValueError('Bad or missing OpenCL dispatch label')
    for name, (package, digest, _, expected) in PACKAGES.items():
        path = Path('lib64') / name
        if not directory:
            if path in labels:
                raise ValueError('Unexpected clvk runtime without VERMEER_CLVK_DIR')
            continue
        if labels.get(path) != context:
            raise ValueError(f'Bad or missing clvk label: {name}')
        check_digest((directory / package).read_bytes(), digest, package)
        check_digest(read_file(image, '/' + str(path)), expected, name)
