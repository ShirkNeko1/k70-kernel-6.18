# SPDX-License-Identifier: GPL-2.0-only
"""Replay dated radio and power history from one boot, without OEM payloads."""
import argparse
from datetime import datetime
from pathlib import Path
import re

STAMP = re.compile(r'^\s*(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3})\s')
REQ = re.compile(r'\[(\d+)\]invokeOemRilRequestRaw: serial=(\d+)(?: length=(\d+))?')
RESP = re.compile(r'oemHookRawResponse: serial no: (\d+) error: (-?\d+)')
REMOTE = re.compile(r'oemHookRawRequest remote error serial=(\d+)')
LOCK = re.compile(r' - (ACQ|REL) QcrilOemhookMsgTunnel\b')


def millis(end, start):
    return round((end - start).total_seconds() * 1000)


def bursts(lines):
    """Follow the last request of the short boot burst, even after a late response."""
    recent = {}
    targets = {}
    for line in lines:
        stamp = STAMP.match(line)
        if not stamp:
            continue
        now = datetime.strptime('2000-' + stamp[1], '%Y-%m-%d %H:%M:%S.%f')
        request = REQ.search(line)
        response = RESP.search(line)
        failure = REMOTE.search(line)
        if 'QcrilOemhookMsgTunnel' in line and ('WAKE_LOCK_TIMEOUT  mRequestList=' in line
                                               or 'at TIMEOUT, reset!' in line):
            yield f'{stamp[1]} tunnel_timeout_marker'
            for tail, (sent, slot) in targets.items():
                age = millis(now, sent)
                if age >= 0:
                    yield (f'{stamp[1]} timeout_pending_tail={tail} slot={slot} '
                           f'age_ms={age} initial_deadline_delta_ms={age-60000}')
        if request:
            slot, serial, length = request.groups()
            if serial in targets:
                yield f'{stamp[1]} ambiguous_burst_serial={serial}'
                del targets[serial]
            group = recent.setdefault(slot, [])
            group.append((now, serial, length))
            del group[:-5]
            if [r[2] for r in group] != ['20', '62', '38', '36', '20']:
                continue
            span = millis(now, group[0][0])
            if 0 <= span <= 1000 and len({r[1] for r in group}) == 5:
                targets[serial] = now, slot
                yield f'{stamp[1]} burst_slot={slot} tail_serial={serial} span_ms={span}'
        elif response or failure:
            serial = (response or failure)[1]
            target = targets.pop(serial, None)
            if target:
                status = f'error={response[2]}' if response else 'remote_error'
                yield f'{stamp[1]} tail_serial={serial} {status} delay_ms={millis(now, target[0])}'
    for serial, (start, slot) in targets.items():
        yield f'{start:%m-%d %H:%M:%S} tail_serial={serial} slot={slot} no_response_in_log'


def report(radio, power):
    events = []
    for lines, patterns in ((radio, (REQ, RESP, REMOTE)), (power, (LOCK,))):
        for line in lines:
            stamp = STAMP.match(line)
            if not stamp:
                continue
            for pattern in patterns:
                match = pattern.search(line)
                if match:
                    time = datetime.strptime('2000-' + stamp[1], '%Y-%m-%d %H:%M:%S.%f')
                    events.append((time, pattern, match.groups()))
                    break
    pending = {}
    opened = last = response = None
    for now, kind, fields in sorted(events, key=lambda event: event[0]):
        if kind is REQ:
            slot, serial, length = fields
            if serial in pending:
                yield f'ambiguous_serial={serial}'
            pending[serial] = now, slot, length
            last = now, serial
        elif kind is RESP:
            if pending.pop(fields[0], None):
                response = now
        elif kind is REMOTE:
            if pending.pop(fields[0], None):
                yield f'{now:%m-%d %H:%M:%S} remote_error_serial={fields[0]}'
        elif fields[0] == 'ACQ':
            if opened is None:
                opened = now
                count = 0
            count += 1
        elif opened is not None:
            held = millis(now, opened)
            if count > 1:
                yield f'{now:%m-%d %H:%M:%S} overlapping_acquisitions={count}'
            elif held >= 1000:
                row = [f'{now:%m-%d %H:%M:%S} held_ms={held}']
                if last and last[0] >= opened:
                    row.append(f'last_serial={last[1]} since_request_ms={millis(now, last[0])}')
                    if response and response >= last[0]:
                        row.append(f'since_response_ms={millis(now, response)}')
                row.append('pending_at_release=' + (','.join(pending) or 'none'))
                for serial, (start, slot, length) in pending.items():
                    if length == '20' and start >= opened:
                        row.append(f'pending20={slot}/{serial} age_ms={millis(now, start)}')
                if last and last[0] >= opened:
                    row.append(f'request_delta_from_60s_ms={millis(now, last[0]) - 60000}')
                yield ' '.join(row)
            opened = None
    for serial, (start, slot, length) in pending.items():
        yield f'{start:%m-%d %H:%M:%S} unpaired_serial={serial} slot={slot} length={length or "?"}'


def object_windows(lines):
    """Keep lock identities separate. Timing alone never proves slot ownership."""
    locks, pending, recent = {}, {}, []
    previous = None
    for line in lines:
        stamp = STAMP.match(line)
        if not stamp:
            continue
        now = datetime.strptime('2000-' + stamp[1], '%Y-%m-%d %H:%M:%S.%f')
        if previous and now < previous:
            locks.clear()
            pending.clear()
            recent.clear()
        previous = now
        req = REQ.search(line)
        done = RESP.search(line) or REMOTE.search(line)
        recent = [(t, slot, serial) for t, slot, serial in recent if millis(now, t) <= 10]
        if req:
            slot, serial, length = req.groups()
            recent.append((now, slot, serial))
            pending[serial] = (now, slot, length) if serial not in pending else None
        elif done:
            pending.pop(done[1], None)
        elif 'QcrilOemhookMsgTunnel' in line:
            match = re.search(r'(acquire|release)WakeLockInternal: lock=(-?\d+)\b', line)
            if not match:
                continue
            action, key = match.groups()
            if action == 'acquire':
                first, _, count, _ = locks.get(key, (now, None, 0, None))
                locks[key] = first, now, count + 1, sorted({slot for _, slot, _ in recent})
            elif key in locks:
                first, last, count, slots = locks.pop(key)
                gap = millis(now, last)
                if gap < 1000 and count == 1:
                    continue
                row = (f'{stamp[1]} object={key} observed_ms={millis(now, first)} '
                       f'acquires={count} last_acq_ms={gap} delta60_ms={gap-60000} '
                       f'nearby_slots={",".join(slots) or "unknown"}')
                for serial, item in pending.items():
                    if item and item[2] == '20':
                        row += f' outstanding20={item[1]}/{serial} age_ms={millis(now,item[0])}'
                yield row


def timeout_trace(lines):
    """Replay observed acquisitions while a 20-byte request is unanswered.

    A 60 s deadline is a comparison model. Only a service marker is direct
    evidence of a timeout. Never assign a lock to a SIM by adjacency alone.
    """
    locks, pending, sent, recent = {}, {}, [], []
    previous = None
    for line in lines:
        stamp = STAMP.match(line)
        if not stamp:
            continue
        now = datetime.strptime('2000-' + stamp[1], '%Y-%m-%d %H:%M:%S.%f')
        if previous and now < previous:
            locks, pending, sent, recent = {}, {}, [], []
        previous = now
        sent = [x for x in sent if millis(now, x[0]) <= 10]
        recent = [x for x in recent if millis(now, x[0]) <= 10]
        hook = re.search(r'onHookSend, msg_id = (\d+), phoneId = (\d+)', line)
        if hook:
            sent.append((now, hook[2], hook[1]))
        req = REQ.search(line)
        done = RESP.search(line) or REMOTE.search(line)
        if req:
            slot, serial, length = req.groups()
            recent.append((now, slot, serial))
            if serial in pending:
                del pending[serial]
                yield f'{stamp[1]} reused_serial={serial} association_lost'
                continue
            if length == '20':
                pending[serial] = now, slot
                ids = [msg for _, phone, msg in sent if phone == slot]
                yield (f'{stamp[1]} request20={slot}/{serial} '
                       f'nearby_msg_id={ids[0] if len(ids) == 1 else "unknown"}')
        elif done and done[1] in pending:
            start, slot = pending.pop(done[1])
            result = 'remote_error' if REMOTE.search(line) else f'response_error={done[2]}'
            yield f'{stamp[1]} end20={slot}/{done[1]} {result} elapsed_ms={millis(now,start)}'
        if 'QcrilOemhookMsgTunnel' not in line:
            continue
        event = re.search(r'(acquire|release)WakeLockInternal: lock=(-?\d+)\b', line)
        if not event:
            if pending and ('WAKE_LOCK_TIMEOUT' in line or 'at TIMEOUT, reset!' in line):
                yield f'{stamp[1]} timeout_marker pending20={",".join(pending)}'
            continue
        action, key = event.groups()
        last = locks.get(key)
        if action == 'acquire':
            locks[key] = now
        else:
            locks.pop(key, None)
        if not pending:
            continue
        row = f'{stamp[1]} {action} object={key} pending20={",".join(pending)}'
        if last:
            row += f' prior_deadline_delta_ms={millis(now,last)-60000}'
        if action == 'acquire':
            row += ' nearby_requests=' + (','.join(f'{p}/{n}' for _, p, n in recent) or 'unknown')
        yield row


def merge_radio(before, after):
    """Refuse unmatched captures rather than joining unrelated boots."""
    if not before or not after:
        raise ValueError('both radio snapshots are required')
    for length in range(min(len(before), len(after)), 1, -1):
        if before[-length] == after[0] and before[-length:] == after[:length]:
            return before + after[length:]
    raise ValueError('radio snapshots need at least two identical overlapping lines')


def tail_timeline(lines):
    """Link pending burst tails to later lock comparisons by serial, not a fixed ID."""
    tails = set()
    for row in bursts(lines):
        target = re.search(r'burst_slot=(\d+) tail_serial=(\d+)', row)
        if target:
            tails.add(target[2])
    for event in timeout_trace(lines):
        pending = re.search(r'pending20=([0-9,]+)', event)
        if not pending or 'release object=' not in event:
            continue
        shared = tails.intersection(pending[1].split(','))
        delta = re.search(r'prior_deadline_delta_ms=(-?\d+)', event)
        if shared and delta and abs(int(delta[1])) <= 1000:
            yield f'near_60s_tail={",".join(sorted(shared))} {event}'


def deadline_models(lines):
    """Contrast a fixed first deadline with a deadline after each acquisition."""
    active = {}
    markers = []
    previous = None
    for row in timeout_trace(lines):
        stamp = STAMP.match(row)
        if not stamp:
            continue
        now = datetime.strptime('2000-' + stamp[1], '%Y-%m-%d %H:%M:%S.%f')
        if previous and now < previous:
            active.clear()
            markers.clear()
        previous = now
        if 'timeout_marker' in row:
            markers.append((now, row.split('pending20=')[1].split(',')))
        ended = re.search(r'(?:end20=\d+/|reused_serial=)(\d+)', row)
        if ended:
            for key in [key for key in active if key[1] == ended[1]]:
                del active[key]
        event = re.search(r'(acquire|release) object=(-?\d+) pending20=([\d,]+)', row)
        if not event:
            continue
        action, obj, ids = event.groups()
        if action == 'acquire':
            for serial in ids.split(','):
                active.setdefault((obj, serial), []).append(now)
            continue
        for key in [k for k in active if k[0] == obj]:
            times = active.pop(key)
            if key[1] not in ids.split(',') or len(times) < 2:
                continue
            gaps = [millis(y, x) for x, y in zip(times, times[1:])]
            marker = any(key[1] in serials and times[-1] <= t <= now
                         and millis(now, t) <= 1000 for t, serials in markers)
            first = abs(millis(now, times[0]) - 60000) <= 1000
            last = abs(millis(now, times[-1]) - 60000) <= 1000
            fit = 'both' if first and last else 'last' if last else 'first' if first else 'neither'
            yield (f'pending20={key[1]} object={obj} reacquires={len(gaps)} '
                   f'max_gap_ms={max(gaps)} first_delta_ms={millis(now,times[0])-60000} '
                   f'last_delta_ms={millis(now,times[-1])-60000} prior_marker_1s={int(marker)} deadline_fit_1s={fit}')
            for when, gap in zip(times[1:], gaps):
                yield (f'{when:%m-%d %H:%M:%S.%f} rearm_candidate={key[1]} object={obj} '
                       f'previous_remaining_ms={60000-gap} proposed_shift_ms={gap}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--metadata', type=Path, help='same-boot qcril_identity.py output')
    parser.add_argument('--before', type=Path, help='overlapping radio snapshot from the same boot')
    parser.add_argument('radio', type=Path)
    parser.add_argument('power', type=Path)
    args = parser.parse_args()
    lines = args.radio.read_text().splitlines()
    if args.before:
        try:
            lines = merge_radio(args.before.read_text().splitlines(), lines)
        except ValueError as exc:
            parser.error(str(exc))
    if args.metadata:
        from qcril_identity import identities
        for row in identities(lines, args.metadata.read_text().splitlines()):
            print(row)
    for row in deadline_models(lines):
        print(row)
    for row in tail_timeline(lines):
        print(row)
    for row in timeout_trace(lines):
        print(row)
    for row in object_windows(lines):
        print(row)
    for row in bursts(lines):
        print(row)
    for row in report(lines, args.power.read_text().splitlines()):
        print(row)
