# SPDX-License-Identifier: GPL-2.0-only
"""Match RTC IRQs to selected and fired alarmtimer deadlines in a mono trace."""
import re
import sys

ALARM = re.compile(r'alarmtimer_(start|cancel|suspend|fired): alarmtimer'
                   r'(?::(\w+))? type:(\w+) expires:(\d+)')
TASK = re.compile(r'^\s*(.+?)-\d+\s+\(\s*(\d+)\)')


def decode(lines):
    active = {}
    deadline = None
    fired = []
    irq = False
    for line in lines:
        if 'entries-in-buffer/entries-written:' in line:
            kept, written = map(int, line.split(':', 1)[1].split()[0].split('/'))
            if kept != written:
                raise ValueError('trace overrun')
        if 'suspend_resume: suspend_enter[' in line and line.rstrip().endswith('begin'):
            deadline = None
        if 'irq_handler_entry: irq=21 name=pm8xxx_rtc_alarm' in line:
            irq = True
        if 'suspend_resume: thaw_processes[' in line and line.rstrip().endswith('end'):
            if irq:
                yield deadline, fired[0] if len(fired) == 1 else 'unknown'
            irq, deadline, fired = False, None, []
        match = ALARM.search(line)
        if not match:
            continue
        event, key, clock, expiry = match.groups()
        when = (clock, int(expiry))
        if event == 'suspend':
            deadline, fired = when, []
        elif event == 'start':
            task = TASK.match(line)
            active[key] = (when, task.groups() if task else 'unknown')
        else:
            start, owner = active.pop(key, (None, 'unknown'))
            if event == 'fired' and deadline == when:
                fired.append(owner if start == when else 'unknown')


if __name__ == '__main__':
    with open(sys.argv[1], encoding='utf-8', errors='replace') as stream:
        for deadline, owner in decode(stream):
            print(deadline, owner)
