# SPDX-License-Identifier: GPL-2.0-only
import unittest

from rpmh_extra import decode, report


LOG = """K70TCS: seq=4 dirty=1 ret=0
K70Order: seq=4 other_nonzero=1
K70Extra: seq=4 name=TEST addr=0x50001 kind=BCM sleep=0x40000000 order=15 at=3/4 wake=0x60004002 order=5 at=5/4 matches=1
"""


class Extra(unittest.TestCase):
    def test_control(self):
        zero = LOG.replace('other_nonzero=1', 'other_nonzero=0 extra_total=1').replace('0x40000000', '0')
        self.assertIn('0x0 invalid', list(report(zero))[1])
        row = list(report(LOG))[1]
        self.assertIn('commit-only', row)
        self.assertIn('wake=5@5/4 0x60004002 valid commit=1 x=1 y=2', row)
        self.assertNotIn('commit', decode('ARC', 0x40000000))
        self.assertIn('reuse', next(report(LOG.replace('dirty=1', 'dirty=0'))))
        self.assertIn('unresolved', list(report(LOG.replace('matches=1', 'matches=2')))[1])

    def test_incomplete(self):
        for raw in (LOG.replace('ret=0', 'ret=-5'), LOG.replace('nonzero=1', 'nonzero=2'),
                    LOG + 'K70ExtraOverflow: seq=4 sleep=1 wake=13', LOG + LOG):
            self.assertEqual(list(report(raw)), ['seq=4 incomplete'])
