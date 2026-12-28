# SPDX-License-Identifier: GPL-2.0-only
import unittest

from qcril_locks import report

RADIO = """01-01 23:59:23.334 [0]invokeOemRilRequestRaw: serial=1109 length=20 private
01-01 23:59:58.538 [1]invokeOemRilRequestRaw: serial=1120 length=40
01-01 23:59:58.540 oemHookRawResponse: serial no: 1120 error: 0""".splitlines()
POWER = """01-01 23:59:23.333 - ACQ QcrilOemhookMsgTunnel (partial)
01-02 00:00:58.570 - REL QcrilOemhookMsgTunnel""".splitlines()


class RadioLocks(unittest.TestCase):
    def test_missing(self):
        rows = list(report(RADIO, POWER))
        self.assertIn('since_request_ms=60032 since_response_ms=60030 pending_at_release=1109', rows[0])
        self.assertIn('pending20=0/1109 age_ms=', rows[0])
        self.assertIn('request_delta_from_60s_ms=32', rows[0])
        self.assertIn('unpaired_serial=1109 slot=0 length=20', rows[1])
        self.assertNotIn('private', str(rows))

    def test_late_and_overlap(self):
        late = '01-02 00:00:59.000 oemHookRawResponse: serial no: 1109 error: -1'
        rows = list(report(RADIO + [late], [POWER[0]] + POWER))
        self.assertEqual(len(rows), 1)
        self.assertIn('overlapping_acquisitions=2', rows[0])

    def test_boot_burst(self):
        from qcril_locks import bursts
        lines = [f'01-01 23:59:59.00{i} [0]invokeOemRilRequestRaw: serial={i} length={n}'
                 for i, n in enumerate((20, 62, 38, 36, 20))]
        self.assertIn('no_response_in_log', list(bursts(lines))[-1])
        self.assertFalse(list(bursts(lines[:-1] + [lines[-1].replace('[0]', '[1]')])))
        response = '01-02 00:01:00.004 oemHookRawResponse: serial no: 4 error: 0'
        self.assertIn('delay_ms=61000', list(bursts(lines + [response]))[-1])
        fail = '01-02 00:00:00.100 oemHookRawRequest remote error serial=4 private'
        self.assertIn('remote_error', list(bursts(lines + [fail]))[-1])
        self.assertNotIn('private', str(list(bursts(lines + [fail]))))
        self.assertIn('tunnel_timeout_marker', next(bursts([
            '01-02 00:00:01.100 QcrilOemhookMsgTunnel WAKE_LOCK_TIMEOUT  mRequestList=1'])))

    def test_object_rearm(self):
        from qcril_locks import object_windows
        lines = """12-28 22:30:25.479 [0]invokeOemRilRequestRaw: serial=1111 length=20
12-28 22:30:25.483 acquireWakeLockInternal: lock=1, tag="QcrilOemhookMsgTunnel"
12-28 22:32:17.575 acquireWakeLockInternal: lock=2, tag="QcrilOemhookMsgTunnel"
12-28 22:32:17.582 [0]invokeOemRilRequestRaw: serial=1137 length=52
12-28 22:32:17.584 releaseWakeLockInternal: lock=2 [QcrilOemhookMsgTunnel]
12-28 22:32:17.585 acquireWakeLockInternal: lock=1, tag="QcrilOemhookMsgTunnel"
12-28 22:33:17.609 releaseWakeLockInternal: lock=1 [QcrilOemhookMsgTunnel]""".splitlines()
        row, = object_windows(lines)
        self.assertIn('acquires=2 last_acq_ms=60024 delta60_ms=24 nearby_slots=0', row)
        self.assertIn('outstanding20=0/1111', row)
        lines.insert(-1, '12-28 22:32:18.002 oemHookRawResponse: serial no: 1111 error: 0')
        self.assertNotIn('outstanding20', next(object_windows(lines)))

    def test_timeout_trace(self):
        from qcril_locks import timeout_trace
        rows = """12-28 22:30:25.477 onHookSend, msg_id = 75, phoneId = 0
12-28 22:30:25.479 [0]invokeOemRilRequestRaw: serial=1111 length=20 private
12-28 22:30:25.483 acquireWakeLockInternal: lock=1, tag="QcrilOemhookMsgTunnel"
12-28 22:30:27.483 acquireWakeLockInternal: lock=1, tag="QcrilOemhookMsgTunnel"
12-28 22:31:27.522 releaseWakeLockInternal: lock=1 [QcrilOemhookMsgTunnel]
12-28 22:31:27.530 oemHookRawResponse: serial no: 1111 error: 0""".splitlines()
        text = ' '.join(timeout_trace(rows))
        for tag in ('nearby_msg_id=75', 'prior_deadline_delta_ms=-58000',
                    'prior_deadline_delta_ms=39', 'response_error=0'):
            self.assertIn(tag, text)
        self.assertNotIn('timeout_marker', text)
        self.assertNotIn('private', text)
        self.assertIn('nearby_msg_id=unknown', next(timeout_trace(rows[1:])))

    def test_overlapping_captures(self):
        from qcril_locks import merge_radio, tail_timeline
        lines = [f'01-01 23:59:59.00{i} [0]invokeOemRilRequestRaw: serial={1104+i} length={n}'
                 for i, n in enumerate((20, 62, 38, 36, 20))]
        lines += ['01-02 00:00:00.001 acquireWakeLockInternal: lock=1, tag="QcrilOemhookMsgTunnel"',
                  '01-02 00:01:00.055 releaseWakeLockInternal: lock=1 [QcrilOemhookMsgTunnel]']
        self.assertEqual(merge_radio(lines[:5], lines[3:]), lines)
        with self.assertRaises(ValueError):
            merge_radio(lines[:5], lines[4:])
        self.assertIn('near_60s_tail=1108', next(tail_timeline(lines)))
        lines.insert(-1, '01-02 00:00:00.011 oemHookRawResponse: serial no: 1108 error: 0')
        self.assertEqual(list(tail_timeline(lines)), [])

    def test_two_deadlines(self):
        from qcril_locks import deadline_models
        lines = """01-01 01:00:00.000 [0]invokeOemRilRequestRaw: serial=1108 length=20
01-01 01:00:00.001 acquireWakeLockInternal: lock=3, tag="QcrilOemhookMsgTunnel"
01-01 01:00:15.001 acquireWakeLockInternal: lock=3, tag="QcrilOemhookMsgTunnel"
01-01 01:01:15.008 releaseWakeLockInternal: lock=3 [QcrilOemhookMsgTunnel]""".splitlines()
        self.assertIn('first_delta_ms=15007 last_delta_ms=7', next(deadline_models(lines)))
        self.assertFalse(list(deadline_models([lines[0], lines[2], lines[3]])))
