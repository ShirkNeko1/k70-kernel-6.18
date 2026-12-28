# SPDX-License-Identifier: GPL-2.0-only
"""Decode KiwiPwrFail lines from stdin using the bundled firmware API."""
from pathlib import Path
import re
import sys

HEADER = (Path(__file__).resolve().parents[1] /
          'modules/network/wlan/fw-api/fw/wlan_module_ids.h')
REASONS = ('protocol', 'hardware', 'CSS locked', 'MAC0 locked', 'MAC1 locked')
EVENT = re.compile(r'KiwiPwrFail reason=(\d+) votes='
                   r'([\da-fA-F]{8}(?:,[\da-fA-F]{8}){3}) event=0x4015\b')


def module_ids():
    enum = HEADER.read_text().split('WLAN_MODULE_ID_MIN = 0,', 1)[1]
    enum = enum.split('WLAN_MODULE_ID_MAX,', 1)[0]
    enum = re.sub(r'/\*.*?\*/|//[^\n]*', '', enum, flags=re.S)
    names = [s.strip() for s in enum.split(',') if s.strip()]
    if (len(names) < 128 or names[0] != 'WLAN_MODULE_INF = WLAN_MODULE_ID_MIN'
            or any(not re.fullmatch(r'(?:WLAN|WAL)_MODULE_\w+', s) for s in names[1:128])):
        raise ValueError('Check WLAN_MODULE_ID numbering before decoding')
    return ['WLAN_MODULE_INF', *names[1:128]]


def decode(lines):
    names = module_ids()
    for line in lines:
        match = EVENT.search(line)
        if not match:
            continue
        reason = int(match[1])
        label = REASONS[reason] if reason < len(REASONS) else 'unknown'
        words = [int(word, 16) for word in match[2].split(',')]
        votes = [f'{i}={name}' for i, name in enumerate(names)
                 if words[i // 32] & (1 << (i % 32))]
        yield f'{reason} ({label}) votes=' + (', '.join(votes) or 'bitmap-zero')


if __name__ == '__main__':
    for event in decode(sys.stdin):
        print(event)
