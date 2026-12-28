# SPDX-License-Identifier: GPL-2.0-only
"""Pair each panel low-power transition with the first s2idle request."""
import re
import sys


def summarize(lines):
    usb = off = previous = None
    for line in lines:
        marker = re.search(r'K70Time: ms=(\d+) (.*)', line)
        if not marker:
            continue
        now = int(marker[1])
        if previous is not None and now < previous:
            yield 'clock regression: discarded pending window'
            off = usb = None
        previous = now
        fields = dict(re.findall(r'(\w+)=(\S+)', marker[2]))
        if 'usb_online' in fields:
            usb = now if fields['usb_online'] == '0' else None
        if 'screen' in fields:
            if off is not None:
                yield f'off_ms={off} no observed attempt before next screen event'
            off = now if fields['screen'] == '0' else None
        if fields.get('attempt') != '1' or off is None:
            continue
        if fields.get('off') != '1':
            yield f'off_ms={off} inconsistent screen state'
            off = None
            continue
        report = [f'off_ms={off}', f'attempt_ms={now}', f'delay_ms={now-off}']
        if usb is not None:
            report.append(f'usb_offline_to_attempt_ms={now-usb}')
        for key in ('first', 'last'):
            stamp = fields.get(key, '')
            if stamp.isdecimal() and off <= int(stamp) <= now and int(stamp):
                report.append(f'{key}_zero_after_off_ms={int(stamp)-off}')
                if key == 'last':
                    report.append(f'last_zero_to_attempt_ms={now-int(stamp)}')
        yield ' '.join(report)
        off = None
    if off is not None:
        yield f'off_ms={off} no observed attempt before log end'


if __name__ == '__main__':
    reports = list(summarize(sys.stdin))
    if not reports:
        sys.exit('No K70Time screen-off window')
    print(*reports, sep='\n')
