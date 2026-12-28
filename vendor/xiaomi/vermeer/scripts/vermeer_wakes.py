# SPDX-License-Identifier: GPL-2.0-only
"""Replay one boot's K70 timer and input markers with host-side snapshots."""
import argparse
from collections import Counter
from pathlib import Path
import re


def processes(text):
    return {(pid, uid): name for pid, uid, name in
            re.findall(r'^[ \t]*(\d+)[ \t]+(\d+)[ \t]+(\S+)', text, re.M)}


def replay(kernel, before, after, alarms=''):
    first, last = processes(before), processes(after)
    deadlines = re.findall(r'(?:RTC|ELAPSED)_WAKEUP #\d+: Alarm\{[^\n}]*?whenElapsed (\d+) ([\w.]+)\}', alarms)
    counts, prior = Counter(), {}
    due_by_owner = {}
    for line in kernel.splitlines():
        if 'PM: suspend entry' in line:
            due_by_owner.clear()
        key_event = re.search(r'K70Touch: ms=(\d+) stage=key firmware=(\d) key=(\d+) '
                              r'last_irq_ns=(\d+) hold_ms=(\d+)', line)
        if key_event:
            stamp, firmware, key, irq, hold = map(int, key_event.groups())
            age = stamp - irq // 1000000
            if irq and age >= 0:
                yield f'key={key} firmware={firmware} last_irq_age_ms={age} hold_ms={hold}'
        m = re.search(r'K70Alarm: ms=(\d+) delta_us=(-?\d+) type=\d+ source=timerfd '
                      r'cookie=(\d+) setter=(\d+) uid=(\d+) reject=([01])', line)
        if m:
            ms, delta, cookie, pid, uid, reject = m.groups()
            due = int(ms) + int(delta) // 1000
            absolute = re.search(r'expires_ns=(\d+)', line)
            if absolute and ' type=1 ' in line:  # ALARM_BOOTTIME
                due = int(absolute[1]) // 1000000
            matches = {pkg for when, pkg in deadlines if abs(int(when) - due) <= 5}
            label = next(iter(matches)) if len(matches) == 1 else 'multiple' if matches else 'unknown'
            if first.get((pid, uid)) != 'system_server' or last.get((pid, uid)) != 'system_server':
                label = 'unknown'
            due_by_owner[cookie, pid, uid] = due, reject, label
            yield f'alarm cookie={cookie} due_ms={due} reject={reject} deadline_candidate={label}'
        m = re.search(r'K70Timer: ms=(\d+) cookie=(\d+) clock=(\d+) creator=\d+ '
                      r'setter=(\d+) uid=(\d+) fd=(-?\d+)', line)
        if not m:
            continue
        now, cookie, clock, pid, uid, fd = m.groups()
        key = pid, uid
        name = first.get(key, 'unknown') if first.get(key) == last.get(key) else 'unstable'
        ident = name, pid, cookie, clock
        counts[ident] += 1
        row = f'fire ms={now} setter={name} pid={pid} cookie={cookie} clock={clock} fd={fd}'
        arm = re.search(r'arm=(\d+) armed_ms=(\d+) delay_ms=(\d+) interval_ms=(\d+)', line)
        if arm:
            seq, start, delay, period = map(int, arm.groups())
            row += f' arm={seq} delay_ms={delay} interval_ms={period}'
            if clock in ('7', '9') and int(now) >= start and seq and period == 0:
                row += f' boot_delta_ms={int(now)-start-delay}'
        planned = due_by_owner.pop((cookie, pid, uid), None)
        if clock == '9' and planned and arm and seq and period == 0 and abs(start + delay - planned[0]) <= 5:
            row += f' alarm_delta_ms={int(now)-planned[0]} suspend_reject={planned[1]} alarm_candidate={planned[2]}'
        if ident in prior and int(now) >= prior[ident]:
            row += f' observed_gap_ms={int(now)-prior[ident]}'
        prior[ident] = int(now)
        yield row
    for (name, pid, cookie, clock), n in counts.items():
        yield f'timer setter={name} pid={pid} cookie={cookie} clock={clock} fires={n}'
    for i, block in enumerate(kernel.split('PM: suspend entry')[1:], 1):
        body, end, _ = block.partition('PM: suspend exit')
        if not end:
            continue
        stages = Counter(re.findall(r'K70Touch: ms=\d+ stage=(\w+)', body))
        latest_irq = None
        for ts, action, detail in re.findall(r'K70Touch: ms=(\d+) stage=(irq|sync) (.*)', body):
            if action == 'irq':
                latest_irq = int(ts)
            elif latest_irq is not None:
                if 'irq=1 ' in detail and int(ts) >= latest_irq:
                    yield f'attempt={i} irq_to_sync_ms={int(ts)-latest_irq}'
                latest_irq = None
        latch = None
        for ms, stage in re.findall(r'K70Touch: ms=(\d+) stage=(latched|key|irq) ', body):
            if stage == 'latched':
                latch = int(ms)
            else:
                if stage == 'key' and latch is not None and int(ms) >= latch:
                    yield f'attempt={i} latch_to_key_ms={int(ms)-latch}'
                latch = None
        if stages or re.search(r'Abort: [^\n]*\bevent4\b', body):
            pending = int(bool(re.search(r'Abort: [^\n]*\bevent4\b', body)))
            sync = len(re.findall(r'K70Touch: ms=\d+ stage=sync irq=1 ', body))
            yield (f'attempt={i} event4_abort={pending} irq={stages["irq"]} '
                   f'irq_sync={sync} latched={stages["latched"]} key={stages["key"]}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('kernel', 'before_ps', 'after_ps'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--alarms', type=Path, help='same-boot pre-test dumpsys alarm snapshot')
    args = parser.parse_args()
    for row in replay(args.kernel.read_text(), args.before_ps.read_text(), args.after_ps.read_text(),
                      args.alarms.read_text() if args.alarms else ''):
        print(row)
