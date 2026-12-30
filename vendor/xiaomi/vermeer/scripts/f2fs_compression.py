#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Rehearse Vermeer F2FS compression on offline regular files only."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import tempfile
import zlib


# Packed structs in include/linux/f2fs_fs.h. Limit the experiment to the
# single-device, 4 KiB, no-SB-checksum profile observed on OS4.0.2.0.XNKCNXM.
BLOCK = 4096
SEGMENT = 512
MAGIC = 0xF2F52010
FEATURE = 2180
PROFILE = 0x1499  # encrypt, extra_attr, prjquota, quota_ino, verity, casefold
COMPRESSED = PROFILE | 0x2000
CHUNK = 4 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise ValueError(message)


def open_image(path):
    # O_PATH checks type before any device driver can be opened. Reopen
    # the pinned inode read-only, even if the input name changes.
    fd = os.open(path, os.O_PATH | os.O_NOFOLLOW)
    try:
        require(stat.S_ISREG(os.fstat(fd).st_mode), "expected a regular file, no symlinks")
        return open(f"/proc/self/fd/{fd}", "rb")
    finally:
        os.close(fd)


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def checkpoint(image, start):
    def checked_block(index):
        data = os.pread(image.fileno(), BLOCK, index * BLOCK)
        require(len(data) == BLOCK, "short checkpoint read")
        offset = u32(data, 164)
        require(192 <= offset <= BLOCK - 4, "invalid checkpoint checksum offset")
        # Linux crc32() omits zlib's input and output complements.
        crc = zlib.crc32(data[:offset] + data[offset + 4:], MAGIC ^ 0xffffffff)
        require(crc ^ 0xffffffff == u32(data, offset), "bad checkpoint CRC")
        return data

    head = checked_block(start)
    count = u32(head, 136)
    require(2 <= count <= SEGMENT, "invalid checkpoint pack size")
    require(head == checked_block(start + count - 1), "checkpoint ends disagree")
    return struct.unpack_from("<Q", head)[0], u32(head, 132)


def inspect(image, expected=PROFILE):
    data = os.pread(image.fileno(), 2 * BLOCK, 0)
    require(len(data) == 2 * BLOCK, "short superblock read")
    sb = data[1024:BLOCK]
    require(sb == data[BLOCK + 1024:], "superblocks disagree")
    require(u32(sb, 0) == MAGIC, "not a mapped F2FS image")
    require(u32(sb, FEATURE) == expected, f"expected feature mask {expected:#x}")
    sector, shift, block, segment = struct.unpack_from("<4I", sb, 8)
    require(9 <= sector <= 12 and sector + shift == block == 12 and segment == 9,
            "unexpected block geometry")
    blocks = struct.unpack_from("<Q", sb, 36)[0]
    require(blocks * BLOCK == os.fstat(image.fileno()).st_size, "image size mismatch")
    require(not any(sb[2201:2745]), "multi-device image")
    require(not any(sb[2762:2810]), "recorded stop reason or filesystem error")
    start = u32(sb, 76)
    require(u32(sb, 52) == 2 and start == u32(sb, 72) and
            2 <= start <= blocks - 2 * SEGMENT, "unexpected checkpoint layout")
    packs = sorted(checkpoint(image, start + i * SEGMENT) for i in range(2))
    require(packs[1][0] == packs[0][0] + 1, "ambiguous checkpoint versions")
    # Allow only UMOUNT, COMPACT_SUM, CRC_RECOVERY, NAT_BITS, TRIMMED
    # and LARGE_NAT_BITMAP on the newest checkpoint.
    flags = packs[1][1]
    require(flags & 1 and not flags & ~0x5c5, "unsafe checkpoint or unclean shutdown")
    return data


def digest(image):
    image.seek(0)
    result = hashlib.sha256()
    for chunk in iter(lambda: image.read(CHUNK), b""):
        result.update(chunk)
    return result.hexdigest()


def check_fs(path, checker, mask):
    # Never pass the original to an external program. Even a nominally
    # read-only checker may open its target read/write or update metadata.
    result = subprocess.run([checker, "--dry-run", "--no-kernel-check", str(path.absolute())],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, env=dict(os.environ, LC_ALL="C"))
    log = result.stdout
    checks = (b"Unreachable nat entries", b"SIT valid block bitmap", b"Hard link",
              b"valid_block_count", b"valid_node_count matching with CP (de lookup)",
              b"valid_node_count matching with CP (nat lookup)", b"valid_inode_count",
              b"free segment_count", b"next block offset", b"other corrupted bugs")
    passed = [line for line in log.splitlines() if b"[Ok..]" in line]
    require(result.returncode == 0 and b"Info: Dry run" in log and
            f"superblock features = {mask:x} :".encode() in log and
            all(any(line.startswith(b"[FSCK] " + item) for line in passed) for item in checks)
            and b"Done:" in log and
            not re.search(rb"\[(?:Fail|Bug|ASSERT|FIX|Error)", log, re.I),
            "fsck.f2fs failed or did not report a complete clean dry run")


def verify(source, candidate, sha256):
    original = inspect(source)
    patched = bytearray(original)
    for base in (1024, BLOCK + 1024):
        struct.pack_into("<I", patched, base + FEATURE, COMPRESSED)
    require(inspect(candidate, COMPRESSED) == patched, "unexpected superblock change")
    source.seek(len(original))
    candidate.seek(len(patched))
    before = hashlib.sha256(original)
    after = hashlib.sha256(patched)
    for chunk in iter(lambda: source.read(CHUNK), b""):
        require(candidate.read(len(chunk)) == chunk, "data outside superblocks changed")
        before.update(chunk)
        after.update(chunk)
    require(not candidate.read(1), "extra output bytes")
    require(before.hexdigest() == sha256, "source SHA-256 mismatch")
    return after.hexdigest()


def prepare(source, output, sha256, checker):
    require(not os.path.lexists(output), "output already exists")
    initial = os.fstat(source.fileno())
    inspect(source)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".f2fs-") as work:
        path = Path(work) / "copy.img"
        with path.open("x+b") as copy:
            os.fchmod(copy.fileno(), 0o600)
            source.seek(0)
            for chunk in iter(lambda: source.read(CHUNK), b""):
                copy.write(chunk)
            copy.flush()
            os.fsync(copy.fileno())
            require(digest(copy) == sha256, "backup SHA-256 mismatch")
            check_fs(path, checker, PROFILE)
            require(digest(copy) == sha256, "checker changed input copy")
            inspect(copy)
            for base in (1024, BLOCK + 1024):
                copy.seek(base + FEATURE)
                copy.write(struct.pack("<I", COMPRESSED))
            copy.flush()
            os.fsync(copy.fileno())
            check_fs(path, checker, COMPRESSED)
            result = verify(source, copy, sha256)
            require(os.path.samestat(os.lstat(path), os.fstat(copy.fileno())),
                    "temporary file replaced")
            require(os.fstat(source.fileno()).st_ctime_ns == initial.st_ctime_ns,
                    "source changed during preparation")
            os.fchmod(copy.fileno(), 0o400)
            os.fsync(copy.fileno())
            # Atomic publication with no replace, even if another process
            # created the destination during fsck.
            os.link(path, output)
            return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("inspect", "prepare", "verify"):
        sub = commands.add_parser(name)
        sub.add_argument("source", type=Path)
        if name != "inspect":
            sub.add_argument("candidate", type=Path)
            sub.add_argument("--sha256", required=True, help="trusted original image digest")
        if name == "prepare":
            sub.add_argument("--fsck", default="fsck.f2fs", help="f2fs-tools 1.16 checker")

    args = parser.parse_args()
    try:
        with open_image(args.source) as source:
            if args.command == "inspect":
                inspect(source)
                print("Header and checkpoints match the offline test profile")
                return
            require(re.fullmatch("[0-9a-f]{64}", args.sha256), "invalid SHA-256")
            if args.command == "prepare":
                result = prepare(source, args.candidate, args.sha256, args.fsck)
            else:
                with open_image(args.candidate) as candidate:
                    result = verify(source, candidate, args.sha256)
            print("Only the two compression bits differ. Candidate SHA-256", result)
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
