# SPDX-License-Identifier: GPL-2.0-only
"""Decode K70CN0 snapshots using the SM8550 node order from this build."""
from pathlib import Path
import re
import sys

SOURCE = Path(__file__).resolve().parents[4] / 'drivers/interconnect/qcom/sm8550.c'
SAMPLE = re.compile(r'K70CN0: seen=([01]) floor=([01]) demand=([01]) '
                    r'nodes=(0x[0-9a-f]+|0) truncated=([01])\s*$')


def node_order():
    body = SOURCE.read_text().split('qcom_icc_bcm bcm_cn0 = {', 1)[1].split('};', 1)[0]
    nodes = re.findall(r'&(\w+)', body.split('.nodes =', 1)[1])
    if len(nodes) != int(re.search(r'\.num_nodes = (\d+)', body)[1]):
        raise ValueError('CN0 node order unavailable')
    return nodes


def decode(line, nodes):
    match = SAMPLE.search(line)
    if not match:
        return 'invalid'
    seen, floor, demand, mask, truncated = (int(x, 0) for x in match.groups())
    if not seen:
        return 'unobserved'
    if truncated or mask >> len(nodes) or bool(mask) != demand:
        return 'incomplete'
    if not demand:
        return 'floor-only' if floor else 'idle'
    return 'demand ' + ','.join(name for i, name in enumerate(nodes) if mask & (1 << i))


ICC = re.compile(r'K70ICC: votes=(\d+)/(\d+) observed=(\S+) initial=(\S+) '
                 r'init_bw=(\S+) clients=(\S+)\s*$')


def decode_sources(line, nodes):
    match = ICC.search(line)
    if not match:
        return 'invalid'
    try:
        before, after, seen, initial, init_bw, clients = (int(x, 0) for x in match.groups())
    except ValueError:
        return 'invalid'
    full = (1 << len(nodes)) - 1
    if (seen & ~full or (initial | init_bw | clients) & ~seen or
            initial & (clients | ~init_bw) or min(before, after, seen, initial, init_bw, clients) < 0):
        return 'inconsistent'
    groups = {
        'unobserved': full & ~seen,
        'initial': initial,
        'init-only': init_bw & ~(initial | clients),
        'mixed': init_bw & clients,
        'clients-only': clients & ~init_bw,
        'neither': seen & ~(init_bw | clients),
    }
    result = [f'votes={before}/{after}']
    for label, mask in groups.items():
        if mask:
            names = ','.join(name for i, name in enumerate(nodes) if mask & (1 << i))
            result.append(f'{label}[{mask.bit_count()}]={names}')
    return ' '.join(result)


if __name__ == '__main__':
    nodes = node_order()
    samples = 0
    for number, line in enumerate(sys.stdin, 1):
        if 'K70ICC:' in line:
            print(number, decode_sources(line, nodes))
            samples += 1
        elif 'K70CN0:' in line:
            print(number, decode(line, nodes))
            samples += 1
    if not samples:
        sys.exit('No K70CN0 or K70ICC snapshots')
