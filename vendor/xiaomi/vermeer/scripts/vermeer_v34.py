# SPDX-License-Identifier: GPL-2.0-only
"""Read an ordered single-boot kernel log. Missing USB state stays unknown."""
import argparse
from pathlib import Path
import re
import sys

from suspend_votes import ROW, decode


def replay(lines):
    usb = 'unknown'
    sources = {}
    domains = {}
    previous = {}
    syncs = {}
    for line in lines:
        m = re.search(r'K70Time: ms=(\d+) usb_online=([01])\b', line)
        if m:
            usb = m[2]
            yield f'usb={usb} edge_ms={m[1]}'
        if 'PM: suspend entry' in line:
            sources.clear()
        m = ROW.search(line.rstrip())
        if m:
            word = int(m[6][16:24], 16)
            yield f'usb={usb} seq={m[1]} phase={m[2]} drv2={decode(word)}'
        m = re.search(r'K70RSCBind: drv=\d+ domain=(\S+)', line)
        if m:
            prefix = line[:m.start()].rstrip().removesuffix(':').split()
            if prefix:
                domains[prefix[-1]] = m[1]
        m = re.search(r'(K70Retry|K70RSCState|K70LPM|K70FreqSync|K70MCSource|K70MCAvg|K70MCScale|KiwiRXPrior)[: ]', line)
        if not m:
            continue
        tag = m[1]
        f = dict(re.findall(r'(\w+)=(\S+)', line[m.end():]))
        try:
            if tag == 'K70Retry' and f['source'] == 'genpd':
                domain = domains.get(f.get('dev'), 'unknown')
                yield f"flush={f['seq']} domain={domain} dirty={f['dirty']} ret={f['ret']}"
            elif tag == 'K70RSCState' and f['bcm'] == 'MC0':
                values = [int(x, 0) for x in f['cmd'].split('/')]
                if len(values) == 3:
                    states = '/'.join(f'{(x >> 8) & 1}{(x >> 16) & 1}' for x in values)
                    yield f"mc0={f['seq']} wake={f['wake']} issued_complete={states}"
            elif tag == 'K70LPM':
                name, now = (int(x, 0) for x in f['name'].split('/'))
                count, ticks = int(f['count'].split('/')[1]), int(f['ticks'].split('/')[1])
                if name == now:
                    syncs.setdefault(f['sync'], {})[int(f['row'])] = now, count, ticks
            elif tag == 'K70FreqSync':
                rows = syncs.pop(f.get('start'), {})
                if f.get('qmp') != '1' or int(f['names'], 0) or len(rows) != 4:
                    previous = {}
                    yield 'lpm=incomplete_or_changed'
                    continue
                for i, (name, count, ticks) in sorted(rows.items()):
                    row = f"sync={f['start']} row={i} mode={name:#x} count={count} ticks={ticks}"
                    old = previous.get(i)
                    if old and name == old[0] and count >= old[1] and ticks >= old[2]:
                        row += f' count_delta={count-old[1]} ticks_delta={ticks-old[2]}'
                    yield row
                previous = rows
            elif tag in ('K70MCAvg', 'K70MCSource'):
                sources[tag] = f, usb
            elif tag == 'K70MCScale':
                avg, state = sources.pop('K70MCAvg')
                peak, other = sources.pop('K70MCSource')
                if (avg['updates'] == peak['updates'] == peak['voted']
                        and state == other == usb and int(peak['votes'])):
                    yield (f"usb={usb} wake={f['wake']} peak_client={peak['dev']} "
                           f"peak={peak['peak']} ties={peak['ties']} sum={avg['sum']} "
                           f"largest_avg={avg['dev']}/{avg['avg']} sample_ns={avg['sample_ns']}")
            elif tag == 'KiwiRXPrior':
                start, end, pending, delay = (int(f[k]) for k in ('start', 'end', 'pending_ns', 'delay_ns'))
                if 0 < start <= end <= int(f['current_start']) <= pending + delay:
                    overlap = max(0, end - max(pending, start))
                    yield (f"thread={f['thread']} pending_ns={pending} dequeue_delay_ns={delay} "
                           f"prior_ns={end-start} overlap_ns={overlap} prior_rq_ns={f['rq_ns']} "
                           f"prior_exec_ns={f['exec_ns']} switches={f['switches']}")
        except (KeyError, IndexError, ValueError):
            yield f'incomplete={tag}'


def ddr_record(text):
    header = re.findall(r'^counter=(\d+) soc=0x48 ddr=0xb8 ', text, re.M)
    records = re.findall(r'^off=(0x(?:48|68|88)) type=(0x[0-9a-f]+) count=(\d+) '
                         r'entered=(\d+) exited=(\d+) accumulated=(\d+)$', text, re.M)
    ddr = [r for r in records if int(r[1], 16) & 0xffffff == 0x726464]
    if len(header) != 1 or len(ddr) != 1:
        return None
    off, kind, *values = ddr[0]
    return int(header[0]), off, kind, *map(int, values)


def compare_records(before, after):
    # This independent SoC record does not define what each LPM mode means.
    a, b = ddr_record(before), ddr_record(after)
    if (not a or not b or a[0] >= b[0] or a[1:3] != b[1:3]
            or any(y < x for x, y in zip(a[3:], b[3:]))):
        return 'ddr_record=unpaired'
    return (f'ddr_entries={b[3]-a[3]} accumulated_ticks={b[6]-a[6]} '
            f'entered={a[4]}/{b[4]} exited={a[5]}/{b[5]} self_refresh=unverified')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--records', type=Path, nargs=2, metavar=('BEFORE', 'AFTER'))
    args = parser.parse_args()
    if args.records:
        print(compare_records(*(p.read_text() for p in args.records)))
    for row in replay(sys.stdin):
        print(row)
