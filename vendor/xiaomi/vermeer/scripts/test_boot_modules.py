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
              b'\n' + boot.SERVICE + b'    disabled\n    oneshot\n')
        patched = boot.kernel_rc(rc)
        self.assertIn(b'on post-fs\n    exec_start vendor.modprobe\n', patched)
        self.assertNotIn(boot.START, patched)
        self.assertNotIn(b'wait_for_prop', patched)
        self.assertIn(b'    timeout_period 45\n', patched)
        for bad in [rc + rc, patched, rc.replace(b'oneshot', b'disabled'), rc.replace(boot.WAIT, b''),
                    rc.replace(b'early-init', b'boot'), rc.replace(b'    disabled\n', b''),
                    rc + boot.EXEC]:
            with self.assertRaises(ValueError):
                boot.kernel_rc(bad)

    def test_serial(self):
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
    echo "${1##*/}" >> order
    [ "${1##*/}" != "$fail" ] || return 19
}
getprop() { [ "$1" = vendor.all.modules.ready ] && echo "$ready"; }
setprop() { echo "$*" >> order; }
"""
        for fail in ('none', 'ipam.ko', 'camera.ko', 'missing', 'charger_done'):
            with self.subTest(fail=fail), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                if fail != 'missing':
                    (root / 'firmware').touch()
                env = {'fail': fail, 'ready': '1' if fail == 'charger_done' else ''}
                run = subprocess.run(['sh', '-c', mock + script.replace('sleep 0.1', ':')],
                                     cwd=tmp, env=env, capture_output=True, timeout=5)
                self.assertEqual(run.returncode, {'missing': 1, 'ipam.ko': 19}.get(fail, 0))
                if fail in ('missing', 'charger_done'):
                    self.assertFalse((root / 'order').exists())
                    continue
                ipa = boot.IPA[:3] if fail == 'ipam.ko' else boot.IPA
                expected = [m + '.ko' for m in ipa + boot.MEDIA]
                if fail != 'ipam.ko':
                    expected.append('vendor.all.modules.ready 1')
                self.assertEqual((root / 'order').read_text().splitlines(), expected)
