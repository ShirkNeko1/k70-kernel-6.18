# SPDX-License-Identifier: GPL-2.0-only
"""Correlate QQ MSF alarm and lock timing in a filtered batterystats window."""
import argparse
from datetime import datetime
from pathlib import Path
import re
import sys

STAMP = re.compile(r'^\s*(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3})\s')
EVENT = re.compile(r'([+-])(wake_lock|tmpwhitelist)=(\w+):"([^"]+)"')
MSF = re.compile(r'com\.tencent\.mobileqq:MSF_\w+')
POWER = re.compile(r' - (\d+) \(com\.tencent\.mobileqq\) - (ACQ|REL) '
                   r'(MSF:WakeLock:(?:kernel|Alarm|MsgPush))\b')


def power_events(battery, power):
    """Use power as the only lock source within one boot, keeping alarm context."""
    events = []
    first = last = None
    for line in battery:
        stamp = STAMP.match(line)
        if not stamp:
            continue
        if 'RESET:TIME:' in line or ' SHUTDOWN' in line or (last and stamp[1] < last):
            raise ValueError('select a single boot without resets')
        first = first or stamp[1]
        last = stamp[1]
        for sign, kind, uid, tag in EVENT.findall(line):
            if 'com.tencent.mobileqq:MSF_' in tag:
                events.append((stamp[1], f'{sign}{kind}={uid}:"{tag}"'))
    for line in power:
        stamp, match = STAMP.match(line), POWER.search(line)
        if not stamp or not match or (first and not first <= stamp[1] <= last):
            continue
        user, app = divmod(int(match[1]), 100000)
        if not 10000 <= app < 20000:
            continue
        sign = '+' if match[2] == 'ACQ' else '-'
        events.append((stamp[1], f'{sign}wake_lock=u{user}a{app-10000}:"{match[3]}"'))
    for stamp, event in sorted(events, key=lambda pair: pair[0]):
        yield f'{stamp} {event}'


def report(lines):
    alarms, locks, grants = {}, {}, {}
    previous = None
    for line in lines:
        stamp = STAMP.match(line)
        if not stamp:
            continue
        now = datetime.strptime('2000-' + stamp[1], '%Y-%m-%d %H:%M:%S.%f')
        if (previous and now < previous) or 'RESET:TIME:' in line or ' SHUTDOWN' in line:
            alarms.clear()
            locks.clear()
            grants.clear()
        previous = now
        for sign, kind, uid, tag in EVENT.findall(line):
            alarm_tag = MSF.search(tag)
            if alarm_tag:
                alarm_key = uid, alarm_tag[0]
                if kind == 'tmpwhitelist':
                    if sign == '+':
                        grants[alarm_key] = (now, None)
                    elif alarm_key in grants:
                        grants[alarm_key] = (grants[alarm_key][0], now)
                elif sign == '+' and tag.startswith('*walarm*:'):
                    alarms[uid] = now, alarm_key
                continue
            if tag not in ('MSF:WakeLock:kernel', 'MSF:WakeLock:Alarm', 'MSF:WakeLock:MsgPush'):
                continue
            key = uid, tag
            if sign == '+':
                locks[key] = (now, alarms.get(uid, (None, None))) if key not in locks else None
                continue
            record = locks.pop(key, None)
            if not record:
                continue
            start, (alarm, alarm_key) = record
            result = [start.strftime('%m-%d %H:%M:%S.%f')[:-3], tag,
                      f'held_ms={(now-start).total_seconds()*1000:.0f}']
            if alarm and 0 <= (start-alarm).total_seconds() <= 1:
                result.append(f'walarm_before_ms={(start-alarm).total_seconds()*1000:.0f}')
                grant, end = grants.get(alarm_key, (None, None))
                if grant and end and alarm <= grant <= start <= end <= now:
                    result.append(f'after_allowlist_ms={(now-end).total_seconds()*1000:.0f}')
            yield ' '.join(result)


def tcp_wakes(kernel, offset_minutes, network='', packages=''):
    from wake_sources import DAY, clock, network_events, windows

    events = network_events(network)
    owners = {}
    for name, uid in re.findall(r'package:([\w.]+) uid:(\d+)', packages):
        owners.setdefault(uid, set()).add(name)
    windows_seen = [((clock(stamp) + offset_minutes * 60) % DAY, header)
                    for stamp, header in windows(kernel)]
    for wake, header in windows_seen:
        if not header or header[1:3] != ('6', '0'):
            continue
        port = header[3]
        evidence = 'none'
        matches = [(time, uid) for time, uid, eth, proto, service, _ in events
                   if proto == '6' and service == port and eth == int(header[0], 16)
                   and abs((time - wake + DAY/2) % DAY - DAY/2) <= 0.5]
        if matches:
            shared = any(sum(abs((time - other + DAY/2) % DAY - DAY/2) <= 0.5
                             for other, _ in windows_seen) > 1 for time, _ in matches)
            unique_qq = all(owners.get(uid) == {'com.tencent.mobileqq'} for _, uid in matches)
            if shared or not unique_qq:
                evidence = 'ambiguous_or_other'
            else:
                evidence = 'qq_single' if len(matches) == 1 else 'qq_multiple'
        yield wake, port, evidence


def socket_candidates(kernel, packages):
    """Compare within a single resume window, never across the next attempt."""
    from wake_sources import windows

    owners = {}
    for name, uid in re.findall(r'package:([\w.]+) uid:(\d+)', packages):
        owners.setdefault(uid, set()).add(name)
    for block in kernel.split('PM: suspend entry')[1:]:
        wakes = list(windows(block))
        unknown = list(windows(block, mode="unknown"))
        if wakes and unknown:
            continue
        wakes = wakes or unknown
        if len(wakes) != 1:
            continue
        stamp, header = wakes[0]
        if not header or header[1:3] != ('6', '0') or header[3] not in ('8080', '443'):
            continue
        seqs = re.findall(r'K70DRV: seq=(\d+) phase=early ', block)
        wake_ms = re.findall(r'K70Wake [^\n]*? boot_ms=(\d+)', block)
        hits, delays, sockets = [], [], []
        for uid, flags, size, port, seq, rx_ms, state, queued in re.findall(
                r'K70TCP: uid=(\d+) flags=(\d+) payload=(\d+)(?: port=(\d+) seq=(\d+) boot_ms=(\d+))?'
                r'(?: state=(\d+) queued=(\d+))?\s*$',
                block, re.M):
            if (flags, size) != header[5:7] or (port or '8080') != header[3]:
                continue
            if seq and seqs != [seq]:
                continue
            if wake_ms:
                if len(wake_ms) != 1 or not rx_ms or not 0 <= int(rx_ms) - int(wake_ms[0]) <= 1000:
                    continue
                delays.append(int(rx_ms) - int(wake_ms[0]))
            hits.append(uid)
            if state:
                sockets.append((state, queued))
        evidence = 'none'
        if len(set(hits)) > 1:
            evidence = 'ambiguous'
        elif hits:
            names = owners.get(hits[0], set())
            evidence = ('qq' if names == {'com.tencent.mobileqq'} else
                        'other' if len(names) == 1 else 'shared_or_unknown')
        row = f'{stamp} tcp{header[3]}_socket_candidate={evidence} matches={len(hits)}'
        if evidence == 'other':
            row += ' package=' + next(iter(names))
        if unknown:
            row = 'unconfirmed_mode ' + row
        if len(hits) == len(sockets) == 1:
            row += f' tcp_state={sockets[0][0]} rmem_bytes={sockets[0][1]}'
        if delays:
            row += f' first_rx_ms={min(delays)} last_rx_ms={max(delays)}'
        yield row


def with_wlan(rows, kernel, offset_minutes, network='', packages=''):
    """Use a short, single-boot window. Kiwi timestamps have no date."""
    from wake_sources import DAY, clock

    wakes = list(tcp_wakes(kernel, offset_minutes, network, packages))
    qq = []
    if packages:
        for event in socket_candidates(kernel, packages):
            match = re.match(r'(\S+) tcp(\d+)_socket_candidate=qq ', event)
            if match:
                qq.append(((clock(match[1]) + offset_minutes * 60) % DAY, match[2]))
    for row in rows:
        start = clock(row.split()[1])
        preceding = [((start - when) % DAY, port) for when, port in qq
                     if (start - when) % DAY <= 15]
        if preceding:
            held = re.search(r'held_ms=(\d+)', row)
            if held:
                row += f' qq_to_release_ms={min(preceding)[0]*1000 + int(held[1]):.0f}'
            gap, port = min(preceding)
            row += f' preceding_qq_tcp={port} gap_ms={gap*1000:.0f} candidates_15s={len(preceding)}'
        candidates = [((start - wake) % DAY, port, evidence) for wake, port, evidence in wakes
                      if (start - wake) % DAY <= 0.5]
        if len(candidates) == 1:
            gap, port, evidence = candidates[0]
            row += f' wlan_tcp_candidate={port} before_ms={gap*1000:.0f}'
            if network:
                row += f' network_uid={evidence}'
            close = [p for delta, p in preceding if delta <= 0.5]
            if len(close) == 1 and close[0] == port:
                row += ' qq_socket_port_match=1'
                if evidence == 'qq_single' and held:
                    row += f' qq_uid_to_release_ms={gap*1000+int(held[1]):.0f}'
        elif candidates:
            row += f' wlan_candidates={len(candidates)}'
        yield row


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--power', type=Path, help='same-boot filtered dumpsys power history')
    parser.add_argument('--kernel', type=Path, help='same short suspend window with Wi-Fi timestamps')
    parser.add_argument('--offset-minutes', type=int, default=480)
    parser.add_argument('--network', type=Path, help='same-window connmetrics WakeupEvent lines')
    parser.add_argument('--packages', type=Path, help='pm list packages -U from the same boot')
    args = parser.parse_args()
    if (args.network and not args.packages) or (args.packages and not args.kernel):
        parser.error('--network requires --packages, which requires --kernel')
    lines = power_events(sys.stdin, args.power.read_text().splitlines()) if args.power else sys.stdin
    try:
        rows = report(lines)
        if args.kernel:
            kernel = args.kernel.read_text()
            if args.packages:
                for candidate in socket_candidates(kernel, args.packages.read_text()):
                    print(candidate)
            rows = with_wlan(rows, kernel, args.offset_minutes,
                             args.network.read_text() if args.network else '',
                             args.packages.read_text() if args.packages else '')
        for row in rows:
            print(row)
    except ValueError as exc:
        parser.error(str(exc))
