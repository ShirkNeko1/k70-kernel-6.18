# SPDX-License-Identifier: GPL-2.0-only
import unittest
from vermeer_edges import replay
from vermeer_wakes import replay as wakes
from qcril_locks import bursts


class EdgeTest(unittest.TestCase):
    def test_missing_flush(self):
        template = 'K70Retry: seq={} base=5 open=1 dirty=0 ret=0 tick=10 done={} status=0 lost=0'
        a, b = replay([template.format(6, 0), template.format(9, 30)])
        self.assertIn('unpaired', a)
        self.assertIn('gap=2', b)
        self.assertIn('to_exit_ticks=20', b)

    def test_rx_thread(self):
        lines = ['KiwiRX5 pending_ns=12 enq_ns=10',
                 'KiwiRXRun thread=5 pending_ns=12 wait=8 run=15 cpu=2',
                 'KiwiRXNext thread=5 pending_ns=12 dequeue_ns=18']
        self.assertIn('enq_to_run_ns=5 run_to_deq_ns=3', next(replay(lines)))
        lines[-1] = lines[-1].replace('thread=5', 'thread=0')
        self.assertFalse(list(replay(lines)))

    def test_stats(self):
        rows = ['K70AOSSDelta: seq=3 phase=early paired=1 records=0 rows=0',
                'K70VoteRefresh: seq=3 phase=early changed=4 drv2=0/1']
        self.assertIn('vote_mask=4', next(replay(rows)))
        self.assertFalse(list(replay(rows[::-1])))

    def test_latch(self):
        rows = wakes('PM: suspend entry\nK70Touch: ms=10 stage=latched mask=5\n'
                     'K70Touch: ms=12 stage=key firmware=1\nPM: suspend exit', '', '')
        self.assertIn('latch_to_key_ms=2', next(rows))

    def test_timeout(self):
        lines = [f'01-01 00:00:00.00{i} [0]invokeOemRilRequestRaw: serial={1104+i} length={n}'
                 for i, n in enumerate((20, 62, 38, 36, 20))]
        lines.append('01-01 00:01:00.030 QcrilOemhookMsgTunnel at TIMEOUT, reset!')
        self.assertIn('timeout_pending_tail=1108 slot=0 age_ms=60026', ' '.join(bursts(lines)))
