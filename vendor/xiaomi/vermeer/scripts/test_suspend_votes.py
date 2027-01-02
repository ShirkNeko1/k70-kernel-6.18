# SPDX-License-Identifier: GPL-2.0-only
import unittest

from suspend_votes import psci_evidence, report

LATE = 'K70DRV: seq=7 phase=late counter=1 ticks=1 off=0x1f0 words=' + '00000000' * 20
EARLY = LATE.replace('late', 'early').replace('counter=1', 'counter=3')[:-8] + 'deaddead'
LOG = f'PM: suspend entry (s2idle)\n{LATE}\n{EARLY}\nK70FastMC: seq=5 handoff=1 idle=1\nPM: suspend exit'


class SuspendVotes(unittest.TestCase):
    def test_firmware_activity(self):
        from suspend_votes import firmware_activity
        log = """K70Boundary: phase=late type=0x64736f61 count=9 ticks=1 entered=1 exited=2 now=100
K70Boundary: phase=early type=0x64736f61 count=64 ticks=500 entered=600 exited=900 now=19200100
K70DSPState: phase=enter item=613 counter=120 count=8 entered=1 exited=2 ticks=1
K70DSPState: phase=exit item=613 counter=19200120 count=38 entered=300 exited=400 ticks=101"""
        rows = list(firmware_activity(log, 150, 19200000, 1))
        self.assertEqual(rows, ['  firmware=aosd entries=55 rate_hz=55.00 cpu_d4=1',
                                '  firmware=adsp_island entries=30 rate_hz=30.00 cpu_d4=1'])
        self.assertFalse(list(firmware_activity(log, 90, 19200000, 1)))
        self.assertFalse(list(firmware_activity(log + '\n' + log, 150, 19200000, 1)))
        for bad in ('count=7', 'entered=0', 'err=-11'):
            broken = log.replace('entered=300' if bad == 'entered=0' else 'count=38', bad)
            self.assertEqual(list(firmware_activity(broken, 150, 19200000, 1)), rows[:1])

    def test_unchanged_sleep_record(self):
        from suspend_votes import firmware_activity
        row = 'K70Boundary: phase={} type=0x64736f61 count=9 ticks=10 entered=10 exited=20 now={}'
        log = row.format('late', 100) + '\n' + row.format('early', 19200020)
        def read(data):
            return next(firmware_activity(data, 150, 19200000, 1))
        self.assertEqual(read(log), '  firmware=aosd entries=0 rate_hz=unknown cpu_d4=1 '
                         'record=unchanged last_exit_age_ms=1000.0')
        self.assertIn('last_exit_age_ms=unknown', read(log.replace('exited=20', 'exited=0')))
        for field in ('ticks=10', 'entered=10', 'exited=20'):
            self.assertNotIn('unchanged', read(log.replace(field, field.split('=')[0] + '=9', 1)))

    def test_aosd_publication_outside_window(self):
        from suspend_votes import firmware_activity
        log = """K70Boundary: phase=late type=0x64736f61 count=9 ticks=10 entered=10 exited=20 now=100
K70Boundary: phase=early type=0x64736f61 count=10 ticks=60 entered=120 exited=170 now=200"""
        for old, new in [('ticks=60', 'ticks=111'), ('entered=120', 'entered=50'),
                         ('exited=170', 'exited=201'), ('count=10', 'count=9'),
                         ('ticks=60', 'ticks=59'), ('exited=20 now', 'exited=8 now')]:
            row = next(firmware_activity(log.replace(old, new), 110, 190, 1))
            self.assertIn('rate_hz=unknown', row)
            self.assertIn('record=unattributed', row)
        self.assertIn('rate_hz=192000.00', next(firmware_activity(log, 110, 190, 1)))

    def test_handoff(self):
        from suspend_votes import handoff_evidence
        log = 'K70Banks: seq=1 on=1 expected=0x7/0x3 pre=0x3/0x7 post=0x3/0x5 busy=0/0'
        self.assertEqual(next(handoff_evidence(log)),
                         '  banks_seq=1 missing=0x4/0x0 extra=0x0/0x4 changed=0x0/0x2 busy=0x0/0x0')
        self.assertIn('changed=unknown', next(handoff_evidence(log.replace('on=1', 'on=0'))))
        self.assertIn('invalid', next(handoff_evidence(log.replace('0x7', 'bad'))))

    def test_resume_cancel(self):
        from suspend_votes import resume_cancel
        log = """K70TCS: seq=7 dirty=1 ret=0
K70TCSClock: seq=7 paired=1 entry=1 flush=20 exit=300 post=400
K70RSCOn: seq=7 flush=20 on=80 valid=0xfff
K70TimerPending: id=3 gen=2 cookie=4 clock=0 creator=5 setter=5 fd=6 canceled=1 resume_work=1 tick=272 age_ms=0 offsets=1 repeat=0 real_delta_ns=100 boot_delta_ns=100
Abort: Pending Wakeup Sources: [timerfd]"""
        self.assertIn('after_on_us=10.0 wall_step_ns=0 same_attempt_abort=1', next(resume_cancel(log)))
        retry = ('K70Retry: report=7 seq=6 base=5 open=1 dirty=1 ret=0 tick=2 done=0 source=genpd\n'
                 'K70RSCOn: seq=6 flush=2 on=5 valid=0xfff\n')
        self.assertIn('on_seq=6', next(resume_cancel(retry + log.replace('tick=272', 'tick=10'))))
        self.assertFalse(list(resume_cancel(retry + log.replace('tick=272', 'tick=21'))))
        for bad in ('on=290', 'on=10'):
            self.assertFalse(list(resume_cancel(log.replace('on=80', bad))))
        self.assertFalse(list(resume_cancel(log.replace('repeat=0', 'repeat=1'))))
        self.assertFalse(list(resume_cancel(log.replace('seq=7 flush', 'seq=9 flush'))))

    def test_cpuss_raw(self):
        from suspend_votes import cpuss_raw_evidence

        a = 'K70CPUSSRaw: seq=3 phase=late counter=1 mask=0x183 c4=1/3/0/0/0/0/0/5 d4=2'
        b = 'K70CPUSSRaw: seq=3 phase=early counter=4 mask=0x183 c4=2/3/0/0/0/0/0/1 d4=5'
        self.assertEqual(list(cpuss_raw_evidence(a + '\n' + b)),
                         ['  cpuss_raw seq=3 enable=unknown cpu0_c4=1 cpu1_c4=unchanged '
                          'cpu7_c4=reset_or_wrap d4=3'])
        for bad in (a, a + b.replace('seq=3', 'seq=2'), a + b.replace('183', '181')):
            self.assertEqual(list(cpuss_raw_evidence(bad)), ['  cpuss_raw=unpaired'])

    def test_cpuss(self):
        a = ('K70CPUSS: seq=4 phase=late counter=1 cfg_rc=0/0 cfg=8/4 '
             'd4=4 d4_ticks=100 cpu_mask=0xff c4_sum=3')
        b = a.replace('late', 'early').replace('counter=1', 'counter=3').replace(
            'd4=4', 'd4=6').replace('ticks=100', 'ticks=99')

        def parse(pair):
            return list(report('PM: suspend entry\n' + pair + '\nPM: suspend exit'))[1]

        pair = a + '\n' + b
        self.assertEqual(parse(pair), '  cpuss seq=4 cpu_mask=0xff d4=2 d4_ticks=reset_or_wrap c4_sum=0')
        self.assertEqual(parse(pair.replace('0/0', '-1/-1').replace('0xff', '0')),
                         '  cpuss=unavailable')
        for bad in (a, pair.replace('seq=4', 'seq=5', 1), pair.replace('0xff', '0', 1)):
            self.assertEqual(parse(bad), '  cpuss=unpaired')

    def test_ddr_publication(self):
        from suspend_votes import publication_intervals

        a = 'K70DDRSync: seq=3 ret=0 modes=19 counts=0 lpm=0 freq=200 start=300 end=400'
        b = 'K70DDRSync: seq=5 ret=0 modes=19 counts=0 lpm=0 freq=19400 start=19500 end=19600'
        self.assertEqual(list(publication_intervals(a + '\n' + b)),
                         ['ddr_interval seq=3/5 elapsed_ms=1.000 freq_ms=1.000 lpm_ms=0.000'])
        for bad in (b.replace('19 ', '18 '), 'K70DDRSync: seq=4 ret=-11\n' + b, a):
            self.assertFalse(list(publication_intervals(a + '\n' + bad)))

    def test_genpd_on(self):
        from suspend_votes import genpd_evidence

        log = """K70TCS: seq=9 dirty=1 ret=0
K70TCSClock: seq=9 paired=1 entry=1 flush=20 exit=300 post=400
K70Retry: report=9 seq=9 base=8 open=1 dirty=1 ret=0 tick=20 done=300 status=0 lost=0 source=genpd
K70RSCOn: seq=9 flush=20 on=210 solver_cfg=0x1000000/0x1000000 valid=0xfff issued=0x100 complete=0"""
        from suspend_votes import collapse_window
        window = log + """
K70CPUSSRaw: seq=3 phase=late counter=1 mask=0x1ff c4=1/1/1/1/1/1/1/1 d4=6
K70CPUSSRaw: seq=3 phase=early counter=302 mask=0x1ff c4=1/1/1/1/1/1/1/1 d4=8
K70AOSSDelta: phase=early seq=3 paired=1 records=0x0 rows=0x0 off=0x1f0 tick=304
K70PDCWake: phase=enter pin=1 spi=481 enabled=1 type=4 level=1 irq=23 pending=0
K70PDCWake: phase=exit pin=1 spi=481 enabled=1 type=4 level=1 irq=23 pending=1"""
        result = next(collapse_window(window))
        self.assertIn('d4_delta=2', result)
        self.assertIn('pdc_pending=0/1', result)
        self.assertIn('tcs_status=issue_edge=0x100', result)
        for bad in (window + window, window.replace('counter=302', 'counter=299'),
                    window.replace('seq=3 paired', 'seq=4 paired')):
            self.assertFalse(list(collapse_window(bad)))
        self.assertEqual(list(genpd_evidence(log)),
                         ['  genpd_seq=9 solver=1/1 issue_edge=0x100 completion_edge=0x0'])
        self.assertIn('no_new_evidence', next(genpd_evidence(log.replace('issued=0x100', 'issued=0'))))
        self.assertIn('invalid', next(genpd_evidence(log.replace('0xfff', '0x1'))))
        for bad in (log + log, log.replace('on=210', 'on=310'), log.replace('tick=20', 'tick=19')):
            self.assertIn('unpaired', next(genpd_evidence(bad)))

    def test_psci_return(self):
        log = """K70TCS: seq=9 dirty=1 ret=0
K70TCSClock: seq=9 paired=1 entry=1 flush=20 exit=300 post=400
K70PSCI: seq=9 cpu=3 state=0x4100c344 begin=23 end=299 valid=0xf00 issued=0x100 complete=0x800"""
        rows = list(psci_evidence(log))
        self.assertIn('  psci_slot=MC4/sleep issue_edge', rows)
        self.assertIn('  psci_slot=SH5/wake completion_edge', rows)
        self.assertIn('  psci_slot=SH5/sleep no_new_evidence', rows)
        for bad in (log + log, log.replace('begin=23', 'begin=19'),
                    log.replace('seq=9 cpu', 'seq=8 cpu')):
            self.assertEqual(list(psci_evidence(bad)), ['  psci=unpaired'])
        self.assertEqual(list(psci_evidence(log.replace('valid=0xf00', 'valid=0x100'))),
                         ['  psci=invalid_slots'])

    def test_aborted_before_sleep(self):
        log = LOG.replace(LATE, 'K70DRV: seq=7 phase=late passive=1').replace(
            EARLY, 'K70DRV: seq=7 phase=early skipped=no_sleep')
        self.assertIn('seq=7 late=passive early=skipped_no_sleep', list(report(log)))
        self.assertNotIn('skipped_no_sleep', str(list(report(log.replace('7 phase=late', '8 phase=late')))))

    def test_passive_late(self):
        log = LOG.replace(LATE, 'K70DRV: seq=7 phase=late passive=1')
        rows = list(report(log))
        self.assertIn('late=passive', rows[1])
        self.assertIn('drv=2 early=', rows[2])
        self.assertIn('invalid_drv_pair', list(report(log.replace('7 phase=late', '8 phase=late'))))

    def test_all_slots(self):
        rows = list(report(LOG))
        self.assertIn('state=handoff', rows[1])
        self.assertEqual([r.split()[0] for r in rows[2:]], ['drv=2', 'drv=5', 'drv=8', 'drv=19'])
        self.assertIn('sentinel', rows[-1])

    def test_invalid(self):
        for bad in (EARLY[:-1], EARLY.replace('seq=7', 'seq=8'), EARLY.replace('1f0', '200'),
                    EARLY.replace('counter=3', 'counter=1'), 'K70DRV: seq=7 phase=early err=-110',
                    'PM: suspend exit\nPM: suspend entry\n' + EARLY, EARLY + '\n' + EARLY):
            self.assertNotIn('drv=2', ' '.join(report(LOG.replace(EARLY, bad))))

    def test_no_handoff(self):
        self.assertIn('state=unknown', ' '.join(report(LOG.replace('idle=1', 'idle=0'))))

    def test_unwind(self):
        text = LOG.replace('K70FastMC:', 'Abort:').replace(LATE, 'KiwiFast 2 host_err=-16\n' + LATE)
        self.assertIn('state=abort', ' '.join(report(text)))
        self.assertIn('host_err=-16', ' '.join(report(text)))

    def test_mc0(self):
        wake = '00000000' * 2 + '200007c2' + '00000000' * 17
        text = LOG.replace('00000000' * 20, wake).replace('00000000' * 19 + 'deaddead', wake)
        text = text.replace('PM: suspend exit', """K70TCS: seq=45 dirty=1 ret=0
K70RSC: seq=45 id=2 dev=17a00000.rsc mc_addr=0x50000
K70Vote: seq=45 bcm=MC0 addr=1 sleep=0x40000000 n=1 at=3/0 wake=0x600007c2 n=1 at=5/0 ret=0
K70MCSource: dev=pmu tag=0x3 avg=0 peak=2086000 ties=1 init=0 updates=9 voted=9 votes=8
K70MCScale: peak=2086000 width=4 bus=4 channels=4 scale=1000 unit=1050000 amc=0/1986 wake=0/1986 sleep_raw=0/0
PM: suspend exit""")
        result = ' '.join(report(text))
        self.assertIn('mc0_wake_candidates_late=2', result)
        self.assertNotIn('mc0_sleep_candidates', result)
        self.assertIn('wake_match=YY sleep_match=NN', result)
        self.assertIn('calculated_y=1986 wake_y=1986 consistent=1', result)
        for old, new in [('ties=1', 'ties=2'), ('voted=9', 'voted=8'), ('id=2', 'id=0'),
                         ('unit=1050000', 'unit=0'), ('seq=45 id', 'seq=46 id'),
                         ('ret=0', 'ret=-1'), ('0x600007c2', '0x400007c2')]:
            self.assertNotIn('consistent=1', ' '.join(report(text.replace(old, new))))

    def test_passive_mc0(self):
        words = '00000000' * 2 + '20498823' + '00000000' * 17
        text = f"""PM: suspend entry
K70DRV: seq=6 phase=late passive=1
K70DRV: seq=6 phase=early counter=23 ticks=2 off=0x1f0 words={words}
K70TCS: seq=14 dirty=1 ret=0
K70RSC: seq=14 id=2 dev=17a00000.rsc mc_addr=0x50000
K70Vote: seq=14 bcm=MC0 addr=1 sleep=0x600e429a n=1 at=3/0 wake=0x601a0823 n=1 at=5/0 ret=0
K70MCAvg: sample_ns=12 updates=9 sum=439228 dev=a600000.dwc3 tag=0x7 avg=240000 peak=700000
K70MCSource: dev=dcvs tag=0x3 avg=199228 peak=2188000 ties=1 init=0 updates=9 voted=9 votes=8
K70MCScale: peak=2188000 width=16 bus=4 channels=4 scale=1000 unit=4200000 amc=104/2083 wake=104/2083 sleep_raw=57/666
PM: suspend exit"""
        result = ' '.join(report(text))
        self.assertIn('consistent=0', result)
        self.assertIn('drv2_early_peak_match=1 samples=1', result)
        self.assertIn('mc0_sleep_candidate=a600000.dwc3 tag=0x7 x=57 y=666', result)
        self.assertIn('consistent=1', ' '.join(report(text.replace('20498823', '201a0823'))))
        for old, new in [('tag=0x7', 'tag=0x3'), ('updates=9 sum', 'updates=8 sum'),
                         ('0x600e429a', '0x40000000'), ('57/666', '0/0')]:
            self.assertNotIn('mc0_sleep_candidate=', ' '.join(report(text.replace(old, new))))

    def test_boundary(self):
        a = 'K70Boundary: phase=late type=0x64737863 count=3 ticks=20\n'
        b = 'K70Boundary: phase=early type=0x64737863 count=4 ticks=40\n'
        def rows(sample):
            return list(report(LOG.replace(LATE, sample + LATE)))
        self.assertIn('  cxsd delta_count=1 delta_ticks=20', rows(a + b))
        self.assertIn('  cxsd incomplete', rows(a + a + b))
        self.assertIn('  cxsd counter_reset_or_wrap', rows(a + b.replace('40', '10')))
        for line in ('KiwiFast 7 noirq=host err=-16', 'KiwiRX thread=1 queued=2 threads=4'):
            self.assertIn(line, rows(line + '\n'))

    def test_arc_cache_matching(self):
        from suspend_votes import arc_cache
        block = """K70TCSClock: seq=21 paired=1 entry=10 flush=11 exit=20 post=22
K70TCS: seq=21 dirty=1 ret=0
K70ARCInput: phase=late rail=cx.lvl writer=cx active=2 sleep_input=2
K70ARCSource: seq=21 rail=cx addr=0x30000 pair=equal active=0 slots=0/0 overflow=0
K70ARC: seq=21 rail=cx addr=1 seen=1 sleep=0x0 wake=0x0 valid=0
K70ARCSource: seq=21 rail=xo addr=0x300c0 pair=transition active=1 slots=1/1 overflow=0
K70ARC: seq=21 rail=xo addr=1 seen=1 sleep=0x0 wake=0x3 valid=1
"""
        rows = list(arc_cache(block))
        self.assertEqual(rows, [
            (('21', 'cx'), 'sleep=0x0 wake=0x0 pair=equal'),
            (('21', 'xo'), 'sleep=0x0 wake=0x3 pair=transition')])
        for old, new in [('valid=0', 'valid=1'), ('pair=equal', 'pair=partial'),
                         ('wake=0x0', 'wake=0xffffffff'), ('seen=1', 'seen=0'),
                         ('overflow=0', 'overflow=1'), ('rail=cx addr', 'rail=mx addr')]:
            self.assertEqual(list(arc_cache(block.replace(old, new, 1))), rows[1:])
        for line in block.splitlines()[3:5]:
            self.assertEqual(list(arc_cache(block + line)), rows[1:])
        for extra in ('K70TCS: seq=22 dirty=1 ret=-11', 'K70TCSClock: seq=20 paired=0'):
            self.assertFalse(list(arc_cache(block + extra)))

    def test_source_context(self):
        extra = """K70Links: phase=late parent=cx refs=1 children=1 devices=0 full=0 child=mmcx/on:1/refs:1
K70TCS: seq=5 dirty=0 ret=0
K70ARCSource: seq=5 rail=cx pair=equal overflow=0
Abort: Pending Wakeup Sources: [timerfd]
"""
        text = LOG.replace(LATE, extra + LATE.replace('00000000', '20000003', 1)).replace(
            EARLY, EARLY.replace('00000000', '20000003', 1))
        row = ' '.join(report(text))
        for key in ('child=mmcx', 'arc=snapshot', 'apss_cache seq=5 rail=cx unverified',
                    'abort_source=[timerfd]', 'drv=0 20000003'):
            self.assertIn(key, row)
        for bad in ('overflow=0', 'ret=0'):
            self.assertIn('arc=unverified', ' '.join(report(text.replace(bad, bad[:-1]+'1'))))

    def test_hw_completion(self):
        from suspend_votes import display_steps
        trace = """K70GDSC: target=off ret=0 cfg=0x8000 up=0 down=1
K70SyncPD: domain=mdss_gdsc step=off on=0 refs=0 suspended=1 devices=1 always=0 ret=0
K70GDSC: target=on ret=0 cfg=0x10000 up=1 down=0"""
        self.assertIn('mdss_hw=down_then_up', list(display_steps(trace))[-1])
        for bad in (trace.replace('down=1', 'down=0'), trace.replace('ret=0', 'ret=-5'),
                    trace.replace('up=0', 'up=1')):
            self.assertIn('inconclusive', list(display_steps(bad))[-1])
        self.assertIn('unobserved', list(display_steps(trace.splitlines()[1]))[-1])

    def test_rx_delay(self):
        from suspend_votes import rx_timing
        sample = 'KiwiRX0 pending_ns=9000 enq_ns=8000 deq_ns=0 queued=1 in=4 out=3 flushed=0\n'
        drain = 'KiwiRXNext pending_ns=9000 dequeue_ns=12000 left=0\n'
        self.assertIn('since_last_enqueue_us=1 next_dequeue_us=3 left=0',
                      next(rx_timing(sample + 'PM: suspend exit\n' + drain)))
        for bad in ('', drain * 2, drain.replace('12000', '7000')):
            self.assertIn('unknown', next(rx_timing(sample + bad)))

    def test_ddr_boundary_pair(self):
        pair = """K70Boundary: phase=late type=0x20726464 count=0 ticks=0
K70Boundary: phase=early type=0x20726464 count=1 ticks=19200
"""
        text = LOG.replace(LATE, pair + LATE)
        self.assertIn('ddr_entries=1 ddr_ms=1.000', ' '.join(report(text)))
        self.assertNotIn('drv2_boundary', ' '.join(report(text.replace('phase=early type', 'phase=late type'))))

    def test_slot_evidence(self):
        from suspend_votes import slot_evidence
        block = """K70TCS: seq=1 dirty=0 ret=0
K70Vote: seq=1 bcm=MC0 addr=1 sleep=0x40000000 n=1 at=3/0 wake=0x600007c2 n=1 at=5/0 ret=0
K70Slot: seq=1 bcm=MC0 wake=0 enabled=1/1 expected=0x50000 addr=0x50000/0x50000 data=0x40000000/0x40000000 status=0/0x10100"""
        for old, new, expected in [('0/0x10100','0/0x10100','completion_edge'),
                                   ('0/0x10100','0/0x100','issue_edge'),
                                   ('0/0x10100','0x10100/0x10100','no_new_evidence'),
                                   ('enabled=1/1','enabled=1/0','disabled_or_changed'),
                                   ('addr=0x50000','addr=0x50004','disabled_or_changed'),
                                   ('dirty=0 ret=0','dirty=0 ret=-1','unverified')]:
            self.assertIn(expected, next(slot_evidence(block.replace(old, new))))

    def test_retry_timing(self):
        from suspend_votes import retry_timing
        text = """K70TCSClock: seq=4 paired=1 entry=10 flush=50 exit=100 post=110
K70TCS: seq=4 dirty=0 ret=0
K70PSCIError: cpu=2 ret=-1 begin=30 end=40
K70TimerPending: id=7 canceled=1 resume_work=1 tick=20 age_ms=5"""
        for tick, phase in [(20, 'before'), (32, 'during'), (60, 'after'), (9, 'unknown')]:
            rows = list(retry_timing(text.replace('tick=20', f'tick={tick}')))
            self.assertIn('timer_vs_call=' + phase, rows[-1])
        self.assertIn('before_final_flush', next(retry_timing(text)))
        self.assertIn('timing=unpaired', list(retry_timing(text.replace('begin=30', 'begin=0')))[-1])
        self.assertEqual(list(retry_timing(text.replace('paired=1', 'paired=0'))), [])

    def test_channel_evidence(self):
        from suspend_votes import channel_evidence
        block = """K70TCSClock: seq=4 paired=1 entry=1 flush=2 exit=5 post=6
K70TCS: seq=4 dirty=0 ret=0
K70RSCComplete: seq=4 flush=1 psci=3 exit=1 ret=0"""
        result = ' '.join(channel_evidence(block))
        self.assertIn('sleep=raw_rising_bit', result)
        self.assertIn('wake=no_new_evidence', result)
        self.assertNotIn('raw_rising_bit', ' '.join(channel_evidence(block.replace('psci=3', 'psci=-1'))))
        for bad in [block + '\n' + block.splitlines()[-1], block.replace('paired=1', 'paired=0'),
                    block.replace('ret=0', 'ret=-1'), block.replace('exit=1', 'exit=-1')]:
            self.assertEqual(list(channel_evidence(bad)), ['  rsc_channel=unpaired'])

    def test_resume_context(self):
        from suspend_votes import wake_context
        rows = ['K70PSCIResult: cpu=6 state=0x4100c344 calls=2 failed=1 last_ret=0 last_error=-1',
                'K70RSCGenpd: seq=9 fresh=0 busy=1 flush_failed=0 off=0 on=0',
                'K70PDCWake: phase=enter pin=1 spi=481 enabled=1 type=4 level=1',
                'K70DDRSync: seq=1 ret=-110', 'K70TimerPending: id=3 gen=1 unknown',
                'K70RSCComplete: seq=4 flush=0 psci=-1 exit=3 ret=0',
                'K70PSCIStats: cpu=6 core=1 shallow=0 deep=1 other=0 runtime_cluster=0']
        self.assertCountEqual([line.strip() for line in wake_context('\n'.join(rows))], rows)

    def test_alarm_cookie(self):
        from suspend_votes import wake_context
        block = """K70Alarm: ms=12 delta_us=40 type=1 source=timerfd cookie=2 setter=22 uid=1000 reject=1
K70Timer: ms=13 cookie=2 clock=9 creator=23 setter=22 uid=1000 fd=5
Abort: Pending Wakeup Sources: [timerfd] """
        self.assertIn('earliest_alarm_fired_cookie=2', ' '.join(wake_context(block)))
        self.assertNotIn('earliest_alarm_fired', ' '.join(wake_context(block.replace('cookie=2 clock', 'cookie=21 clock'))))

    def test_aoss_clocks(self):
        from suspend_votes import boundaries
        sample = """K70Boundary: phase=late type=0x20726464 count=0 ticks=0 entered=0 exited=0 now=1
K70Boundary: phase=early type=0x20726464 count=1 ticks=7 entered=2 exited=9 now=10
K70XO: refs=0 incomplete=0"""
        self.assertIn('timestamps=entry_exit_in_window', ' '.join(boundaries(sample)))
        self.assertIn('timestamps=invalid', ' '.join(boundaries(sample.replace('now=10', 'now=5'))))
        self.assertIn('timestamps=no_timestamp', ' '.join(boundaries(
            sample.replace('entered=2 exited=9', 'entered=0 exited=0'))))

    def test_six_threads(self):
        from suspend_votes import rx_timing
        text = ''.join(f'KiwiRX{i} pending_ns=9000 enq_ns=8000 deq_ns=0 queued=1\n'
                       f'KiwiRXNext pending_ns=9000 dequeue_ns={10000+i*1000} left=0 thread={i}\n'
                       for i in range(6))
        rows = list(rx_timing(text))
        self.assertEqual(len(rows), 6)
        for i, row in enumerate(rows):
            self.assertIn(f'rx{i}_pending_ns=', row)
            self.assertIn(f'next_dequeue_us={i+1} ', row)

    def test_exit_slot(self):
        from suspend_votes import interval_evidence, slot_evidence
        block = """K70TCS: seq=1 dirty=1 ret=0
K70TCSClock: seq=1 paired=1 entry=100 flush=292 exit=19492 post=38692
K70Vote: seq=1 bcm=MC0 addr=1 sleep=0x40000000 n=1 at=3/0 wake=0x600007c2 n=1 at=5/0 ret=0
K70SlotExit: seq=1 bcm=MC0 wake=0 enabled=1 addr=0x50000 data=0x40000000 status=0x10100
K70Slot: seq=1 bcm=MC0 wake=0 enabled=1/1 expected=0x50000 addr=0x50000/0x50000 data=0x40000000/0x40000000 status=0/0"""
        self.assertIn('flush_to_exit_ms=1.000', next(interval_evidence(block)))
        self.assertIn('new_at_exit=0x10100', next(slot_evidence(block)))
        for bad in (block.replace('paired=1', 'paired=0'), block.replace('exit=19492', 'exit=10'),
                    block.replace('SlotExit: seq=1', 'SlotExit: seq=2')):
            self.assertNotIn('new_at_exit', ' '.join(slot_evidence(bad)))

    def test_ddr_and_wow(self):
        from suspend_votes import interval_evidence
        text = """K70DDRTable: phase=late soc=0x48 ddr=0xb8 modes=19 stable=1 lpm=0/0 freq=10/0 counter=1
K70DDRTable: phase=early soc=0x48 ddr=0xb8 modes=19 stable=1 lpm=2/31 freq=11/3 counter=19201
KiwiInitial stage=clear ns=10
KiwiInitial stage=set ns=1300
KiwiInitial stage=noirq begin=1000 check=3000 ns=4000 err=-11"""
        rows = list(interval_evidence(text))
        self.assertIn('lpm=2/31 freq=1/3', rows[0])
        self.assertIn('last_marker=set phase=hif', rows[1])
        self.assertIn('incomplete', next(interval_evidence(text.replace('stable=1', 'stable=0'))))
