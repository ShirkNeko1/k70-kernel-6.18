# SPDX-License-Identifier: GPL-2.0-only
"""Replay the bounded v32 traces from one boot, preserving missing evidence."""
import re
import sys


def replay(lines):
    pending, refresh, link = {}, {}, {}
    last = None
    batches, checks = {}, {}
    for line in lines:
        tag = re.search(r'(KiwiRXBatch|KiwiRXCheck|K70Retry|K70AOSSDelta|K70VoteRefresh|K70LinkEdge|KiwiRXRun|KiwiRXNext|KiwiRX[0-5])[: ]', line)
        if not tag:
            continue
        kind = tag[1]
        f = dict(re.findall(r'(\w+)=([^\s]+)', line[tag.end():]))
        try:
            if kind == 'K70Retry':
                seq = int(f['seq'])
                tick, done = int(f['tick']), int(f['done'])
                gap = seq - last - 1 if last is not None else 'unknown'
                span = done - tick if done >= tick > 0 else 'unpaired'
                last = seq
                yield (f"flush={seq} gap={gap} lost={f['lost']} base={f['base']} "
                       f"open={f['open']} dirty={f['dirty']} ret={f['ret']} "
                       f"status={f['status']} to_exit_ticks={span} "
                       f"source={f.get('source', 'unknown')} cpu={f.get('cpu', 'unknown')}")
            elif kind == 'K70AOSSDelta' and f['phase'] == 'early':
                refresh[f['seq']] = f
            elif kind == 'K70VoteRefresh' and f['phase'] == 'early':
                a = refresh.pop(f['seq'], None)
                if a and a['paired'] == '1':
                    yield (f"stats={f['seq']} records_mask={a['records']} rows_mask={a['rows']} "
                           f"vote_mask={f['changed']} drv2={f['drv2']}")
            elif kind == 'K70LinkEdge':
                end = link.get(f['ticket'])
                link[f['ticket']] = int(f['end'])
                gap = int(f['begin']) - end if end is not None else 'unknown'
                yield (f"ticket={f['ticket']} stage={f['stage']} since_gate_ns={gap} "
                       f"reason={f['reason']} changes={f['changes']} ack={f['ack']}")
            elif kind.startswith('KiwiRX'):
                k = f.get('thread', kind[-1]), int(f['pending_ns'])
                if kind == 'KiwiRXBatch':
                    batches[k] = f
                elif kind == 'KiwiRXCheck':
                    checks[k] = f
                elif kind[-1].isdigit():
                    pending[k] = int(f['enq_ns']), None
                elif kind == 'KiwiRXRun' and k in pending:
                    pending[k] = pending[k][0], f
                elif kind == 'KiwiRXNext' and k in pending:
                    enq, run = pending.pop(k)
                    end = int(f['dequeue_ns'])
                    if not run or not 0 < enq <= k[1] <= end:
                        continue
                    wait, start = int(run['wait']), int(run['run'])
                    row = f"rx={k[0]} cpu={run['cpu']} pending_to_deq_ns={end-k[1]}"
                    if 0 < wait <= enq <= start <= end:
                        row += f" enq_to_run_ns={start-enq} run_to_deq_ns={end-start}"
                    else:
                        row += ' wait_pair=unknown'
                    check, batch = checks.pop(k, None), batches.pop(k, None)
                    if check:
                        at_wait, at_run = int(check['wait']), int(check['run'])
                        if 0 < max(at_wait, at_run) <= k[1]:
                            row += ' last_edge=' + ('wait' if at_wait > at_run else 'run')
                    if batch:
                        prev, post = int(batch['prev_end']), int(batch['post'])
                        if 0 < prev <= end:
                            row += (f" batch_ns={end-prev} rq_ns={batch['rq_ns']} "
                                    f"exec_ns={batch['exec_ns']} switches={batch['switches']}")
                            if prev <= enq <= post <= start <= end:
                                row += f' post_to_run_ns={start-post}'
                    yield row
        except (KeyError, ValueError):
            continue


if __name__ == '__main__':
    for row in replay(sys.stdin):
        print(row)
