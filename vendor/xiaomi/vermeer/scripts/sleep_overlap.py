# SPDX-License-Identifier: GPL-2.0-only
"""Estimate a lower bound on simultaneous SMEM residency in one boot."""
import re
import sys

DOMAINS = ('apss', 'modem', 'adsp', 'cdsp')


def intervals(log):
    for block in log.split('PM: suspend exit')[:-1]:
        block = block.rsplit('PM: suspend entry', 1)[-1]
        seq = re.findall(r'K70TCS: seq=(\d+) dirty=\d+ ret=0\b', block)
        samples = re.findall(r'K70PM\((pre|post)_suspend\): (.*)counter=(\d+)', block)
        if len(seq) != 1 or [s[0] for s in samples] != ['pre', 'post']:
            continue
        duration = (int(samples[1][2]) - int(samples[0][2])) / 19200
        before, after = [dict(re.findall(r'(\w+)=\d+/(\d+)ms', s[1])) for s in samples]
        if duration <= 0 or any(k not in before or k not in after for k in DOMAINS):
            continue
        delta = {k: int(after[k]) - int(before[k]) for k in DOMAINS}
        if any(ms < 0 or ms > duration + 2 for ms in delta.values()):
            continue
        # Union bound on time outside these states. Allow 2 ms per domain
        # for millisecond rounding and small sequential sampling skew.
        overlap = max(0, sum(delta.values()) - 3 * duration - 2 * len(delta))
        yield seq[0], duration, delta, overlap


if __name__ == '__main__':
    rows = list(intervals(sys.stdin.read()))
    for seq, duration, delta, overlap in rows:
        fields = ' '.join(f'{k}={ms}' for k, ms in delta.items())
        print(f'seq={seq} window_ms={duration:.1f} {fields} overlap_est_min_ms={overlap:.1f}')
    print(f'windows={len(rows)} overlap_est_min_ms={sum(r[3] for r in rows):.1f}')
