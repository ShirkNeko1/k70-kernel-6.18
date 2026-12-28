# SPDX-License-Identifier: GPL-2.0-only
import unittest

from wake_sources import report, radio

LOG = """PM: suspend entry
[16:00:00.000000] kiwi_v2: WLAN triggered wakeup: BPF_ALLOW (39) (System Suspend)
K70FastMC: seq=1
PM: suspend exit"""
NET = ('WakeupEvent(00:00:00.200, wlan0, uid: 10003, eth=0x800, ipNxtHdr=6, '
       'srcIp=192.0.2.1, dstIp=192.0.2.2, srcPort=8080)\n')


class Sources(unittest.TestCase):
    def test_candidates(self):
        owners = 'package:a uid:10003\npackage:b uid:10003'
        row = next(report(LOG, NET, owners))
        self.assertIn('single', row)
        self.assertIn('a,b', row)
        self.assertNotIn('192.0', row)
        self.assertIn('multiple', next(report(LOG, NET * 2, owners)))
        self.assertIn('overlap', next(report(LOG * 2, NET, owners)))
        self.assertIn('none', next(report(LOG, NET, owners, limit=120)))
        self.assertIn('total=0', next(report(LOG.replace('System', 'RTPM'), NET, owners)))
        header = 'K70Wake eth=800 proto=6 group=0 svc=443\n'
        self.assertIn('none', next(report(header + LOG.replace('PM: suspend entry', ''), NET, owners)))

    def test_tcp_services(self):
        for port in ('443', '8080', '14000'):
            log = LOG.replace('K70FastMC', f'K70Wake eth=800 proto=6 group=0 svc={port} icmp6=-1\nK70FastMC')
            row = next(report(log, NET.replace('8080', port), 'package:app uid:10003'))
            self.assertIn(f'10003/6/{port}', row)
            self.assertIn('app', row)

    def test_tcp_payload(self):
        for flags, size, kind in [(16, 0, 'ack-only'), (16, 32, 'data'),
                                  (17, 0, 'control'), (-1, -1, None)]:
            header = ('K70Wake eth=800 proto=6 group=0 svc=8080 icmp6=-1 '
                      f'len=54 flags={flags} payload={size}\n')
            log = LOG.replace('K70FastMC', header + 'K70FastMC')
            row = next(report(log, NET, 'package:app uid:10003'))
            self.assertIn('app', row)
            if kind:
                self.assertIn('tcp=' + kind, row)
            else:
                self.assertNotIn('tcp=', row)

    def test_socket_hint(self):
        from wake_sources import tcp_inventory
        raw = ['0: local 0000000000000000FFFF000001020304:36B0 01 x x x 10003',
               '1: local 00000000:01BB 08 x x x 10004']
        self.assertEqual(list(tcp_inventory(raw)), [('800', '14000', '10003')])
        log = LOG.replace('K70FastMC', 'K70Wake eth=800 proto=6 group=0 svc=14000\nK70FastMC')
        row = next(report(log, '', 'package:app uid:10003', sockets='800 14000 10003'))
        self.assertIn('none', row)
        self.assertIn('socket-only=10003/app', row)

    def test_radio(self):
        rows = list(radio("""23:59:58.000 acquireWakeLockInternal: lock=1 QcrilOemhookMsgTunnel
23:59:59.000 acquireWakeLockInternal: lock=1 QcrilOemhookMsgTunnel
23:59:59.990 [0]invokeOemRilRequestRaw: serial=12
00:00:00.005 oemHookRawResponse: serial no: 12 error: 0
00:00:59.000 releaseWakeLockInternal: lock=1 QcrilOemhookMsgTunnel"""))
        self.assertIn('response_ms=15', rows[0])
        self.assertIn('held_s=61.000 last_s=60.000', rows[1])
        self.assertIn("pending_at_release=0 since_response_ms=58995", rows[1])
