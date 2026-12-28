# SPDX-License-Identifier: GPL-2.0-only
import unittest

from ddr_votes import compare

BEFORE = 'counter=1 offset=0x1f0 slots=20\n' + ''.join(
    f'drv={i} raw=0x00000000 high14=0 low14=0\n' for i in range(20))
AFTER = BEFORE.replace('counter=1', 'counter=2')


class Votes(unittest.TestCase):
    def test_diff(self):
        after = AFTER.replace('19 raw=0x00000000 high14=0 low14=0', '19 raw=0xffffdead sentinel')
        rows = list(compare(BEFORE, after))
        self.assertIn('drv=19', rows[0])
        self.assertIn('changed=1 unchanged=19', rows[1])

    def test_invalid(self):
        for bad in (BEFORE, AFTER.replace('1f0', '200'), AFTER.replace('drv=1 ', 'drv=0 '),
                    AFTER.replace('low14=0', 'low14=1'), AFTER.split('drv=19')[0]):
            with self.assertRaises(ValueError):
                list(compare(BEFORE, bad))
