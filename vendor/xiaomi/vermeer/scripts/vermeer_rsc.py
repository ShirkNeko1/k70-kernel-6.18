# SPDX-License-Identifier: GPL-2.0-only
"""Summarize v33 RSC and DDR readbacks. Use a single boot in capture order."""
import re
import sys
from collections import Counter


def observations(lines):
    raw, command = Counter(), Counter()
    previous = None
    gates = {}
    for line in lines:
        m = re.search(r'K70RSCState: seq=(\d+) bcm=(\w+) wake=(\d) raw=([\da-fx/]+) cmd=([\da-fx/]+)', line)
        if m:
            for hist, values in [(raw, m[4]), (command, m[5])]:
                if len(values.split('/')) == 3:
                    hist[m[3], values] += 1
        m = re.search(r'KiwiFast (\d+) LPASS cmd=(\w+) seq=\d+ sent=1 retry=\d+ ret=0 begin_ns=(\d+) end_ns=(\d+)', line)
        if m and int(m[4]) >= int(m[3]):
            gates[m[1]] = m[2], int(m[4])
            yield f'ticket={m[1]} cmd={m[2]} rpc_ns={int(m[4])-int(m[3])}'
        m = re.search(r'K70LinkEdge: ticket=(\d+) stage=(\w+) begin=(\d+)', line)
        if m and m[1] in gates:
            cmd, end = gates.pop(m[1])
            if int(m[3]) >= end:
                yield f'ticket={m[1]} cmd={cmd} stage={m[2]} rpc_to_gate_ns={int(m[3])-end}'
        if 'K70FreqSync:' not in line:
            continue
        fields = dict(re.findall(r'(\w+)=(-?(?:0x[\da-f]+|\d+))', line))
        if not all(k in fields for k in ['start', 'end', 'qmp', 'names', 'counts', 'durations', 'modes', 'lpm', 'freq']):
            previous = None
            yield 'sync=invalid_or_failed'
            continue
        f = {k: int(v, 0) for k, v in fields.items()}
        if previous and f['start'] == previous['start']:
            continue
        yield (f"sync={f['start']} qmp={f['qmp']} count_mask={f['counts']:#x} "
               f"duration_mask={f['durations']:#x} lpm_ticks={f['lpm']} freq_ticks={f['freq']}")
        if f['names'] or not f['qmp'] or f['end'] < f['start']:
            previous = None
            continue
        if (previous and f['start'] > previous['end'] and f['modes'] == previous['modes']
                and all(f[k] >= previous[k] for k in ('lpm', 'freq'))):
            yield (f"elapsed_ticks={f['end']-previous['end']} lpm_delta={f['lpm']-previous['lpm']} "
                   f"freq_delta={f['freq']-previous['freq']}")
        previous = f
    for name, hist in [('rsc', raw), ('cmd', command)]:
        for (wake, values), n in sorted(hist.items()):
            yield f'{name} wake={wake} states={values} samples={n}'


if __name__ == '__main__':
    for row in observations(sys.stdin):
        print(row)
