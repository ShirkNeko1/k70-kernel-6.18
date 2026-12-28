# SPDX-License-Identifier: GPL-2.0-only
import unittest

from qcril_identity import identities, metadata
from qcril_locks import deadline_models
from vermeer_v34 import replay


class Diagnostics(unittest.TestCase):
    def test_ex(self):
        lines = [f'01-01 00:00:00.00{i} [0]invokeOemRilRequestRaw: serial={100+i} length={n}'
                 for i, n in enumerate((20, 62, 38, 36, 20))]
        tag = '01-01 00:00:00.003 12 13 D MirilMsgTunnelIfaceManager: sendOemRilRequestRawEx, '
        a = tag + 'packageName = private, sub = 0'
        b = tag + 'requestId = 100, msgId = 78'
        data = list(metadata([a, b]))
        self.assertNotIn('private', str(data))
        self.assertIn('ex_candidate=100/78', next(identities(lines, data)))
        self.assertFalse(list(metadata([a, b.replace('12 13', '12 14')])))
        self.assertIn('ex_candidate=ambiguous', next(identities(lines, data + data)))
        self.assertIn('ex_candidate=ambiguous', next(identities(lines + [lines[-1]], data)))

    def test_timeout(self):
        lines = """01-01 01:00:00.000 [0]invokeOemRilRequestRaw: serial=20 length=20
01-01 01:00:00.001 acquireWakeLockInternal: lock=3 QcrilOemhookMsgTunnel
01-01 01:00:05.001 acquireWakeLockInternal: lock=3 QcrilOemhookMsgTunnel
01-01 01:01:05.003 QcrilOemhookMsgTunnel at TIMEOUT, reset!
01-01 01:01:05.005 releaseWakeLockInternal: lock=3 QcrilOemhookMsgTunnel""".splitlines()
        self.assertIn('prior_marker_1s=1 deadline_fit_1s=last', next(deadline_models(lines)))
        lines.insert(2, '01-01 01:00:01.000 oemHookRawResponse: serial no: 20 error: 0')
        self.assertFalse(list(deadline_models(lines)))

    def test_modes(self):
        def sync(t):
            return [f'K70LPM: sync={t} row={i} name={i}/{i} count=0/0 ticks=0/{t}'
                    for i in range(4)] + [f'K70FreqSync: qmp=1 names=0 start={t}']
        rows = list(replay(sync(10) + sync(15)))
        self.assertEqual(sum('ticks_delta=5' in r for r in rows), 4)
        self.assertNotIn('delta=', str(list(replay(sync(10) + sync(12)[1:] + sync(15)))))

    def test_rx(self):
        for i in range(6):
            row = (f'KiwiRXPrior thread={i} pending_ns=15 delay_ns=12 start=10 end=20 '
                   'rq_ns=8 exec_ns=2 switches=1 current_start=25')
            self.assertIn('overlap_ns=5', next(replay([row])))
            self.assertFalse(list(replay([row.replace('end=20', 'end=30')])))

    def test_sources(self):
        lines = ['rpmh drv0: K70RSCBind: drv=2 domain=cluster',
                 'K70Retry: seq=3 source=genpd dev=drv0 dirty=0 ret=0',
                 'K70RSCState: seq=3 bcm=MC0 wake=1 cmd=0/0x100/0x10100',
                 'K70Time: ms=3 usb_online=0',
                 'K70DRV: seq=5 phase=early counter=1 ticks=0 off=0x1f0 words='
                 + '0'*16 + '200007c2' + '0'*136]
        a, b, _, d = replay(lines)
        self.assertIn('domain=cluster', a)
        self.assertIn('issued_complete=00/10/11', b)
        self.assertIn('usb=0 seq=5 phase=early drv2=200007c2(0,1986)', d)

    def test_ddr_record(self):
        from vermeer_v34 import compare_records
        a = ('counter=10 soc=0x48 ddr=0xb8 ack_soc=0x48 ack_ddr=0xb8\n'
             'off=0x88 type=0x726464 count=1 entered=2 exited=3 accumulated=1\n')
        b = a.replace('counter=10', 'counter=20').replace('accumulated=1', 'accumulated=4')
        self.assertIn('accumulated_ticks=3', compare_records(a, b))
        self.assertIn('unverified', compare_records(a, b))
        self.assertEqual(compare_records(b, a), 'ddr_record=unpaired')
        self.assertEqual(compare_records(a, b + b), 'ddr_record=unpaired')

    def test_wake_fields(self):
        from vermeer_wakes import replay as wakes
        events = ('K70Alarm: ms=100 delta_us=20000 type=1 source=timerfd cookie=2 '
                  'setter=10 uid=1000 reject=1 expires_ns=119000000\n'
                  'K70Touch: ms=234 stage=key firmware=0 key=354 last_irq_ns=231000000 hold_ms=1000')
        rows = list(wakes(events, '', ''))
        self.assertIn('due_ms=119', rows[0])
        self.assertIn('last_irq_age_ms=3', rows[1])
