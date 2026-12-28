# SPDX-License-Identifier: GPL-2.0-only
"""Reduce one boot's logcat -v time stream to OEM request metadata only."""
from collections import defaultdict
from datetime import datetime
import re
import sys

from qcril_locks import REQ, STAMP, bursts, millis

SERIAL = re.compile(r'\bserial(?: no)?\s*[:=]\s*(\d+)\b', re.I)
MESSAGE = re.compile(r'\b(?:msg_id|msgId|messageId)\s*[:=]\s*(0x[\da-f]+|\d+)\b', re.I)
OEM = re.compile(r'\b(?:oemHookId|requestId|request_id)\s*[:=]\s*(0x[\da-f]+|\d+)\b', re.I)
HEADER = re.compile(r'\b514f454d484f4f4b([0-9a-f]{8})04000000[0-9a-f]{8}\b', re.I)


def time(s):
    return datetime.strptime('2000-' + s, '%Y-%m-%d %H:%M:%S.%f')


def metadata(lines):
    # The Ex constructor logs the subscription and IDs in separate calls.
    # Only join them on the same logcat thread. Never emit the package or bytes.
    slots = {}
    for line in lines:
        stamp = STAMP.match(line)
        if stamp and 'MirilMsgTunnelIfaceManager' in line and 'sendOemRilRequestRawEx' in line:
            thread = re.match(r'\s*(\d+)\s+(\d+)\s+[VDIWEF]\s', line[stamp.end():])
            if thread:
                key = thread.groups()
                slot = re.search(r', sub = (\d+)\b', line)
                ids = re.search(r'requestId = (-?\d+), msgId = (-?\d+)\b', line)
                if slot:
                    slots[key] = stamp[1], slot[1]
                elif ids and key in slots:
                    start, sub = slots.pop(key)
                    if 0 <= millis(time(stamp[1]), time(start)) <= 50:
                        yield f'{stamp[1]} sub={sub} ex_request={ids[1]} ex_msg={ids[2]}'
        if not stamp or not re.search(r'QcrilOemhookMsgTunnel|QtiOemHookAidl|MiRilHook|OemHook', line, re.I):
            continue
        serial = SERIAL.search(line)
        if not serial or re.search(r'response|unsolicited|onPkHook', line, re.I):
            continue
        fields = []
        for pattern, name in ((MESSAGE, 'msg'), (OEM, 'oem')):
            match = pattern.search(line)
            if match:
                fields.append(f'{name}={match[1]}')
        header = HEADER.search(line)
        if header:
            fields.append('header=' + str(int.from_bytes(bytes.fromhex(header[1]), 'little')))
        if fields:
            yield f'{stamp[1]} serial={serial[1]} ' + ' '.join(fields)


def identities(lines, meta):
    index = defaultdict(list)
    constructors = []
    requests = [(time(t[1]), r[1], r[2]) for line in lines
                if (t := STAMP.match(line)) and (r := REQ.search(line)) and r[3] == '20']
    for row in meta:
        ex = re.fullmatch(r'(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) sub=(\d+) ex_request=(-?\d+) ex_msg=(-?\d+)', row.strip())
        if ex:
            constructors.append((time(ex[1]), *ex.groups()[1:]))
        event = re.fullmatch(r'(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) serial=(\d+) ((?:(?:msg|oem|header)=(?:0[xX][\da-fA-F]+|\d+) ?)+)', row.strip())
        if event:
            index[event[2]].append((event[1], event[3]))
    for row in bursts(lines):
        tail = re.search(r'burst_slot=(\d+) tail_serial=(\d+)', row)
        if not tail:
            continue
        sent = time(STAMP.match(row)[1])
        ids = defaultdict(set)
        for stamp, fields in index[tail[2]]:
            if abs(millis(time(stamp), sent)) > 100:
                continue
            for field in fields.split():
                key, value = field.split('=')
                ids[key].add(int(value, 16 if value.lower().startswith('0x') else 10))
        def label(key):
            values = ids[key]
            return next(iter(values)) if len(values) == 1 else 'ambiguous' if values else 'unknown'
        candidates = []
        for when, sub, request, msg in constructors:
            if sub != tail[1] or not 0 <= millis(sent, when) <= 100:
                continue
            possible = [serial for t, slot, serial in requests
                        if slot == sub and 0 <= millis(t, when) <= 100]
            candidates.append((request, msg) if possible == [tail[2]] else None)
        ex_label = 'unknown'
        if candidates:
            ex_label = ('/'.join(candidates[0]) if len(candidates) == 1 and candidates[0]
                        else 'ambiguous')
        yield (f'slot={tail[1]} tail={tail[2]} serial_msg_id={label("msg")} '
               f'oem_id={label("oem")} header_id={label("header")} ex_candidate={ex_label}')


if __name__ == '__main__':
    for record in metadata(sys.stdin):
        print(record)
