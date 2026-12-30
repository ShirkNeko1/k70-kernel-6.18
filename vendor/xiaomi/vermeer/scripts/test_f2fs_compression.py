# SPDX-License-Identifier: GPL-2.0-only
"""Exercise offline image guards without a device or installed f2fs-tools."""

import hashlib
import os
from pathlib import Path
import stat
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zlib

import f2fs_compression as tool


def checkpoint(version, flags):
    block = bytearray(4096)
    struct.pack_into("<Q", block, 0, version)
    struct.pack_into("<II", block, 132, flags, 2)
    struct.pack_into("<I", block, 164, 4092)
    crc = zlib.crc32(block[:-4], 0xf2f52010 ^ 0xffffffff) ^ 0xffffffff
    struct.pack_into("<I", block, 4092, crc)
    return block


class OfflineCompression(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.source = self.root / "original.img"
        self.output = self.root / "new.img"
        sb = bytearray(3072)
        struct.pack_into("<IHH4I", sb, 0, 0xf2f52010, 1, 16, 9, 3, 12, 9)
        struct.pack_into("<Q", sb, 36, 1536)
        struct.pack_into("<I", sb, 52, 2)
        struct.pack_into("<II", sb, 72, 512, 512)
        struct.pack_into("<I", sb, 2180, 0x1499)
        sb[2185:2201] = os.urandom(16)  # synthetic salt must survive in full
        with self.source.open("wb") as f:
            f.write((bytes(1024) + sb) * 2)
            f.seek(512 * 4096)
            f.write(checkpoint(17, 0x45) * 2)
            f.seek(1024 * 4096)
            f.write(checkpoint(16, 0x44) * 2)
            f.write(os.urandom(5000))
            f.truncate(1536 * 4096)
        self.sha = hashlib.sha256(self.source.read_bytes()).hexdigest()

    def prepare(self, sha=None):
        with tool.open_image(self.source) as source:
            return tool.prepare(source, self.output, sha or self.sha, "fsck.f2fs")

    def unchanged(self):
        self.assertEqual(hashlib.sha256(self.source.read_bytes()).hexdigest(), self.sha)
        self.assertEqual(list(self.root.iterdir()), [self.source])

    def rejected(self):
        with tool.open_image(self.source) as image, self.assertRaises(ValueError):
            tool.inspect(image)

    def test_only_compression_bits_change(self):
        with patch.object(tool, "check_fs") as check:
            result = self.prepare()
        self.assertEqual([c.args[2] for c in check.call_args_list], [0x1499, 0x3499])
        expected = bytearray(self.source.read_bytes())
        self.assertEqual(hashlib.sha256(expected).hexdigest(), self.sha)
        for offset in (3205, 7301):
            expected[offset] |= 0x20
        self.assertEqual(self.output.read_bytes(), expected)
        self.assertEqual(result, hashlib.sha256(expected).hexdigest())
        self.assertEqual(stat.S_IMODE(self.output.stat().st_mode), 0o400)

    def test_refuse_non_regular_sources(self):
        link = self.root / "link"
        link.symlink_to(self.source)
        pipe = self.root / "fifo"
        os.mkfifo(pipe)
        for name in (self.root, link, pipe, "/dev/null"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                tool.open_image(name)

    def test_refuse_existing_destinations(self):
        for dest in (self.source, self.root / "dangling", self.root / "hardlink"):
            if dest.name == "dangling":
                dest.symlink_to("missing")
            if dest.name == "hardlink":
                os.link(self.source, dest)
            self.output = dest
            with self.assertRaisesRegex(ValueError, "already exists"):
                self.prepare()
        self.assertEqual(hashlib.sha256(self.source.read_bytes()).hexdigest(), self.sha)

    def test_reject_bad_header(self):
        for offset, value in [(0, 0), (16, 13), (36, 1535), (76, 511), (2180, 0x3499),
                              (2180, 0x1c99), (2180, 0x1498), (2201, 1), (2762, 1),
                              (2794, 1)]:
            with self.subTest(offset=offset, value=value), self.source.open("r+b") as f:
                for base in (1024, 5120):
                    saved = os.pread(f.fileno(), 4, base + offset)
                    os.pwrite(f.fileno(), struct.pack("<I", value), base + offset)
                self.rejected()
                # Both superblocks were identical before this subtest.
                for base in (1024, 5120):
                    os.pwrite(f.fileno(), saved, base + offset)

    def test_reject_disagreement_and_truncation(self):
        with self.source.open("r+b") as f:
            os.pwrite(f.fileno(), b"X", 5120 + 200)
            self.rejected()
            f.truncate(500)
            self.rejected()

    def test_reject_unsafe_checkpoint(self):
        with self.source.open("r+b") as f:
            for version, flags in [(17, 0x44), (17, 0x55), (17, 0x845), (16, 0x45),
                                   (19, 0x45), (17, 0x1045), (17, 0x47)]:
                with self.subTest(version=version, flags=flags):
                    os.pwrite(f.fileno(), checkpoint(version, flags) * 2, 512 * 4096)
                    self.rejected()

    def test_reject_bad_crc_and_torn_pack(self):
        with self.source.open("r+b") as f:
            os.pwrite(f.fileno(), b"x", 1024 * 4096 + 200)
            self.rejected()
            os.pwrite(f.fileno(), checkpoint(18, 0x45), 1024 * 4096)
            self.rejected()

    def test_wrong_digest(self):
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            self.prepare("0" * 64)
        self.unchanged()

    def test_no_output_on_io_failure(self):
        with patch.object(os, "fsync", side_effect=[None, OSError("I/O error")]), \
                patch.object(tool, "check_fs"), self.assertRaises(OSError):
            self.prepare()
        self.unchanged()

    def test_checker_failure_or_incomplete_output(self):
        for rc, log in [(0, b"Done:"), (1, b"Info: Dry run"), (0, b"[Fail]")]:
            with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess(
                    [], rc, stdout=log)), self.assertRaisesRegex(ValueError, "dry run"):
                self.prepare()
            self.unchanged()

    def test_detect_checker_modification(self):
        for stage, offset in [(0x1499, 8192), (0x3499, 1024 + 2185), (0x3499, 8192)]:
            def change(path, checker, mask):
                if mask == stage:
                    with path.open("r+b") as f:
                        byte = os.pread(f.fileno(), 1, offset)[0]
                        os.pwrite(f.fileno(), bytes([byte ^ 1]), offset)

            with patch.object(tool, "check_fs", side_effect=change), self.assertRaises(ValueError):
                self.prepare()
            self.unchanged()

    def test_no_replace_on_publication_race(self):
        def race(path, checker, mask):
            if mask == 0x3499:
                self.output.write_bytes(b"keep")

        with patch.object(tool, "check_fs", side_effect=race), self.assertRaises(FileExistsError):
            self.prepare()
        self.assertEqual(self.output.read_bytes(), b"keep")
        self.output.unlink()
        self.unchanged()
