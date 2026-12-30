# SPDX-License-Identifier: GPL-2.0-only
"""Decode a single mono ftrace capture. Firmware times are ticks, not host ns."""
from collections import Counter
import json
import re
import sys

EVENT = re.compile(r'\[(\d+)\].*? (\d+\.\d+): '
                   r'(vermeer_posix_alarm|vermeer_timerfd|vermeer_timerfd_ws|wakeup_source_activate|vermeer_lpass|vermeer_wmi): (.*)')
WMI = re.compile(r'(\w+) seq=(\d+) id=(0x[\da-f]+) result=(-?\d+) base=(\d+)')
HANDOFF = [0xc0000000, 0xc0000005, 0xc0000006, 0xc0000001]
PROBE = [HANDOFF[0], HANDOFF[-1]]


def decode(lines):
    timers = {}
    pending = {}
    holds = {}
    programmed = {}
    report = dict(posix_alarms=[], timerfd=[], wake_locks=[], cycles=[], outside=[], gaps=Counter())
    current = None
    last_diag = None
    locks = {}

    def record(data):
        (current['events'] if current else report['outside']).append(data)

    for line in lines:
        if 'entries-in-buffer/entries-written:' in line:
            kept, written = line.split(':', 1)[1].split()[0].split('/')
            if kept != written:
                raise ValueError('trace overrun')
        if 'LOST EVENTS' in line:
            raise ValueError('lost trace events')
        m = EVENT.search(line)
        if not m:
            continue
        cpu, ts, event, text = m.groups()
        if event == 'vermeer_posix_alarm':
            phase, *args = text.split()
            fields = dict(x.split('=', 1) for x in args)
            task = re.search(r'-(\d+)\s+\(', line)
            report['posix_alarms'].append(dict(fields, phase=phase, at=ts,
                                               tid=task[1] if task else None))
            continue
        if event == 'vermeer_timerfd':
            phase, *args = text.split()
            fields = dict(x.split('=', 1) for x in args)
            cookie = fields['cookie']
            if phase in ('absolute', 'relative', 'cancel'):
                programmed[cookie] = dict(mode=phase, value=fields['value'], at=ts)
                pending.pop(cookie, None)
            elif phase in ('consume', 'consume_cancel'):
                timer = pending.pop(cookie, None)
                if timer:
                    task = re.search(r'-(\d+)\s+\(\s*(\d+)\)', line)
                    timer['consume'] = ts
                    timer['cancelled'] = phase == 'consume_cancel'
                    timer['consumer_tgid'] = task[2] if task else None
            elif phase in ('fire', 'clock_change', 'resume_change'):
                if cpu in timers:
                    raise ValueError('overlapping timer callbacks')
                timers[cpu] = dict(fields, fire=ts, cause=phase, activated=False)
            elif phase == 'notified':
                timer = timers.pop(cpu, None)
                if not timer or timer['cookie'] != fields['cookie']:
                    report['gaps']['timer_boundary'] += 1
                elif timer['activated']:
                    timer['programmed'] = programmed.get(cookie)
                    pending[cookie] = timer
                    report['timerfd'].append(timer)
            continue
        if event == 'vermeer_timerfd_ws':
            args = dict(x.split('=', 1) for x in text.split())
            key = args['id'], args['generation']
            if args['active'] == '1':
                hold = dict(args, begin=ts)
                if cpu in timers:
                    timers[cpu]['activated'] = True
                    hold.update(cookie=timers[cpu]['cookie'], cause=timers[cpu]['cause'],
                                setter=timers[cpu]['setter'])
                if key in holds:
                    report['gaps']['duplicate_hold'] += 1
                holds[key] = hold
                report['wake_locks'].append(hold)
            elif key in holds:
                holds.pop(key)['end'] = ts
            else:
                report['gaps']['unmatched_release'] += 1
            continue
        if event == 'wakeup_source_activate':
            if cpu in timers and text.startswith('[timerfd] '):
                timers[cpu]['activated'] = True
            continue
        if event == 'vermeer_lpass':
            args = dict(x.split('=', 1) for x in text.split())
            if not current:
                report['gaps']['unmatched_lpass'] += 1
                continue
            cmd = int(args['cmd'], 0)
            if not current['commands']:
                current['ticket'] = args['ticket']
                current['last_diag_before'] = last_diag
            if current['ticket'] != args['ticket'] or int(args['result']):
                current['handoff_error'] = True
            current['commands'].append(cmd)
            record(dict(at=ts, lpass=args))
            continue
        stage, _, key, result, base = WMI.fullmatch(text.strip()).groups()
        key, result, base = int(key, 16), int(result), int(base)
        if stage == 'wow_request':
            current = None
            if key == 0:
                current = dict(at=ts, flags=base, commands=[], events=[], awake=[],
                               gaps=Counter(), handoff_error=False)
                report['cycles'].append(current)
        elif stage == 'diag':
            last_diag = base
            if current and current['commands'] in (HANDOFF, PROBE + HANDOFF):
                current.setdefault('first_diag_after', base)
        elif stage in ('fw_tail', 'unknown'):
            report['gaps'][stage] += 1
            if current:
                current['gaps'][stage] += 1
        elif stage in ('bpf_group', 'bpf_unicast'):
            record(dict(at=ts, stage=stage, ethertype=hex(key),
                        ip_next_header=result, captured_bytes=base))
        elif stage == 'fw_wow' and key in (0x56d1, 0x56cb):
            if key == 0x56d1:
                if result in locks:
                    report['gaps']['repeated_wake'] += 1
                locks[result] = base
            else:
                start = locks.pop(result, None)
                if start is None or start > base:
                    report['gaps']['unpaired_resume'] += 1
                elif current:
                    current.setdefault('dtim_ticks', []).append(base - start)
        elif stage == 'fw_wow' and key in (0x5718, 0x5717, 0x6efc):
            record(dict(at=ts, fw=hex(key), value=result, ticks=base))
            if key == 0x5718 and current:
                current['awake'].append([result, base])
        elif (stage.startswith('reject_') or stage in ('htc_nack', 'wow_reject',
              'wake_reason') or (stage == 'rx' and key == 0x4015)):
            record(dict(at=ts, stage=stage, id=hex(key), result=result, detail=base))
    if holds:
        report['gaps']['open_hold'] += len(holds)
    if timers:
        report['gaps']['timer_boundary'] += len(timers)
    if locks:
        report['gaps']['open_dtim'] += len(locks)
    for cycle in report['cycles']:
        cycle['handoff_ok'] = (cycle['commands'] in (HANDOFF, PROBE + HANDOFF)
                               and not cycle['handoff_error'] if cycle['commands'] else None)
        counts = cycle['awake']
        if counts:
            cycle['first_tick'] = counts[0][1]
            cycle['last_tick'] = counts[-1][1]
            cycle['threshold_seen'] = any(n >= 9 for n, _ in counts)
            cycle['discontinuous'] = any(b != a + 1 or tb < ta
                                         for (a, ta), (b, tb) in zip(counts, counts[1:]))
    return report


if __name__ == '__main__':
    with open(sys.argv[1], encoding='utf-8', errors='replace') as stream:
        print(json.dumps(decode(stream), indent=2))
