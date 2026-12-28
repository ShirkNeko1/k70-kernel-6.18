# SPDX-License-Identifier: GPL-2.0-only
import unittest

from msf_locks import report, power_events

EVENTS = """01-01 23:59:59.000 +wake_lock=u0a123:"*walarm*:com.tencent.mobileqq:MSF_1"
01-01 23:59:59.020 +tmpwhitelist=u0a123:"id com.tencent.mobileqq:MSF_1"
01-01 23:59:59.025 +wake_lock=u0a123:"MSF:WakeLock:kernel"
01-02 00:00:09.000 -tmpwhitelist=u0a123:"id com.tencent.mobileqq:MSF_1"
01-02 00:00:14.025 -wake_lock=u0a123:"MSF:WakeLock:kernel"
"""


class MsfLocks(unittest.TestCase):
    def test_midnight(self):
        row = next(report(EVENTS.splitlines()))
        self.assertIn('held_ms=15000 walarm_before_ms=25 after_allowlist_ms=5025', row)
        self.assertNotIn('u0a123', row)
        self.assertNotIn('walarm', next(report(EVENTS.replace('u0a123', 'other', 1).splitlines())))

    def test_reset(self):
        lines = EVENTS.splitlines()
        for marker in ['01-02 00:00:10.000 RESET:TIME:', lines[2], lines[0]]:
            self.assertFalse(list(report(lines[:3] + [marker] + lines[3:])))

    def test_power_recovers_missing_start(self):
        power = """01-01 23:59:59.025 - 10123 (com.tencent.mobileqq) - ACQ MSF:WakeLock:kernel (partial)
01-02 00:00:14.025 - 10123 (com.tencent.mobileqq) - REL MSF:WakeLock:kernel"""
        battery = EVENTS.splitlines()
        del battery[2]
        self.assertEqual(list(report(power_events(battery, power.splitlines()))),
                         list(report(EVENTS.splitlines())))
        with self.assertRaises(ValueError):
            list(power_events(['01-01 23:59:59.000 RESET:TIME:'], []))

    def test_distinct_alarm_id(self):
        rows = list(report(EVENTS.replace('MSF_1', 'MSF_2', 1).splitlines()))
        self.assertNotIn('after_allowlist_ms', rows[0])

    def test_tcp_candidate(self):
        from msf_locks import with_wlan
        log = """PM: suspend entry
[15:59:58.929000] kiwi_v2: WLAN triggered wakeup: BPF_ALLOW (39) (System Suspend)
K70Wake eth=800 proto=6 group=0 svc=8080
K70FastMC: seq=1
PM: suspend exit"""
        rows = list(report(EVENTS.splitlines()))
        self.assertIn('wlan_tcp_candidate=8080 before_ms=96', next(with_wlan(rows, log, 480)))
        self.assertIn('wlan_candidates=2', next(with_wlan(rows, log * 2, 480)))
        self.assertEqual(rows, list(with_wlan(rows, log, 0)))

    def test_network_evidence(self):
        from msf_locks import tcp_wakes
        from test_wake_sources import LOG, NET
        kernel = LOG.replace('K70FastMC', 'K70Wake eth=800 proto=6 group=0 svc=8080\nK70FastMC')
        owners = 'package:com.tencent.mobileqq uid:10003'
        self.assertEqual(next(tcp_wakes(kernel, 480, NET, owners))[2], 'qq_single')
        self.assertEqual(next(tcp_wakes(kernel, 480, NET * 2, owners))[2], 'qq_multiple')
        self.assertEqual(next(tcp_wakes(kernel, 480, '', owners))[2], 'none')
        self.assertEqual(next(tcp_wakes(kernel * 2, 480, NET, owners))[2], 'ambiguous_or_other')
        owners += '\npackage:other uid:10003'
        self.assertEqual(next(tcp_wakes(kernel, 480, NET, owners))[2], 'ambiguous_or_other')

    def test_socket_window(self):
        from msf_locks import socket_candidates
        from test_wake_sources import LOG
        owners = 'package:com.tencent.mobileqq uid:10003'
        wake = 'K70Wake eth=800 proto=6 group=0 svc=8080 icmp6=-1 len=148 flags=24 payload=112'
        packet = 'K70TCP: uid=10003 flags=24 payload=112\n'
        block = LOG.replace('K70FastMC', wake + '\nK70FastMC') + '\n'
        rows = list(socket_candidates(block + block + packet, owners))
        self.assertIn('candidate=none', rows[0])
        self.assertIn('candidate=qq', rows[1])
        self.assertIn('ambiguous', next(socket_candidates(
            block + packet + packet.replace('10003', '10004'), owners)))
        self.assertIn('candidate=none', next(socket_candidates(
            block + packet.replace('112', '111'), owners)))

        current = block.replace('8080', '443') + 'K70DRV: seq=4 phase=early counter=1\n'
        sample = packet.strip() + ' port=443 seq=4 boot_ms=323000\n'
        self.assertIn('tcp443_socket_candidate=qq', next(socket_candidates(current + sample, owners)))
        for bad in (sample.replace('seq=4', 'seq=2'), sample.replace('443', '8080'), packet):
            self.assertIn('candidate=none', next(socket_candidates(current + bad, owners)))

    def test_power_without_history(self):
        from msf_locks import power_events
        events = ['12-28 22:35:15.801 - 10298 (com.tencent.mobileqq) - ACQ MSF:WakeLock:kernel',
                  '12-28 22:35:30.810 - 10298 (com.tencent.mobileqq) - REL MSF:WakeLock:kernel']
        self.assertIn('held_ms=15009', next(report(power_events([], events))))

    def test_rx_clock(self):
        from msf_locks import socket_candidates, with_wlan
        from test_wake_sources import LOG
        owners = 'package:com.tencent.mobileqq uid:10003'
        wake = 'K70Wake eth=800 proto=6 group=0 svc=8080 icmp6=-1 len=148 flags=24 payload=112 boot_ms=1000'
        block = LOG.replace('K70FastMC', wake + '\nK70FastMC') + '\nK70DRV: seq=4 phase=early counter=1\n'
        rx = 'K70TCP: uid=10003 flags=24 payload=112 port=8080 seq=4 boot_ms=1004 state=1 queued=256\n'
        result = next(socket_candidates(block + rx, owners))
        self.assertIn('first_rx_ms=4', result)
        self.assertIn('tcp_state=1 rmem_bytes=256', result)
        row = '12-28 ' + result.split()[0] + ' MSF:WakeLock:kernel held_ms=500'
        self.assertIn('preceding_qq_tcp=8080 gap_ms=0', next(with_wlan([row], block+rx, 0, '', owners)))
        for bad in ('999', '2001'):
            self.assertIn('candidate=none', next(socket_candidates(block + rx.replace('1004', bad), owners)))

    def test_unknown_is_separate(self):
        from msf_locks import socket_candidates, with_wlan
        from test_wake_sources import LOG
        wake = 'K70Wake eth=800 proto=6 group=0 svc=443 icmp6=-1 len=85 flags=24 payload=31 boot_ms=1000'
        block = LOG.replace('K70FastMC', wake + '\nK70FastMC') + '\nK70DRV: seq=4 phase=early counter=1\n'
        block += 'K70TCP: uid=10003 flags=24 payload=31 port=443 seq=4 boot_ms=1004\n'
        other = 'package:com.miui.voiceassist uid:10003'
        self.assertIn('package=com.miui.voiceassist', next(socket_candidates(block, other)))
        owner = 'package:com.tencent.mobileqq uid:10003'
        unknown = block.replace('System Suspend', 'unknown')
        self.assertTrue(next(socket_candidates(unknown, owner)).startswith('unconfirmed_mode '))
        row = '12-28 16:00:00.010 MSF:WakeLock:kernel held_ms=500'
        self.assertNotIn('preceding_qq_tcp', next(with_wlan([row], unknown, 0, '', owner)))
