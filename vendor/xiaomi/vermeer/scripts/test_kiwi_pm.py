# SPDX-License-Identifier: GPL-2.0-only
"""Offline fault injection for the production HAL and PM trace decoder."""
from pathlib import Path
import subprocess
import tempfile
import unittest

if __package__:
    from .decode_kiwi_pm import decode, HANDOFF
else:
    from decode_kiwi_pm import decode, HANDOFF


def event(text, cpu=1):
    return f'worker-12 (  10) [{cpu:03}] d...  123.456789: {text}'


def wmi(stage, key=0, value=0, base=0):
    return event(f'vermeer_wmi: {stage} seq=0 id={key:#x} result={value} base={base}')


def lpass(command, rc=0, ticket=12):
    return event(f'vermeer_lpass: ticket={ticket} cmd={command:#x} result={rc}')


class KiwiPM(unittest.TestCase):
    def test_bpf_capture(self):
        report = decode([wmi('wow_request'), wmi('bpf_group', 0x86dd, 58, 86),
                         wmi('bpf_unicast', 0x800, -1, 23)])
        events = report['cycles'][0]['events']
        self.assertEqual([(e['ethertype'], e['ip_next_header'], e['captured_bytes'])
                          for e in events], [('0x86dd', 58, 86), ('0x800', -1, 23)])

    def test_posix_alarm_distinct_from_timerfd(self):
        def alarm(phase, tgid, when, notify):
            return event(f'vermeer_posix_alarm: {phase} tgid={tgid} id=4 clock=9 '
                         f'expires={when} notify={notify}')
        report = decode([alarm('create', 10, 0, 1), alarm('arm', 10, 455, 1),
                         alarm('arm', 20, 455, 0)])
        self.assertEqual(report['timerfd'], [])
        self.assertEqual([(a['phase'], a['tgid'], a['notify'], a['expires'])
                          for a in report['posix_alarms']],
                         [('create', '10', '1', '0'), ('arm', '10', '1', '455'),
                          ('arm', '20', '0', '455')])

    def test_timerfd_same_cpu_only(self):
        def timer(phase, cpu):
            return event(f'vermeer_timerfd: {phase} cookie={cpu} clock=9 creator=33 '
                         'setter=55 fd=21 value=1 interval=0', cpu)
        result = decode([timer('absolute', 2), timer('fire', 0), timer('fire', 2),
                         event('wakeup_source_activate: [timerfd] state=0x1', 2),
                         timer('notified', 2), timer('notified', 0),
                         timer('consume', 2), timer('fire', 1)])
        self.assertEqual([t['cookie'] for t in result['timerfd']], ['2'])
        self.assertEqual(result['timerfd'][0]['setter'], '55')
        self.assertEqual(result['timerfd'][0]['programmed']['mode'], 'absolute')
        self.assertEqual(result['timerfd'][0]['consumer_tgid'], '10')
        self.assertEqual(result['gaps']['timer_boundary'], 1)

    def test_awake_burst(self):
        lines = [wmi('wow_request', base=112), wmi('diag', base=42)]
        lines.extend(lpass(cmd) for cmd in HANDOFF)
        lines.append(wmi('diag', base=88))
        lines.extend(wmi('fw_wow', 0x5718, n, 100 + n) for n in range(1, 10))
        lines.extend([wmi('fw_wow', 0x5717), wmi('rx', 0x4015),
                      wmi('wow_request', 1), wmi('fw_wow', 0x5718, 1, 200)])
        report = decode(lines)
        cycle, = report['cycles']
        self.assertTrue(cycle['handoff_ok'] and cycle['threshold_seen'])
        self.assertFalse(cycle['discontinuous'])
        self.assertEqual((cycle['last_diag_before'], cycle['first_diag_after']), (42, 88))
        self.assertEqual((cycle['first_tick'], cycle['last_tick']), (101, 109))
        self.assertEqual(cycle['events'][-2]['fw'], '0x5717')
        self.assertEqual(cycle['events'][-1]['id'], '0x4015')
        self.assertEqual(report['outside'][0]['value'], 1)

    def test_missing_data_and_rollback(self):
        for fault in (lpass(HANDOFF[1], -110), lpass(HANDOFF[1], ticket=13)):
            lines = [wmi('wow_request'), lpass(HANDOFF[0]), fault,
                     lpass(HANDOFF[2]), lpass(HANDOFF[3]), wmi('unknown'),
                     wmi('fw_tail', 52, 16), wmi('fw_wow', 0x5718, 1, 5),
                     wmi('fw_wow', 0x5718, 3, 4), wmi('reject_rx', value=7)]
            cycle, = decode(lines)['cycles']
            self.assertFalse(cycle['handoff_ok'])
            self.assertTrue(cycle['discontinuous'])
            self.assertEqual(cycle['gaps'], {'fw_tail': 1, 'unknown': 1})
            self.assertEqual(cycle['events'][-1]['result'], 7)
        for line in ('# entries-in-buffer/entries-written: 1/2', 'CPU:1 [LOST EVENTS]'):
            with self.assertRaises(ValueError):
                decode([line])

    def test_hal_vote_rollback(self):
        path = Path(__file__).resolve().parents[1] / 'modules/network/wlan'
        src = (path / 'qca-wifi-host-cmn/hal/wifi3.0/hal_srng.c').read_text()
        start = src.index('void hal_vermeer_resume_writes(')
        code = r"""
#include <assert.h>
#include <stdbool.h>
#include <string.h>
struct hal_soc { int vermeer_reg_writers, active_work_cnt; };
static int kicks, count;
static const char *why;
static int atomic_cmpxchg(int *a,int from,int to) {
    int v=*a; if (v==from) *a=to; return v;
}
#define qdf_atomic_read(a) (*(a))
#define hal_vermeer_schedule_writes(h) (++kicks)
#define vermeer_wow_stage(s,i,r,d) do { why=s; count=r; } while (0)
""" + src[start:src.index('#else', start)] + r"""
int main(void) {
    struct hal_soc h={2,0};
    assert(!hal_vermeer_pause_writes(&h));
    assert(!strcmp(why,"reject_writers") && count==2 && h.vermeer_reg_writers==2);
    h.vermeer_reg_writers=0; h.active_work_cnt=4;
    assert(!hal_vermeer_pause_writes(&h));
    assert(!strcmp(why,"reject_hal_work") && count==4 && !h.vermeer_reg_writers);
    assert(kicks==1);
    h.active_work_cnt=0;
    assert(hal_vermeer_pause_writes(&h) && h.vermeer_reg_writers==-1);
    hal_vermeer_resume_writes(&h);
    assert(kicks==2 && !h.vermeer_reg_writers);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'test'
            subprocess.run(['cc', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_hdd_rollback(self):
        path = Path(__file__).resolve().parents[1] / 'modules/network/wlan'
        src = (path / 'qcacld-3.0/core/hdd/src/wlan_hdd_driver_ops.c').read_text()
        start = src.index('err = hif_bus_suspend(hif_ctx);', src.index('static int __wlan_hdd_bus_suspend('))
        end = src.index('/*', src.index('goto resume_dal;', start))
        code = r"""
#include <errno.h>
#include <assert.h>
#include <string.h>
static const char *reason;
static int value;
#define hif_bus_suspend(h) (fault==1 ? -EBUSY : 0)
#define ucfg_pmo_core_txrx_suspend(p) (fault==2 ? -EBUSY : 0)
#define qdf_status_to_os_return(s) (s)
#define cdp_rx_get_pending(s) (fault==3 ? 17 : 0)
#define ucfg_dp_dal_notify_suspend(s) 0
#define QDF_IS_STATUS_ERROR(s) (s)
#define hif_try_prevent_ep_vote_access(h) 0
#define hdd_debug(...)
#define hdd_err(...)
#define vermeer_wow_stage(s,i,v,d) do {reason=s; value=v;} while (0)
static int suspend(int fault) {
    int err,status,pending;
""" + src[start:end] + r"""
    return 0;
resume_dal:
    assert(0);
resume_txrx:
    assert(fault==3 && value==17 && !strcmp(reason,"reject_rx"));
    return err;
resume_hif:
    assert(fault==2 && value==-EBUSY && !strcmp(reason,"reject_txrx"));
    return err;
resume_pmo:
    assert(fault==1 && value==-EBUSY && !strcmp(reason,"reject_hif"));
    return err;
}
int main(void) {
    assert(!suspend(0) && !reason);
    for (int i=1;i<=3;i++) assert(suspend(i)==-EBUSY);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'test'
            subprocess.run(['cc', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_clock_change_and_release(self):
        def timer(phase):
            return event(f'vermeer_timerfd: {phase} cookie=23 clock=0 creator=77 '
                         'setter=99 fd=7 value=1 interval=0')

        def ws(num, active, generation=5):
            return event(f'vermeer_timerfd_ws: id={num} active={active} generation={generation}')

        result = decode([timer('clock_change'), ws(12, 1), timer('notified'),
                         ws(13, 1), ws(12, 0, 4), timer('consume_cancel'), ws(12, 0)])
        self.assertTrue(result['timerfd'][0]['cancelled'])
        first, second = result['wake_locks']
        self.assertEqual(first['setter'], '99')
        self.assertEqual(first['cause'], 'clock_change')
        resumed = decode([timer('resume_change'), ws(12, 1), timer('notified'), ws(12, 0)])
        self.assertEqual(resumed['wake_locks'][0]['cause'], 'resume_change')
        self.assertIn('end', first)
        self.assertNotIn('end', second)
        self.assertNotIn('setter', second)
        self.assertEqual(result['gaps'], {'unmatched_release': 1, 'open_hold': 1})

    def test_first_probe(self):
        seq = [HANDOFF[0], HANDOFF[-1]] + HANDOFF
        result = decode([wmi('wow_request')] + [lpass(cmd) for cmd in seq])
        self.assertTrue(result['cycles'][0]['handoff_ok'])
