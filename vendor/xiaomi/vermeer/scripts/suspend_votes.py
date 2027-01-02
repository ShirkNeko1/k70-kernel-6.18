# SPDX-License-Identifier: GPL-2.0-only
"""Read one boot's s2idle log. Never pair DRV rows across suspend attempts."""
import re
import sys

ROW = re.compile(r'K70DRV: seq=(\d+) phase=(late|early) counter=(\d+) ticks=(\d+) '
                 r'off=(0x[0-9a-f]+) words=([0-9a-f]{160})$')
WIFI = re.compile(r'Kiwi(?:Fast \d+ (?:host_err=-?\d+|gate=\w+ err=-?\d+|finish=-\d+)'
                  r'|Fast \d+ noirq=\w+ err=-?\d+(?: suspended=\d)?|RX thread=\d+ queued=\d+ threads=\d+'
                  r'|Reject stage=\w+ type=\d+ result=-?\d+)')


def decode(word):
    if word in (0xdeaddead, 0xffffdead):
        return f'{word:08x}(sentinel)'
    return f'{word:08x}({(word >> 14) & 0x3fff},{word & 0x3fff})'


def bcm_div(value, divisor):
    # Match bcm-voter.c including the minimum nonzero vote.
    return max(1, value // divisor) if value else 0


def mc_evidence(block, matches):
    """DRV and RPMh sequences are independent. Join only inside one PM attempt."""
    votes = re.findall(r'K70Vote: seq=(\d+) bcm=MC0 addr=1 sleep=(0x[\da-f]+) n=1 '
                       r'at=\d+/\d+ wake=(0x[\da-f]+) n=1 at=\d+/\d+ ret=0\b', block)
    if len(votes) != 1 or block.count('bcm=MC0 addr=') != 1:
        return
    seq, sleep, wake = votes[0]
    if re.findall(r'K70TCS: seq=(\d+) dirty=\d+ ret=0\b', block) != [seq]:
        return
    raw = [int(row[6][16:24], 16) for row in matches]
    if any(v in (0xffffdead, 0xdeaddead) for v in raw):
        yield '  mc0=sentinel'
        return
    # Ignore COMMIT, retain VALID, X and Y.
    mask = 0x2fffffff
    def compare(word):
        return ''.join('Y' if (v & mask) == (int(word, 16) & mask) else 'N' for v in raw)
    yield f'  mc0={seq} wake={wake} sleep={sleep} wake_match={compare(wake)} sleep_match={compare(sleep)}'
    rsc = re.findall(r'K70RSC: seq=(\d+) id=(\d+) dev=(\S+) mc_addr=(0x[\da-f]+)', block)
    source = re.findall(r'K70MCSource: dev=(\S+) tag=(\S+) avg=(\d+) peak=(\d+) ties=(\d+) '
                        r'init=(\d+) updates=(\d+) voted=(\d+) votes=(\d+)', block)
    scale = re.findall(r'K70MCScale: peak=(\d+) width=(\d+) bus=(\d+) channels=(\d+) '
                       r'scale=(\d+) unit=(\d+) amc=(\d+/\d+) wake=(\d+)/(\d+) '
                       r'sleep_raw=(\d+/\d+)', block)
    if not (len(source) == len(scale) == len(rsc) == 1 and rsc[0][0] == seq):
        return
    dev, tag, avg, request, ties, init, updates, voted, votes = source[0]
    peak, width, bus, channels, factor, unit = map(int, scale[0][:6])
    amc, x, y, original = scale[0][6:]
    yield (f'  rsc={rsc[0][2]} id={rsc[0][1]} peak_client={dev} tag={tag} '
           f'request={request} peak={peak} ties={ties} init={init} amc={amc} sleep_raw={original}')
    if not all((bus, width, channels, factor, unit, int(votes))) or updates != voted:
        yield '  mc_scale=stale_or_missing'
        return
    computed = bcm_div(bcm_div(peak * width, bus) * factor, unit)
    programmed = int(wake, 16)
    same_vote = ((programmed >> 14) & 0x3fff, programmed & 0x3fff) == (
        min(int(x), 0x3fff), min(int(y), 0x3fff))
    consistent = (same_vote and computed == int(y) and ties == '1' and int(init) < peak
                  and int(request) == peak and compare(wake) == 'Y' * len(raw) and rsc[0][1] == '2'
                  and bool(programmed & (1 << 29)))
    yield (f'  width={width} bus={bus} scale={factor} unit={unit} calculated_y={computed} '
           f'wake_y={y} consistent={int(consistent)}')

    # Resume may change average bandwidth before AOP answers the query.
    early = raw[-1]
    peak_match = bool(early & (1 << 29)) and (early & 0x3fff) == int(y)
    yield (f'  drv2_early_peak_match={int(peak_match)} samples={len(raw)} '
           f'sleep_valid={int(bool(int(sleep, 16) & (1 << 29)))}')
    clients = re.findall(r'K70MCAvg: sample_ns=\d+ updates=(\d+) sum=\d+ dev=(\S+) '
                         r'tag=(0x[0-9a-f]+) avg=(\d+) peak=(\d+)', block)
    if len(clients) != 1:
        return
    generation, client, tags, ab, ib = clients[0]
    if generation != updates or not int(tags, 16) & 4:
        return
    sx = bcm_div(bcm_div(int(ab) * width, bus * channels) * factor, unit)
    sy = bcm_div(bcm_div(int(ib) * width, bus) * factor, unit)
    cmd = int(sleep, 16)
    if (cmd & (1 << 29) and original == f'{sx}/{sy}' and
            (cmd >> 14) & 0x3fff == sx and cmd & 0x3fff == sy):
        yield f'  mc0_sleep_candidate={client} tag={tags} x={sx} y={sy}'


def boundaries(block):
    if 'K70Boundary:' not in block:
        return
    for name, code in [('aosd', '64736f61'), ('cxsd', '64737863'), ('ddr', '20726464')]:
        samples = re.findall(r'K70Boundary: phase=(\w+) type=0x' + code +
                             r' count=(\d+) ticks=(\d+)', block)
        if [s[0] for s in samples] != ['late', 'early']:
            yield f'  {name} incomplete'
            continue
        a, b = samples
        count, ticks = (int(b[i]) - int(a[i]) for i in (1, 2))
        if min(count, ticks) < 0:
            yield f'  {name} counter_reset_or_wrap'
        else:
            yield f'  {name} delta_count={count} delta_ticks={ticks}'
        clocks = re.findall(r'K70Boundary: phase=(\w+) type=0x' + code +
                            r' count=\d+ ticks=\d+ entered=(\d+) exited=(\d+) now=(\d+)', block)
        if len(clocks) == 2:
            (_, e0, x0, t0), (_, e1, x1, t1) = clocks
            e0, x0, t0, e1, x1, t1 = map(int, (e0, x0, t0, e1, x1, t1))
            if t1 <= t0 or max(e0, x0) > t0 or max(e1, x1) > t1 or e1 < e0 or x1 < x0:
                state = 'invalid'
            elif e1 == x1 == 0:
                state = 'no_timestamp'
            elif (e0, x0) == (e1, x1):
                state = 'unchanged'
            elif t0 <= e1 <= x1 <= t1:
                state = 'entry_exit_in_window'
            else:
                state = 'partial'
            yield f'  {name} timestamps={state} window_ms={(t1-t0)/19200:.3f}'
    for refs, incomplete in re.findall(r'K70XO: refs=(\d+) incomplete=(\d+)', block):
        yield f'  xo_refs={refs} incomplete={incomplete}'
    for phase, full, domains in re.findall(r'K70Domain: phase=(\w+) full=(\d) (.*)', block):
        yield f'  {phase} truncated={full} domains={domains}'
    for name, raw in re.findall(r'K70Vote: seq=\d+ bcm=(\w+) addr=1 sleep=(\w+) n=1 .*? ret=0', block):
        from rpmh_extra import decode as decode_vote
        yield f'  {name} sleep={decode_vote("BCM", int(raw, 0))}'


def display_steps(block):
    """Only compare existing completion samples within one PM attempt."""
    for line in re.findall(r'K70(?:SyncPD|GDSC|MDSS): [^\n]+', block):
        yield '  ' + line
    steps = re.findall(r'K70SyncPD: domain=(mdss_gdsc|mmcx|cx) step=off on=0 .*? ret=0\b', block)
    reads = re.findall(r'K70GDSC: target=(on|off) ret=(-?\d+) cfg=\w+ up=([01]) down=([01])', block)
    if not reads and 'K70SyncPD:' not in block and 'K70MDSS:' not in block:
        return
    state = 'unobserved'
    if reads:
        state = 'inconclusive'
        if len(reads) == block.count('K70GDSC:') and all(r[1] == '0' for r in reads):
            confirmed = ('off', '0', '0', '1')
            if confirmed in reads:
                state = 'down_seen'
                if ('on', '0', '1', '0') in reads[reads.index(confirmed)+1:]:
                    state = 'down_then_up'
    yield f'  mdss_hw={state} software_off_order={",".join(steps) or "none"}'


def rx_timing(text):
    # The first dequeue can follow PM exit. Join by the pending sample time.
    next_rx = {}
    for stamp, dequeue, left, thread in re.findall(
            r'KiwiRXNext pending_ns=(\d+) dequeue_ns=(\d+) left=(\d+)(?: thread=(\d+))?', text):
        next_rx.setdefault((thread or '0', stamp), []).append((int(dequeue), left))
    for thread, stamp, enq, deq, queued in re.findall(
            r'KiwiRX(\d+) pending_ns=(\d+) enq_ns=(\d+) deq_ns=(\d+) queued=(\d+)', text):
        t = int(stamp)
        row = f'rx{thread}_pending_ns={stamp} queued={queued}'
        for key, value in [('enqueue', int(enq)), ('dequeue', int(deq))]:
            if 0 < value <= t:
                row += f' since_last_{key}_us={(t-value)//1000}'
        hits = next_rx.get((thread, stamp), [])
        if len(hits) == 1 and hits[0][0] >= t:
            row += f' next_dequeue_us={(hits[0][0]-t)//1000} left={hits[0][1]}'
        else:
            row += ' next_dequeue_us=unknown'
        yield row


def machine_clock(block):
    stamps = re.findall(r'K70TCSClock: seq=(\d+) paired=1 entry=(\d+) flush=(\d+) exit=(\d+) post=(\d+)', block)
    if len(stamps) != 1 or block.count('K70TCSClock:') != 1:
        return None
    seq, *times = stamps[0]
    a, b, c, d = map(int, times)
    if (0 < a <= b <= c <= d and block.count('K70TCS:') == 1
            and re.search(r'K70TCS: seq=' + seq + r' dirty=[01] ret=0\b', block)):
        return seq, a, b, c, d


def retry_timing(block):
    """Compare timestamps only within a verified machine_suspend window."""
    clock = machine_clock(block)
    if not clock:
        return
    seq, entry, flush, end, _ = clock
    timers = [int(t) for t in re.findall(
        r'K70TimerPending: [^\n]*?canceled=1 resume_work=1 tick=(\d+)\b', block)]
    timers = [t for t in timers if entry <= t <= end]
    for tick in timers:
        phase = 'before_final_flush' if tick < flush else 'after_final_flush'
        yield f'  seq={seq} resume_timer={phase} exit_delta_ms={(end-tick)/19200:.3f}'
    for cpu, rc, start, stop in re.findall(
            r'K70PSCIError: cpu=(\d+) ret=(-\d+) begin=(\d+) end=(\d+)', block):
        a, b = int(start), int(stop)
        if not entry <= a <= b <= end:
            yield f'  seq={seq} cpu={cpu} psci_error={rc} timing=unpaired'
            continue
        relation = 'unknown'
        if len(timers) == 1:
            relation = 'before' if timers[0] < a else 'during' if timers[0] <= b else 'after'
        yield f'  seq={seq} cpu={cpu} psci_error={rc} timer_vs_call={relation}'


def genpd_evidence(block):
    """Keep retry samples separate from the last TCS in a machine window."""
    clock = machine_clock(block)
    rows = re.findall(r'K70RSCOn: seq=(\d+) flush=(\d+) on=(\d+) '
                      r'solver_cfg=(\w+)/(\w+) valid=(\w+) issued=(\w+) complete=(\w+)\b', block)
    for seq, flush, on, *words in rows:
        retry = re.findall(r'K70Retry: report=(\d+) seq=' + seq +
                           r' base=\d+ open=1 dirty=[01] ret=0 tick=(\d+) .*?source=genpd\b', block)
        if (not clock or retry != [(clock[0], flush)] or
                sum(row[0] == seq for row in rows) != 1 or
                not clock[1] <= int(flush) <= int(on) <= clock[3] or
                (seq == clock[0] and int(flush) != clock[2]) or
                not all(re.fullmatch(r'0|0x[0-9a-f]{1,8}', w) for w in words)):
            yield f'  genpd_seq={seq} unpaired'
            continue
        a, b, valid, issued, complete = (int(w, 0) for w in words)
        if not 0 < valid <= 0xfff or (issued | complete) & ~valid or 0xffffffff in (a, b):
            yield f'  genpd_seq={seq} invalid'
            continue
        result = 'no_new_evidence'
        if issued or complete:
            result = f'issue_edge={issued:#x} completion_edge={complete:#x}'
        yield f'  genpd_seq={seq} solver={(a >> 24) & 1}/{(b >> 24) & 1} {result}'


def channel_evidence(block):
    """Only compare channel 0 inside the final verified machine window."""
    if 'K70RSCComplete:' not in block:
        return
    clock = machine_clock(block)
    if not clock:
        yield '  rsc_channel=unpaired'
        return
    seq = clock[0]
    prefix = f'K70RSCComplete: seq={seq} '
    rows = re.findall(prefix + r'flush=([0-3]) psci=(-1|[0-3]) exit=([0-3]) ret=0\b', block)
    if block.count(prefix) != 1 or len(rows) != 1:
        yield '  rsc_channel=unpaired'
        return
    initial, psci, end = map(int, rows[0])
    rising = end & ~initial
    if psci >= 0:
        rising |= psci & ~initial
    for bit, label in ((2, 'sleep'), (1, 'wake')):
        status = 'raw_rising_bit' if rising & bit else 'no_new_evidence'
        yield f'  rsc_channel=0 seq={seq} {label}={status}'


def psci_evidence(block):
    """Correlate the last RSC flush and the return before genpd resume."""
    if 'K70PSCI:' not in block:
        return
    clock = machine_clock(block)
    rows = re.findall(r'K70PSCI: seq=(\d+) cpu=\d+ state=(0x41000044|0x4100c344) '
                      r'begin=(\d+) end=(\d+) valid=(\w+) issued=(\w+) complete=(\w+)', block)
    if not clock or len(rows) != 1 or block.count('K70PSCI:') != 1:
        yield '  psci=unpaired'
        return
    seq, state, start, end, *masks = rows[0]
    if (clock[0] != seq or not clock[2] <= int(start) <= int(end) <= clock[3] or
            not all(re.fullmatch(r'0|0x[0-9a-f]{1,3}', m) for m in masks)):
        yield '  psci=unpaired'
        return
    valid, issued, complete = (int(m, 0) for m in masks)
    if not valid or (issued | complete) & ~valid:
        yield '  psci=invalid_slots'
        return
    yield f'  psci_request={state} call_ms={(int(end)-int(start))/19200:.3f}'
    for i, name in enumerate(('CN0', 'SH0', 'SN0', 'MC0', 'MC4', 'SH5')):
        for j, phase in enumerate(('sleep', 'wake')):
            bit = 1 << (2*i+j)
            if valid & bit:
                result = ('completion_edge' if complete & bit else
                          'issue_edge' if issued & bit else 'no_new_evidence')
                yield f'  psci_slot={name}/{phase} {result}'


def interval_evidence(block):
    yield from psci_evidence(block)
    clock = machine_clock(block)
    if clock:
        seq, a, b, c, d = clock
        yield (f'  tcs_seq={seq} entry_to_flush_us={(b-a)/19.2:.1f} '
               f'flush_to_exit_ms={(c-b)/19200:.3f} exit_to_post_ms={(d-c)/19200:.3f}')
    elif 'K70TCSClock:' in block:
        yield '  tcs_clock=unpaired'
    tables = re.findall(r'K70DDRTable: phase=(late|early) soc=0x48 ddr=0xb8 modes=(\d+) stable=1 '
                        r'lpm=(\d+)/(\d+) freq=(\d+)/(\d+) counter=(\d+)', block)
    if 'K70DDRTable:' in block:
        if (len(tables) != 2 or block.count('K70DDRTable:') != 2 or
                [r[0] for r in tables] != ['late', 'early'] or tables[0][1] != tables[1][1]):
            yield '  ddr_table=incomplete'
        else:
            n, t, f, u, dt = [int(y)-int(x) for x, y in zip(tables[0][2:], tables[1][2:])]
            if min(n, t, f, u) < 0 or dt <= 0:
                yield '  ddr_table=reset_or_invalid'
            else:
                yield f'  ddr_table_delta lpm={n}/{t} freq={f}/{u} window_ms={dt/19200:.3f}'
    changes = re.findall(r'KiwiInitial stage=(set|clear) ns=(\d+)', block)
    for begin, check, end, err in re.findall(
            r'KiwiInitial stage=noirq begin=(\d+) check=(\d+) ns=(\d+) err=(-?\d+)', block):
        a, b, c = map(int, (begin, check, end))
        if not a <= b <= c:
            continue
        prior = [(int(t), k) for k, t in changes if int(t) <= c]
        row = f'  wifi_noirq={err} hif_us={(b-a)//1000} check_us={(c-b)//1000}'
        if prior:
            t, k = max(prior)
            when = 'pre' if t < a else 'hif' if t < b else 'check'
            row += f' last_marker={k} phase={when} before_return_us={(c-t)//1000}'
        yield row


def slot_evidence(block):
    """An already set CMD_STATUS bit cannot prove execution this cycle."""
    seqs = re.findall(r'K70TCS: seq=(\d+) dirty=[01] ret=0\b', block)
    pattern = (r'K70Slot: seq=(\d+) bcm=(\w+) wake=([01]) enabled=([01]/[01]) '
               r'expected=(\w+) addr=(\w+)/(\w+) data=(\w+)/(\w+) status=(\w+)/(\w+)')
    rows = re.findall(pattern, block)
    if not rows:
        return
    keys = [r[:3] for r in rows]
    for seq, name, wake, enabled, *words in rows:
        label = f'  slot={name}/{"wake" if wake == "1" else "sleep"} seq={seq}'
        votes = re.findall(r'K70Vote: seq=' + seq + ' bcm=' + name +
                           r' addr=1 sleep=(\w+) n=1 at=\d+/\d+ wake=(\w+) n=1 at=\d+/\d+ ret=0\b', block)
        if (seqs != [seq] or keys.count((seq, name, wake)) != 1 or len(votes) != 1 or
                not all(re.fullmatch(r'0|0x[0-9a-f]{1,8}', v) for v in words + list(votes[0]))):
            yield label + ' unverified'
            continue
        expected, a, b, x, y, start, end = [int(v, 0) for v in words]
        if not expected or enabled != '1/1' or a != expected or b != a or x != y or x != int(votes[0][int(wake)], 0):
            yield label + ' disabled_or_changed'
            continue
        clock = machine_clock(block)
        if clock and clock[0] == seq:
            exits = re.findall(r'K70SlotExit: seq=' + seq + ' bcm=' + name + ' wake=' + wake +
                               r' enabled=([01]) addr=(\w+) data=(\w+) status=(\w+)', block)
            if len(exits) == 1 and all(re.fullmatch(r'0|0x[0-9a-f]{1,8}', w) for w in exits[0][1:]):
                en, addr, data, edge = [int(w, 0) for w in exits[0]]
                if en and addr == a and data == x:
                    yield (label + f' exit_status={edge:#x} new_at_exit={edge & ~start & 0x10100:#x}'
                           f' new_after_exit={end & ~edge & 0x10100:#x}')
                else:
                    yield label + ' exit_changed'
        rising = end & ~start
        result = ('completion_edge' if rising & (1 << 16) else
                  'issue_edge' if rising & (1 << 8) else 'no_new_evidence')
        yield label + f' {result} status={start:#x}/{end:#x}'


def wake_context(block):
    for tag in ('K70PCIeClk', 'K70TCSExec', 'K70WakeRoute', 'K70AOP',
                'K70DDRBetween', 'K70DDRPublish', 'K70RSCOn',
                'K70AOPSync', 'K70DDRSync', 'K70DDRSyncLPM', 'K70PSCIStats', 'K70PSCIRetry',
                'K70PSCIError', 'K70PDCWake', 'K70PSCIResult', 'K70RSCGenpd', 'K70RSCComplete', 'K70TimerPending',
                'K70Alarm', 'K70Timer', 'K70Touch', 'K70LinkFail', 'K70AOSSClients'):
        for line in re.findall(tag + r': [^\n]+', block):
            yield '  ' + line
    for cookie in set(re.findall(r'K70Alarm: .*?source=timerfd cookie=([1-9]\d*) ', block)):
        if re.search(r'K70Timer: .*?cookie=' + cookie + r' ', block):
            yield f'  earliest_alarm_fired_cookie={cookie}'
    for reason in ('event4', '[timerfd]'):
        if not re.search(r'Abort: [^\n]*' + re.escape(reason) + r'(?:\s|$)', block):
            continue
        prefix = 'K70Timer:' if reason == '[timerfd]' else 'K70Touch:'
        rows = [line for line in block.split('Abort:', 1)[0].splitlines() if prefix in line]
        yield f'  source={reason} preceding_records={len(rows)}'


def arc_cache(block):
    """Match APSS cache values to their writers, never to an AOP vote."""
    from collections import defaultdict

    sources = re.findall(r'K70ARCSource: seq=(\d+) ([^\n]+)', block)
    if not sources:
        return
    values = defaultdict(list)
    for seq, rail, data in re.findall(r'K70ARC: seq=(\d+) rail=(\w+) ([^\n]+)', block):
        values[seq, rail].append(data.strip())
    clock = machine_clock(block)
    for seq, details in sources:
        rail = re.match(r'rail=(\w+) ', details)
        if not rail:
            continue
        key = seq, rail[1]
        if (not clock or clock[0] != seq or len(values[key]) != 1 or
                block.count(f'K70ARCSource: seq={seq} rail={rail[1]} ') != 1 or
                not re.search(r'\boverflow=0\b', details)):
            continue
        match = re.fullmatch(r'addr=1 seen=1 sleep=(0x[0-9a-f]+) wake=(0x[0-9a-f]+) '
                             r'valid=([01])', values[key][0])
        if not match:
            continue
        sleep, wake, valid = (int(value, 0) for value in match.groups())
        if max(sleep, wake) >= 0xffffffff or valid != (sleep != wake):
            continue
        pair = 'transition' if valid else 'equal'
        if f'pair={pair}' not in details.split():
            continue
        yield key, f'sleep={sleep:#x} wake={wake:#x} pair={pair}'


def context(block):
    from suspend_residency import summarize as residency

    for reason in re.findall(r'Abort: (?:Last active Wakeup Source|Pending Wakeup Sources): (\S+)', block):
        yield f'  abort_source={reason}'
    for line in re.findall(r'K70(?:Links|ARCInput): [^\n]+', block):
        yield '  ' + line
    seqs = re.findall(r'K70TCS: seq=(\d+) dirty=[01] ret=0\b', block)
    cache = dict(arc_cache(block))
    for seq, details in re.findall(r'K70ARCSource: seq=(\d+) ([^\n]+)', block):
        status = ('snapshot' if seqs == [seq] and block.count('K70TCS:') == 1
                  and 'overflow=0' in details.split() else 'unverified')
        yield f'  arc={status} seq={seq} {details}'
        rail = re.match(r'rail=(\w+) ', details)
        if rail:
            result = cache.get((seq, rail[1]), 'unverified')
            yield f'  apss_cache seq={seq} rail={rail[1]} {result}'
    pairs, bad, totals = residency(block.splitlines())
    if pairs == 1 and not bad:
        for name in ('apss', 'modem', 'adsp', 'adsp_island', 'cdsp'):
            if name in totals:
                _, count, ms, ticks = totals[name]
                yield f'  subsystem={name} entries={count} sleep_ms={ms} window_ms={ticks / 19200:.1f}'


def cpuss_raw_evidence(block):
    rows = re.findall(r'K70CPUSSRaw: seq=(\d+) phase=(late|early) counter=(\d+) '
                      r'mask=(\w+) c4=([\d/]+) d4=(\d+)\b', block)
    if not rows:
        return
    if (len(rows) != 2 or rows[0][:2] != (rows[1][0], 'late') or rows[1][1] != 'early'
            or int(rows[0][2]) >= int(rows[1][2]) or rows[0][3] != rows[1][3]):
        yield '  cpuss_raw=unpaired'
        return
    try:
        mask = int(rows[0][3], 0)
        a, b = [list(map(int, r[4].split('/') + [r[5]])) for r in rows]
        if len(a) != 9 or len(b) != 9 or not 0 < mask <= 0x1ff:
            raise ValueError
    except ValueError:
        yield '  cpuss_raw=invalid'
        return
    fields = []
    for i, (old, new) in enumerate(zip(a, b)):
        if mask & (1 << i):
            name = 'd4' if i == 8 else f'cpu{i}_c4'
            delta = new - old
            value = delta if delta > 0 else ('unchanged' if not delta else 'reset_or_wrap')
            fields.append(f'{name}={value}')
    yield f'  cpuss_raw seq={rows[0][0]} enable=unknown ' + ' '.join(fields)


def cpuss_evidence(block):
    rows = re.findall(r'K70CPUSS: seq=(\d+) phase=(late|early) ([^\n]+)', block)
    if not rows:
        return
    if len(rows) != 2 or rows[0][:2] != (rows[1][0], 'late') or rows[1][1] != 'early':
        yield '  cpuss=unpaired'
        return
    a, b = [dict(re.findall(r'(\w+)=(\S+)', row[2])) for row in rows]
    try:
        if (any(a[k] != b[k] for k in ('cfg', 'cfg_rc', 'cpu_mask')) or
                int(b['counter']) <= int(a['counter'])):
            yield '  cpuss=unpaired'
            return
        count, ticks = (int(x, 0) for x in a['cfg'].split('/'))
        cr, tr = map(int, a['cfg_rc'].split('/'))
        fields = [k for i, k in enumerate(('d1', 'd2d', 'd3', 'd4'))
                  if not cr and count & (1 << i)]
        fields += [k for bit, k in ((1, 'd2_ticks'), (4, 'd4_ticks'))
                   if not tr and ticks & bit]
        if int(a['cpu_mask'], 0):
            fields.append('c4_sum')
        delta = {k: int(b[k]) - int(a[k]) for k in fields}
    except (KeyError, ValueError):
        yield '  cpuss=unpaired'
        return
    if not delta:
        yield '  cpuss=unavailable'
        return
    yield f"  cpuss seq={rows[0][0]} cpu_mask={a['cpu_mask']} " + ' '.join(
        f'{k}={n}' if n >= 0 else f'{k}=reset_or_wrap' for k, n in delta.items())


def handoff_evidence(block):
    """Only compare a bank against its own flush. An enable is not a trigger."""
    for line in block.splitlines():
        if 'K70XOEdge:' in line:
            yield '  xo_edge ' + line.split('K70XOEdge:', 1)[1].strip()
        if 'K70PDCRoutes:' in line:
            yield '  pdc_routes ' + line.split('K70PDCRoutes:', 1)[1].strip()
        if 'K70Banks:' not in line:
            continue
        row = re.search(r'K70Banks: seq=(\d+) on=([01]) expected=(\w+)/(\w+) '
                        r'pre=(\w+)/(\w+) post=(\w+)/(\w+) busy=(\w+)/(\w+)\s*$', line)
        if not row or not all(re.fullmatch(r'0|0x[0-9a-f]{1,8}', w) for w in row.groups()[2:]):
            yield '  banks=invalid'
            continue
        seq, on, *words = row.groups()
        a, b, x, y, u, v, busy, after = (int(w, 0) for w in words)
        changed = f'{x ^ u:#x}/{y ^ v:#x}' if on == '1' else 'unknown'
        yield (f'  banks_seq={seq} missing={a & ~x:#x}/{b & ~y:#x} '
               f'extra={x & ~a:#x}/{y & ~b:#x} changed={changed} '
               f'busy={busy:#x}/' + (hex(after) if on == '1' else 'unknown'))


def resume_cancel(block):
    """An Android abort string may be emitted at exit for the same wakeup."""
    clock = machine_clock(block)
    if not clock:
        return
    seq, entry, flush, end, _ = clock
    edges = re.findall(r'K70RSCOn: seq=(\d+) flush=(\d+) on=(\d+) ', block)
    if not edges or len(edges) != block.count('K70RSCOn:'):
        return
    intervals = []
    for n, start, on in edges:
        start, on = int(start), int(on)
        if not entry <= start <= on <= end:
            return
        if n != seq and not re.search(r'K70Retry: report=' + seq + ' seq=' + n +
                                      r' base=\d+ open=1 dirty=[01] ret=0 tick=' +
                                      str(start) + r' .*?source=genpd\b', block):
            return
        intervals.append((start, on, n))
    intervals.sort()
    if (intervals[-1][0] != flush or intervals[-1][2] != seq or
            len(set(n for _, _, n in intervals)) != len(edges) or
            any(a[1] >= b[0] for a, b in zip(intervals, intervals[1:]))):
        return
    for match in re.finditer(
            r'K70TimerPending: id=\d+ gen=\d+ cookie=(\d+) clock=0 creator=\d+ setter=(\d+) '
            r'fd=(-?\d+) canceled=1 resume_work=1 tick=(\d+) age_ms=\d+ offsets=1 repeat=0 '
            r'real_delta_ns=(-?\d+) boot_delta_ns=(-?\d+)', block):
        cookie, setter, fd, tick, real, boot = map(int, match.groups())
        if not entry <= tick <= end:
            continue
        prior = [(on, n) for start, on, n in intervals if start <= tick]
        if not prior or prior[-1][0] > tick:
            continue
        on, origin = prior[-1]
        abort = re.search(r'Abort: Pending Wakeup Sources: [^\n]*\[timerfd\]', block[match.end():])
        yield (f'  resume_cancel seq={seq} on_seq={origin} cookie={cookie} setter={setter} fd={fd} '
               f'after_on_us={(tick-on)/19.2:.1f} wall_step_ns={real-boot} '
               f'same_attempt_abort={int(bool(abort))}')


def firmware_activity(block, entry, end, d4):
    """Compare firmware entry rates, never interpret a count as a wake IRQ."""
    for name, code in [('aosd', '64736f61'), ('cxsd', '64737863'), ('ddr', '20726464')]:
        rows = re.findall(r'K70Boundary: phase=(late|early) type=0x' + code +
                          r' count=(\d+) ticks=(\d+) entered=(\d+) exited=(\d+) now=(\d+)', block)
        if [r[0] for r in rows] != ['late', 'early']:
            continue
        start, stop = int(rows[0][-1]), int(rows[1][-1])
        count = int(rows[1][1]) - int(rows[0][1])
        ticks = int(rows[1][2]) - int(rows[0][2])
        if not (0 < start <= entry < end <= stop and count >= 0 and ticks >= 0):
            continue
        if rows[0][1:5] == rows[1][1:5]:
            # AOP publishes AOSD only on return from its deep idle path.
            # An unchanged snapshot cannot establish hardware residency.
            entered, exited = map(int, rows[1][3:5])
            age = (f'{(stop - exited) / 19200:.1f}'
                   if 0 < entered <= exited <= start else 'unknown')
            yield (f'  firmware={name} entries=0 rate_hz=unknown cpu_d4={d4} '
                   f'record=unchanged last_exit_age_ms={age}')
            continue
        # AOP copies cumulative hardware counters after deep WFI. A new
        # publication can include time outside this suspend attempt.
        if name == 'aosd':
            prev_enter, prev_exit = map(int, rows[0][3:5])
            entered, exited = map(int, rows[1][3:5])
            if not (prev_enter <= prev_exit <= start <= entered < exited <= stop
                    and count > 0 and exited - entered <= ticks <= stop - start):
                yield (f'  firmware=aosd entries={count} rate_hz=unknown cpu_d4={d4} '
                       f'record=unattributed delta_ticks={ticks}')
                continue
        rate = count * 19200000 / (stop - start)
        yield f'  firmware={name} entries={count} rate_hz={rate:.2f} cpu_d4={d4}'

    for name, item in [('adsp', '606'), ('adsp_island', '613')]:
        lines = [line for line in block.splitlines()
                 if 'K70DSPState:' in line and f'item={item} ' in line]
        if len(lines) != 2:
            continue
        rows = [re.search(r'phase=(enter|exit) item=\d+ counter=(\d+) count=(\d+) '
                          r'entered=(\d+) exited=(\d+) ticks=(\d+)', line) for line in lines]
        if not all(rows) or [r[1] for r in rows] != ['enter', 'exit']:
            continue
        a, b = [list(map(int, r.groups()[1:])) for r in rows]
        if not (0 < a[0] <= entry < end <= b[0]) or any(y < x for x, y in zip(a, b)):
            continue
        count = b[1] - a[1]
        rate = count * 19200000 / (b[0] - a[0])
        yield f'  firmware={name} entries={count} rate_hz={rate:.2f} cpu_d4={d4}'


def collapse_window(block):
    """Join two independent sequence domains only inside one suspend attempt."""
    clock = machine_clock(block)
    edges = re.findall(r'K70CPUSSRaw: seq=(\d+) phase=(late|early) counter=(\d+) '
                       r'mask=(0x[0-9a-f]+) c4=(?:\d+/){7}\d+ d4=(\d+)\b', block)
    if not clock or len(edges) != 2 or block.count('K70CPUSSRaw:') != 2:
        return
    tcs, entry, flush, end, _ = clock
    a, b = edges
    seq = a[0]
    if (a[1] != 'late' or b[:2] != (seq, 'early') or a[3] != b[3] or
            not int(a[3], 16) & 0x100 or int(b[4]) <= int(a[4]) or
            not int(a[2]) <= entry <= flush <= end <= int(b[2])):
        return
    aop = re.findall(r'K70AOSSDelta: phase=early seq=(\d+) paired=1 records=(\w+) '
                     r'rows=(\w+) off=0x1f0 tick=(\d+)', block)
    if len(aop) != 1 or aop[0][0] != seq or int(aop[0][3]) < int(b[2]):
        return
    pdc = re.findall(r'K70PDCWake: phase=(enter|exit) pin=1 spi=481 enabled=1 type=4 '
                     r'level=1 irq=(\d+) pending=([01])\b', block)
    pending = 'unknown'
    if (len(pdc) == 2 and pdc[0][0] == 'enter' and pdc[1][0] == 'exit'
            and pdc[0][1] == pdc[1][1]):
        pending = pdc[0][2] + '/' + pdc[1][2]
    rsc = [line.split(maxsplit=2)[-1] for line in genpd_evidence(block)
           if line.startswith(f'  genpd_seq={tcs} solver=')]
    status = rsc[0] if len(rsc) == 1 else 'unknown'
    yield from firmware_activity(block, entry, end, int(b[4]) - int(a[4]))
    yield (f'  collapse seq={seq} tcs={tcs} d4_delta={int(b[4])-int(a[4])} '
           f'window_ms={(end-entry)/19200:.1f} pdc_pending={pending} '
           f'aoss_changed={aop[0][1]} ddr_changed={aop[0][2]} tcs_status={status}')


def publication_intervals(text):
    """Frequency and LPM time may overlap. Never count either as a power state."""
    prev = None
    for line in text.splitlines():
        if 'K70DDRSync:' not in line:
            continue
        match = re.search(r'K70DDRSync: seq=(\d+) ret=0 modes=(\d+) .*?lpm=(\d+) '
                          r'freq=(\d+) start=(\d+) end=(\d+)\b', line)
        if not match:
            prev = None
            continue
        seq, modes, lpm, freq, start, end = map(int, match.groups())
        if end < start:
            prev = None
            continue
        if (prev and seq > prev[0] and modes == prev[1] and lpm >= prev[2]
                and freq >= prev[3] and start > prev[5]):
            elapsed = start - prev[4]
            yield (f'ddr_interval seq={prev[0]}/{seq} elapsed_ms={elapsed/19200:.3f} '
                   f'freq_ms={(freq-prev[3])/19200:.3f} lpm_ms={(lpm-prev[2])/19200:.3f}')
        prev = seq, modes, lpm, freq, start, end


def summarize(block):
    yield from cpuss_raw_evidence(block)
    yield from handoff_evidence(block)
    yield from resume_cancel(block)
    yield from collapse_window(block)
    yield from cpuss_evidence(block)
    for match in WIFI.finditer(block):
        yield match[0]
    yield from interval_evidence(block)
    yield from retry_timing(block)
    yield from genpd_evidence(block)
    yield from channel_evidence(block)
    yield from slot_evidence(block)
    yield from wake_context(block)
    yield from display_steps(block)
    yield from context(block)
    yield from boundaries(block)
    rows = [line for line in block.splitlines() if 'K70DRV:' in line]
    if not rows:
        yield 'no_drv_pair'
        return
    matches = [ROW.search(line.rstrip()) for line in rows]
    passive = re.search(r'K70DRV: seq=(\d+) phase=late passive=1$', rows[0].rstrip())
    if passive and len(rows) == 2 and rows[1].rstrip().endswith(
            f'K70DRV: seq={passive[1]} phase=early skipped=no_sleep'):
        yield f'seq={passive[1]} late=passive early=skipped_no_sleep'
        return
    if passive and len(matches) == 2 and matches[1]:
        early = matches[1]
        if (early[2] != 'early' or passive[1] != early[1]
                or int(early[5], 16) not in range(0xd0, 0x201, 16)):
            yield 'invalid_drv_pair'
            return
        fast = re.findall(r'K70FastMC: seq=\d+ handoff=([01]) idle=([01])', block)
        detail = f' handoff={fast[0][0]} mc_idle={fast[0][1]}' if len(fast) == 1 else ''
        yield f'seq={early[1]} late=passive early_query_ticks={early[4]}{detail}'
        yield from mc_evidence(block, [early])
        for i in range(20):
            value = int(early[6][8*i:8*i+8], 16)
            if value or i in (2, 5, 8):
                yield f'  drv={i} early={decode(value)}'
        return
    if len(matches) != 2 or not all(matches):
        yield 'incomplete_drv_pair errors=' + ','.join(re.findall(r' err=(-?\d+)', ' '.join(rows)))
        return
    a, b = matches
    if (a[2] != 'late' or b[2] != 'early' or a[1] != b[1] or a[5] != b[5]
            or int(a[5], 16) not in range(0xd0, 0x201, 16) or int(b[3]) <= int(a[3])):
        yield 'invalid_drv_pair'
        return
    state = 'unknown'
    if 'Abort:' in block:
        state = 'abort'
    elif re.search(r'K70FastMC: seq=\d+ handoff=1 idle=1\b', block):
        state = 'handoff'
    yield (f'seq={a[1]} state={state} interval_ticks={int(b[3])-int(a[3])} '
           f'query_ticks={a[4]},{b[4]}')
    # DRV 2 is sampled outside noirq. Do not infer its sleeping value.
    ddr = re.findall(r'K70Boundary: phase=(\w+) type=0x20726464 count=(\d+) ticks=(\d+)', block)
    if [x[0] for x in ddr] == ['late', 'early']:
        dc, dt = (int(ddr[1][i]) - int(ddr[0][i]) for i in (1, 2))
        if min(dc, dt) >= 0:
            yield (f'  drv2_boundary={a[6][16:24]}/{b[6][16:24]} ddr_entries={dc} '
                   f'ddr_ms={dt/19200:.3f} abort_marker={int("Abort:" in block)}')
    yield from mc_evidence(block, matches)
    # A matching word is evidence of a possible source, never a DRV ID map.
    mc = re.findall(r'K70Vote: seq=(\d+) bcm=MC0 addr=1 sleep=(\w+) n=1 at=\S+ '
                    r'wake=(\w+) n=1 at=\S+ ret=0\b', block)
    good = re.findall(r'K70TCS: seq=(\d+) dirty=[01] ret=0\b', block)
    if len(mc) == 1 and good == [mc[0][0]] and block.count('bcm=MC0 ') == 1:
        for label, value in zip(('sleep', 'wake'), mc[0][1:]):
            if not re.fullmatch(r'0x[0-9a-f]{1,8}', value) or not int(value, 16) & 0x20000000:
                continue
            for m in matches:
                slots = [str(i) for i in range(20)
                         if (int(m[6][8*i:8*i+8], 16) & 0x2fffffff) == (int(value, 16) & 0x2fffffff)
                         and m[6][8*i:8*i+8] not in ('deaddead', 'ffffdead')]
                yield f'  mc0_{label}_candidates_{m[2]}={",".join(slots) or "none"}'
    for i in range(20):
        x, y = (int(m[6][8*i:8*i+8], 16) for m in matches)
        if x != y or i in (2, 5, 8) or x not in (0, 0xdeaddead, 0xffffdead):
            yield f'  drv={i} {decode(x)} -> {decode(y)}'


def report(text):
    yield from rx_timing(text)
    yield from publication_intervals(text)
    for index, block in enumerate(text.split('PM: suspend entry')[1:], 1):
        body, end, _ = block.partition('PM: suspend exit')
        yield f'attempt={index}'
        if end:
            yield from summarize(body)
        else:
            yield 'truncated'


if __name__ == '__main__':
    for row in report(sys.stdin.read()):
        print(row)
