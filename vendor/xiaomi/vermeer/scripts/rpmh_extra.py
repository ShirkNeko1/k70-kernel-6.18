# SPDX-License-Identifier: GPL-2.0-only
"""Decode actual APPS sleep writes. Never treat COMMIT alone as a vote."""
from collections import defaultdict
import re
import sys


def decode(kind, word):
    if kind != 'BCM':
        return f'{kind} raw={word:#x}'
    valid, commit = (word >> 29) & 1, (word >> 30) & 1
    x, y = (word >> 14) & 0x3fff, word & 0x3fff
    state = 'valid' if valid else 'commit-only' if word == 1 << 30 else 'invalid'
    return f'{word:#x} {state} commit={commit} x={x} y={y}'


def report(log):
    rows = defaultdict(list)
    expected, dirty, failed = {}, {}, set()
    for line in log.splitlines():
        m = re.search(r'K70(TCS|Order|ExtraOverflow|Extra): seq=(\d+) (.*)', line)
        if not m:
            continue
        tag, seq, raw = m.groups()
        fields = dict(re.findall(r'(\w+)=(\S+)', raw))
        if tag == 'ExtraOverflow':
            failed.add(seq)
        elif tag == 'TCS':
            dirty[seq] = fields.get('dirty')
            if fields.get('ret') != '0':
                failed.add(seq)
        elif tag == 'Order':
            expected[seq] = int(fields.get('extra_total', fields.get('other_nonzero', -1)))
        else:
            # The two order/at fields belong to sleep and wake respectively.
            match = re.fullmatch(
                r'name=(\S+) addr=(\w+) kind=(\w+) sleep=(\w+) order=(\d+) at=(\d+/\d+) '
                r'wake=(\w+) order=(\d+) at=(\d+/\d+) matches=(\d+)', raw.strip())
            if match:
                rows[seq].append(match.groups())
    for seq in sorted(set(dirty) | set(expected) | set(rows), key=int):
        if (seq in failed or dirty.get(seq) not in ('0', '1')
                or len(rows[seq]) != expected.get(seq)
                or len({r[4] for r in rows[seq]}) != len(rows[seq])):
            yield f'seq={seq} incomplete'
            continue
        mode = 'reuse' if dirty[seq] == '0' else 'write'
        yield f'seq={seq} {mode} extra={len(rows[seq])}'
        for name, addr, kind, sleep, order, slot, wake, wo, ws, count in sorted(
                rows[seq], key=lambda r: int(r[4])):
            pair = (f'{wo}@{ws} {decode(kind, int(wake, 0))}' if count == '1'
                    else f'unresolved matches={count}')
            yield (f'  {name} {addr} {kind} sleep={order}@{slot} '
                   f'{decode(kind, int(sleep, 0))} wake={pair}')


if __name__ == '__main__':
    for line in report(sys.stdin.read()):
        print(line)
