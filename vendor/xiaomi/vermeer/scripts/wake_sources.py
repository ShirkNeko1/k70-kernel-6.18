# SPDX-License-Identifier: GPL-2.0-only
"""Correlate one short suspend test. Never print packet addresses or RIL data."""
import argparse
import ipaddress
from collections import Counter, defaultdict
from pathlib import Path
import re

DAY = 86400


def clock(value):
    h, m, s = value.split(':')
    return int(h) * 3600 + int(m) * 60 + float(s)


def windows(log, mode="System Suspend"):
    for block in log.split('PM: suspend exit')[:-1]:
        block = block.rsplit('PM: suspend entry', 1)[-1]
        if 'K70FastMC:' not in block:
            continue
        times = re.findall(r'\[(\d\d:\d\d:\d\d\.\d+)\] kiwi_v2: .*?WLAN triggered wakeup: '
                           r'BPF_ALLOW .*?\(' + re.escape(mode) + r'\)', block)
        headers = re.findall(r'K70Wake eth=([\da-f]+) proto=(-?\d+) group=(\d+) svc=(\d+)(?: icmp6=(-?\d+))?'
                             r'(?: len=\d+ flags=(-?\d+) payload=(-?\d+))?', block)
        for t in times:
            yield t, headers[0] if len(headers) == len(times) == 1 else None


def scope(line):
    try:
        src = ipaddress.ip_address(re.search(r'srcIp=([^,)]+)', line)[1])
        dst = ipaddress.ip_address(re.search(r'dstIp=([^,)]+)', line)[1])
    except (ValueError, TypeError):
        return '?'
    origin = 'link' if src.is_link_local else 'global' if src.is_global else 'local'
    if str(dst) == 'ff02::1':
        return origin + '-allnodes'
    return origin + ('-multicast' if dst.is_multicast else '-other')


def tcp_inventory(lines):
    """Keep only established socket family, remote service and owner."""
    for line in lines:
        fields = line.split()
        if len(fields) < 8 or fields[3] != '01' or not fields[7].isdecimal():
            continue
        addr, _, port = fields[2].partition(':')
        if port.upper() not in ('01BB', '1F90', '36B0') or len(addr) not in (8, 32):
            continue
        ipv4 = len(addr) == 8 or addr.upper().startswith('0000000000000000FFFF0000')
        yield ('800' if ipv4 else '86dd', str(int(port, 16)), fields[7])


def network_events(network):
    events = []
    for line in network.splitlines():
        m = re.search(r'WakeupEvent\(([\d:.]+), wlan0, uid: (-?\d+), eth=(0x[\da-fA-F]+)', line)
        if not m:
            continue
        proto = re.search(r'ipNxtHdr=(\d+)', line)
        port = re.search(r'srcPort=(\d+)', line)
        service = port[1] if port and port[1] in {'443', '80', '53', '5353', '1900', '8080', '14000'} else '-'
        events.append((clock(m[1]), m[2], int(m[3], 16), proto[1] if proto else '?', service, scope(line)))
    return events


def report(log, network, packages, offset=480, limit=500, sockets=''):
    owners = defaultdict(set)
    for name, uid in re.findall(r'package:([\w.]+) uid:(\d+)', packages):
        owners[uid].add(name)
    pool = defaultdict(set)
    for eth, svc, uid in re.findall(r'^(800|86dd) (443|8080|14000) (\d+)$', sockets, re.M):
        pool[eth, svc].add(uid)
    events = network_events(network)
    rows = list(windows(log))
    counts = Counter()
    for t, header in rows:
        candidates = []
        for when, uid, eth, proto, service, source in events:
            delta = (when - clock(t) - offset * 60 + DAY / 2) % DAY - DAY / 2
            if abs(delta) * 1000 > limit:
                continue
            if header:
                typ, ip, _, svc = header[:4]
                if (int(typ, 16) != eth or (ip != '-1' and ip != proto)
                        or (svc != '0' and svc != service)
                        or (svc == '0' and ip == '6' and service not in ('-', '14000'))):
                    continue
            shared = sum(abs((when - clock(other) - offset * 60 + DAY/2) % DAY - DAY/2)
                         * 1000 <= limit for other, _ in rows) > 1
            owner = ','.join(sorted(owners[uid])) if int(uid) >= 10000 else ''
            candidates.append(f'{uid}/{proto}/{service} {source} {owner} {delta*1000:+.1f}ms'
                              + (' overlap' if shared else ''))
        kind = ('none' if not candidates else 'multiple' if len(candidates) > 1
                else 'overlap' if ' overlap' in candidates[0] else 'single')
        counts[kind] += 1
        hint = ''
        if not candidates and header and header[1] == '6':
            ids = sorted(pool[header[0], header[3]])
            if ids:
                hint = 'socket-only=' + '|'.join(
                    uid + '/' + ','.join(sorted(owners[uid])) for uid in ids)
        tcp = ''
        if header and header[1] == '6' and header[6] not in ('', '-1'):
            category = ('data' if int(header[6]) else
                        'ack-only' if header[5] == '16' else 'control')
            tcp = f'tcp={category} flags={header[5]} payload={header[6]} '
        yield f'{t} {kind} header={header[:5] if header else None} {tcp}' + ' | '.join(candidates) + hint
    yield f'total={len(rows)} events={len(events)} {dict(counts)}'


def radio(text):
    requests, locks = {}, {}
    latest_response = None
    for line in text.splitlines():
        stamp = re.search(r'\b(\d\d:\d\d:\d\d\.\d+)', line)
        if not stamp:
            continue
        t = clock(stamp[1])
        req = re.search(r'\[(\d+)\]invokeOemRilRequestRaw: serial=(\d+)', line)
        resp = re.search(r'oemHookRawResponse: serial no: (\d+) error: (\d+)', line)
        lock = re.search(r'(acquire|release)WakeLockInternal: lock=(\d+).*QcrilOemhookMsgTunnel', line)
        msg = re.search(r'MiRilHook-QCOM.*msg_id = (\d+)', line)
        if req:
            requests[req[2]] = (t, req[1])
        elif resp and resp[1] in requests:
            start, slot = requests.pop(resp[1])
            latest_response = t
            yield (f'{stamp[1]} slot={slot} serial={resp[1]} error={resp[2]} '
                   f'response_ms={(t-start)%DAY*1000:.0f}')
        elif lock and lock[1] == 'acquire':
            start, _, n = locks.get(lock[2], (t, t, 0))
            locks[lock[2]] = start, t, n + 1
        elif lock and lock[2] in locks:
            start, last, n = locks.pop(lock[2])
            tail = f' pending_at_release={len(requests)}'
            if latest_response is not None and (t-latest_response)%DAY <= (t-last)%DAY:
                tail += f' since_response_ms={(t-latest_response)%DAY*1000:.0f}'
            yield (f'{stamp[1]} acquisitions={n} held_s={(t-start)%DAY:.3f} '
                   f'last_s={(t-last)%DAY:.3f}' + tail)
        elif msg:
            yield f'{stamp[1]} msg={msg[1]}'
    yield f'unpaired_requests={len(requests)} open_locks={len(locks)}'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('kernel', 'network', 'packages', 'telephony'):
        parser.add_argument(key, type=Path)
    parser.add_argument('--offset-minutes', type=int, default=480)
    parser.add_argument('--window-ms', type=int, default=500)
    parser.add_argument('--sockets', type=Path, nargs='+', default=[])
    args = parser.parse_args()
    for row in report(*(p.read_text() for p in (args.kernel, args.network, args.packages)),
                      args.offset_minutes, args.window_ms,
                      '\n'.join(p.read_text() for p in args.sockets)):
        print(row)
    for row in radio(args.telephony.read_text()):
        print(row)
