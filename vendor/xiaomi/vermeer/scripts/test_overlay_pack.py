# SPDX-License-Identifier: GPL-2.0-only
from io import BytesIO
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from unittest import TestCase, mock

import overlay


class OverlayPack(TestCase):
    def run_pack(self, status, surfaceflinger=False):
        other = b"<W> erofs: another warning\n<E> erofs: diagnostic \xff\n"
        messages = b"\n".join(overlay.ZSTD_NOTICES) + b"\n" + other
        with TemporaryDirectory() as tmp, mock.patch('overlay.subprocess.run') as run, \
                mock.patch('overlay.sys.stderr') as stderr:
            root = Path(tmp)
            if surfaceflinger:
                (root / overlay.SF_NAME).parent.mkdir(parents=True, exist_ok=True)
                (root / overlay.SF_NAME).touch()
            stderr.buffer = BytesIO()
            run.return_value = subprocess.CompletedProcess(['mkfs.erofs'], status, stderr=messages)
            if status:
                with self.assertRaises(subprocess.CalledProcessError) as err:
                    overlay.pack_overlay(root, 'image')
                self.assertEqual(err.exception.returncode, status)
            else:
                overlay.pack_overlay(root, 'image')
            self.assertEqual(stderr.buffer.getvalue(), messages if status else other)
            compression = ['-zzstd,level=19', '-C32768'] if surfaceflinger else ['-zzstd,level=12', '-C4096']
            run.assert_called_once_with(['mkfs.erofs', *compression, '-T0', mock.ANY, 'image', root],
                                        stderr=subprocess.PIPE)

    def test_success(self):
        self.run_pack(0)
        self.run_pack(0, True)

    def test_failure_preserves_stderr(self):
        self.run_pack(1)
