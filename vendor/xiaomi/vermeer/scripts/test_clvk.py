# SPDX-License-Identifier: GPL-2.0-only
"""Check optional OpenCL inputs, isolation and the arm64 tail calls offline."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import clvk
import overlay_labels


class ClvkTest(unittest.TestCase):
    def test_package_rejected_before_extraction(self):
        with tempfile.TemporaryDirectory() as tmp, patch("clvk.subprocess.run") as run:
            root = Path(tmp)
            (root / "clvk.deb").write_bytes(b"bad package")
            with self.assertRaisesRegex(ValueError, "clvk.deb"):
                clvk.prepare(root, "libclvk.so")
            run.assert_not_called()

    def test_unique_elf_string(self):
        data = b"a\0old\0b"
        self.assertEqual(clvk.replace_string(data, b"old", b"x"), b"a\0x\0\0\0b")
        for value in (b"", data + data, b"oldX"):
            with self.assertRaises(ValueError):
                clvk.replace_string(value, b"old", b"x")
        with self.assertRaises(ValueError):
            clvk.replace_string(data, b"old", b"long")

    def test_readback_labels_available_to_runtime_check(self):
        labels = {Path("lib64/libclvk.so"): b"u:object_r:same_process_hal_file:s0"}
        with tempfile.TemporaryDirectory() as tmp, patch("overlay_labels.subprocess.run"), \
                patch("overlay_labels.labels", return_value=labels):
            image = Path(tmp) / "overlay.erofs"
            self.assertEqual(overlay_labels.verify_labels(image), labels)
            with self.assertRaisesRegex(ValueError, "label changed"):
                overlay_labels.verify_labels(image, {})

    def test_overlay_mode_digest_and_label(self):
        sha = lambda data: hashlib.sha256(data).hexdigest()
        package = ("clvk.deb", sha(b"deb"), "lib", sha(b"elf"))
        path = Path("lib64/libclvk.so")
        context = b"u:object_r:same_process_hal_file:s0"
        labels = {path: context, Path("lib64/libOpenCL.so"): context}
        with tempfile.TemporaryDirectory() as tmp, patch.dict(
                clvk.PACKAGES, {"libclvk.so": package}, clear=True):
            root = Path(tmp)
            (root / "clvk.deb").write_bytes(b"deb")
            clvk.verify(labels, root, None, lambda *_: b"elf")
            with self.assertRaisesRegex(ValueError, "without VERMEER_CLVK_DIR"):
                clvk.verify(labels, None, None, None)
            with self.assertRaisesRegex(ValueError, "label"):
                clvk.verify({**labels, path: b"wrong"}, root, None, None)
            with self.assertRaisesRegex(ValueError, "dispatch label"):
                clvk.verify({path: context}, root, None, None)
            with self.assertRaisesRegex(ValueError, "libclvk.so"):
                clvk.verify(labels, root, None, lambda *_: b"broken")

    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc") and shutil.which("qemu-aarch64"),
                         "requires arm64 cross GCC and QEMU")
    def test_arm64_dispatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "entries.inc").write_text(
                "ENTRY(0, clGetPlatformIDs, NULL)\n"
                "ENTRY(1, clEnqueueNDRangeKernel, NULL)\n"
                "ENTRY(2, clNewRecordingQCOM, unsupported_handle)\n"
                "ENTRY(3, clSetPerfHintQCOM, unsupported)\n"
                "ENTRY(4, clIcdGetPlatformIDsKHR, no_icd)\n")
            source = Path(__file__).with_suffix(".c")
            subprocess.run(["aarch64-linux-gnu-gcc", "-static", "-std=gnu11", "-O2", "-Wall", "-Werror",
                            "-I", root, source, "-o", root / "test"], check=True)
            for case in ("gpu", "camera", "provider", "kgsl", "missing", "incomplete"):
                with self.subTest(case=case):
                    subprocess.run(["qemu-aarch64", "-E", "TEST_CASE=" + case, root / "test"],
                                   check=True, timeout=8)
