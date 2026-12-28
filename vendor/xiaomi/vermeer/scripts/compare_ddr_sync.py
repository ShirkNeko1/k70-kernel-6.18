# SPDX-License-Identifier: GPL-2.0-only
"""Compare two capture_ddr_sync.sh outputs from the same boot."""
import argparse
from pathlib import Path
import re

HZ = 19_200_000
DOMAINS = {0x64736f61: 'AOSD', 0x64737863: 'CXSD', 0x20726464: 'DDR'}


def snapshot(text):
    parts = text.split('--- raw after (ddr_stats rc=0) ---')
    if len(parts) != 2 or '--- ACK ddr_stats ---' not in parts[0]:
        raise ValueError('missing or failed freqsync')
    raw = parts[1]
    clock = re.findall(r'^counter=(\d+) ', raw, re.M)
    tables = re.findall(r'^ddr=(\S+) magic=ok modes=(\d+)$', raw, re.M)
    if len(clock) != 1 or len(tables) != 1 or 'invalid' in raw:
        raise ValueError('ambiguous or invalid MSG RAM layout')
    records = {}

    def add(key, count, ticks):
        if key in records:
            raise ValueError(f'duplicate record {key}')
        records[key] = int(count), int(ticks)

    for typ, count, entered, exited, ticks in re.findall(
            r'^off=\S+ type=(\S+) count=(\d+) entered=(\d+) exited=(\d+) accumulated=(\d+)$', raw, re.M):
        if int(entered) > int(exited):
            raise ValueError('incomplete AOSS interval')
        add(DOMAINS.get(int(typ, 0), typ), count, ticks)
    for key, count, ticks in re.findall(
            r'^(ddr_lpm=\S+|ddr_mhz=\d+ cp=\d+) count=(\d+) ticks=(\d+)$', raw, re.M):
        add(key, count, ticks)
    if not set(DOMAINS.values()) <= records.keys() or len(records) <= 3:
        raise ValueError('missing AOSS or DDR records')
    opaque = {}
    for index, name, word, pair in re.findall(
            r'^ddr_unknown index=(\d+) type=0x2 name=(\S+) raw4=(\S+) raw8=(\S+)$', raw, re.M):
        if index in opaque or int(index) >= int(tables[0][1]):
            raise ValueError('invalid type 2 index')
        opaque[index] = tuple(int(v, 0) for v in (name, word, pair))
    return int(clock[0]), tables[0], records, opaque


def compare(before, after):
    t0, table, a, first = snapshot(before)
    t1, other, b, last = snapshot(after)
    if t1 <= t0 or table != other or a.keys() != b.keys():
        raise ValueError('counter reset or layout change')
    lines = [f'elapsed_s={(t1-t0)/HZ:.6f} modes={table[1]} decoded={len(a)-3}']
    freq = 0
    for key, (count, ticks) in a.items():
        dc, dt = b[key][0] - count, b[key][1] - ticks
        if dc < 0 or dt < 0:
            raise ValueError(f'counter decreased for {key}')
        if key.startswith('ddr_mhz'):
            freq += dt
        lines.append(f'{key} count_delta={dc} tick_delta={dt} seconds={dt/HZ:.6f}')
    if first.keys() != last.keys():
        raise ValueError('type 2 layout change')
    for index, words in first.items():
        fields = ' '.join(f'{k}={x:#x}->{y:#x}' for k, x, y in
                          zip(('name', 'raw4', 'raw8'), words, last[index]))
        lines.append(f'type2 index={index} {fields}')
    lines.append(f'freq_s={freq/HZ:.6f} elapsed_minus_freq_s={(t1-t0-freq)/HZ:.6f}')
    return '\n'.join(lines)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('before', type=Path)
    parser.add_argument('after', type=Path)
    args = parser.parse_args()
    try:
        print(compare(args.before.read_text(), args.after.read_text()))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
