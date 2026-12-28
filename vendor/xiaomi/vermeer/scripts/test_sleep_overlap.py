# SPDX-License-Identifier: GPL-2.0-only
import unittest

from sleep_overlap import intervals


LOG = """PM: suspend entry
K70PM(pre_suspend): modem=2/100ms apss=1/0ms adsp=3/30ms cdsp=0/0ms counter=100
K70PM(post_suspend): modem=2/190ms apss=2/90ms adsp=4/120ms cdsp=0/90ms counter=1920100
K70TCS: seq=1 dirty=0 ret=0 mc_drop=1
PM: suspend exit"""


class SleepOverlap(unittest.TestCase):
    def test_window(self):
        seq, ms, delta, overlap = next(intervals(LOG))
        self.assertEqual((seq, ms, delta['modem'], overlap), ('1', 100, 90, 52))
        self.assertEqual(next(intervals(LOG.replace('190ms', '101ms')))[3], 0)

    def test_incomplete(self):
        for bad in ('ret=-1', 'ret=100'):
            self.assertFalse(list(intervals(LOG.replace('ret=0', bad))))
        for bad in ('9ms', '400ms'):
            self.assertFalse(list(intervals(LOG.replace('190ms', bad))))
        for key in ('cdsp=', 'pre_suspend', 'post_suspend', 'PM: suspend exit'):
            self.assertFalse(list(intervals(LOG.replace(key, 'missing'))))
