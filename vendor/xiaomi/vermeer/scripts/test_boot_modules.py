# SPDX-License-Identifier: GPL-2.0-only
"""Exercise real Vermeer module control flow with mocked insertion."""
from pathlib import Path
import subprocess
import tempfile
import unittest

import boot_modules as boot
import wlan


class BootModules(unittest.TestCase):
    def test_lifetime(self):
        rc = (b'on early-init\n    start vendor.modprobe\n\non post-fs\n' + boot.WAIT +
              b'\n' + boot.SERVICE + b'    oneshot\n')
        patched = boot.kernel_rc(rc)
        self.assertIn(boot.STOPPED, patched)
        self.assertIn(b'    timeout_period 45\n', patched)
        for bad in [rc + rc, patched, rc.replace(b'oneshot', b'disabled'), rc.replace(boot.WAIT, b'')]:
            with self.assertRaises(ValueError):
                boot.kernel_rc(bad)

    def test_parallel(self):
        asset = Path(__file__).resolve().parents[4] / 'vermeer-assets/vendor-overlay.erofs'
        original = subprocess.check_output(['dump.erofs', '--cat', '--path=/vendor_modprobe.sh',
                                            asset], text=True)
        with self.assertRaises(ValueError):
            boot.loader(original + 'exit 0\n')
        script, _ = wlan.configure_loader(boot.loader(original), '')
        script = script.replace('/vendor/bin/insmod', 'insert').replace(
            '/vendor/firmware_mnt/image/ipa_fws.mdt', 'firmware')
        mock = """
insert() {
    echo "${1##*/}" >> "$dir"
    [ "${1##*/}" != "$fail" ] || return 19
}
setprop() { echo "$*" > result; }
"""
        for fail in ('none', 'ipam.ko', 'camera.ko', 'missing'):
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                if fail != 'missing':
                    (root / 'firmware').touch()
                run = subprocess.run(['sh', '-c', mock + script.replace('sleep 0.1', ':')],
                                     cwd=tmp, env={'fail': fail}, capture_output=True, timeout=5)
                self.assertEqual(run.returncode, {'missing': 1, 'ipam.ko': 19}.get(fail, 0))
                self.assertEqual((root / 'result').exists(), run.returncode == 0)
                if fail == 'missing':
                    self.assertFalse((root / 'ipa_modules').exists())
                    continue
                for chain, name in [(boot.IPA, 'ipa_modules'), (boot.MEDIA, 'camera_modules')]:
                    order = (root / name).read_text().splitlines()
                    if name == 'ipa_modules' and fail == 'ipam.ko':
                        chain = chain[:3]
                    self.assertEqual(order, [m + '.ko' for m in chain])
