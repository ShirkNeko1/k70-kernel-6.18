# SPDX-License-Identifier: GPL-2.0-only
"""Compare two same-boot Vermeer drvs_ddr_votes snapshots by slot."""
import argparse
from pathlib import Path
import re


def snapshot(text):
    lines = text.splitlines()
    header = re.fullmatch(r'counter=(\d+) offset=(0x[0-9a-f]+) slots=20', lines[0]) if lines else None
    if not header or len(lines) != 21 or int(header[2], 16) not in range(0xd0, 0x201, 16):
        raise ValueError('invalid DDR header or incomplete snapshot')
    words = []
    for index, line in enumerate(lines[1:]):
        match = re.fullmatch(r'drv=(\d+) raw=(0x[0-9a-f]{8}) (.+)', line)
        if not match or int(match[1]) != index:
            raise ValueError(f'missing or invalid slot {index}')
        word = int(match[2], 16)
        fields = ('sentinel' if word in (0xdeaddead, 0xffffdead) else
                  f'high14={(word >> 14) & 0x3fff} low14={word & 0x3fff}')
        if fields != match[3]:
            raise ValueError(f'inconsistent slot {index}')
        words.append(f'{match[2]} {fields}')
    return int(header[1]), header[2], words


def compare(before, after):
    start, offset, old = snapshot(before)
    end, other, new = snapshot(after)
    if end <= start or offset != other:
        raise ValueError('counter did not advance or table moved')
    changed = 0
    for index, (left, right) in enumerate(zip(old, new)):
        if left != right:
            yield f'drv={index} {left} -> {right}'
            changed += 1
    yield f'elapsed_ticks={end-start} changed={changed} unchanged={20-changed}'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('before', type=Path)
    parser.add_argument('after', type=Path)
    args = parser.parse_args()
    try:
        for row in compare(args.before.read_text(), args.after.read_text()):
            print(row)
    except ValueError as exc:
        parser.error(str(exc))
