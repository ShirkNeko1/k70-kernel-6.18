# SPDX-License-Identifier: GPL-2.0-only
import unittest
from qcril_identity import identities, metadata
from vermeer_edges import replay
from vermeer_rsc import observations


class TraceTests(unittest.TestCase):
    def test_tail(self):
        lines = [f'01-01 00:00:00.00{i} [0]invokeOemRilRequestRaw: serial={1107+i} length={n}'
                 for i, n in enumerate((20, 62, 38, 36, 20))]
        sample = '01-01 00:00:00.004 QtiOemHookAidl serial=1111 msg_id=92 514f454d484f4f4b0100000004000000deadbeef'
        data = list(metadata([sample]))
        self.assertNotIn('deadbeef', str(data))
        self.assertIn('serial_msg_id=92 oem_id=unknown header_id=1', next(identities(lines, data)))
        self.assertIn('serial_msg_id=ambiguous', next(identities(lines, data + [data[0].replace('92', '91')])))
        self.assertIn('serial_msg_id=unknown', next(identities(lines, [data[0].replace('1111', '1108')])))

    def test_sync(self):
        fmt = 'K70FreqSync: qmp=1 modes=19 names=0 counts=0 durations=0x2 lpm={} freq=4 start={} end={}'
        a, b = fmt.format(10, 1, 2), fmt.format(16, 11, 12)
        self.assertIn('lpm_delta=6', ' '.join(observations([a, a, b])))
        self.assertNotIn('delta=', ' '.join(observations([b, a])))
        self.assertNotIn('delta=', ' '.join(observations([a, 'K70FreqSync: err=-1', b])))

    def test_rx(self):
        rows = ['KiwiRXCheck thread=2 pending_ns=14 wait=5 run=3 post=11',
                'KiwiRX2 pending_ns=14 enq_ns=10',
                'KiwiRXBatch thread=2 pending_ns=14 prev_end=4 post=11 rq_ns=3 exec_ns=1 switches=1',
                'KiwiRXRun thread=2 pending_ns=14 wait=5 run=16 cpu=2',
                'KiwiRXNext thread=2 pending_ns=14 dequeue_ns=17']
        self.assertIn('post_to_run_ns=5', next(replay(rows)))
        rows[2] = rows[2].replace('thread=2', 'thread=5')
        self.assertNotIn('post_to_run_ns=', next(replay(rows)))

    def test_gate(self):
        rows = ['KiwiFast 3 LPASS cmd=0xc0000000 seq=3 sent=1 retry=0 ret=0 begin_ns=10 end_ns=20',
                'K70LinkEdge: ticket=3 stage=enabled begin=22 end=24']
        self.assertIn('rpc_to_gate_ns=2', ' '.join(observations(rows)))
