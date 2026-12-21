#!/usr/bin/env python3
"""Decompose the longest display intervals in a benchmark frames.csv."""
import argparse
import csv
import math
from statistics import mean
import sys

# Durations of these segments sum to handoff-to-display latency for one frame.
# A change in that latency between two frames contributes to the display interval.
FIELDS = ('handoff_ns', 'present_enqueued_ns', 'render_present_start_ns', 'slot_wait_start_ns',
          'slot_wait_end_ns', 'acquire_start_ns', 'acquire_end_ns', 'submit_start_ns',
          'submit_end_ns', 'present_call_ns', 'actual_present_ns')
LABELS = ('admission', 'queued', 'before_slot', 'slot_wait', 'before_acquire',
          'acquire', 'record_final', 'submit', 'before_present', 'to_display')


def stages(row):
    if not row['present_return_ns'] or not all(row[k] for k in FIELDS):
        return None
    times = [int(row[k]) for k in FIELDS]
    # The call can return after the image has been shown.
    if times[0] <= 0 or int(row['present_return_ns']) < times[-2]:
        return None
    spans = [b-a for a, b in zip(times, times[1:])]
    if min(spans) < 0:
        return None
    return spans


def intervals(rows):
    previous = None
    for row in rows:
        if row['window'] != '1':
            previous = None
            continue
        last, previous = previous, row
        if last is None or not row['display_period_ms']:
            continue
        if any(int(row[k]) != int(last[k])+1 for k in ('frame', 'display_present_id')):
            continue
        start, stop = int(last['actual_present_ns']), int(row['actual_present_ns'])
        if not 0 < start < stop:
            continue
        yield stop-start, last, row


def percentile(values, p):
    ordered = sorted(values)
    return ordered[max(0, math.ceil(p * len(ordered)) - 1)]


def summarize(scene, repeat, rows):
    pairs = list(intervals(rows))
    if not pairs:
        raise ValueError(f'No consecutive window presentations for {scene}, repeat {repeat}')
    periods = [entry[0] for entry in pairs]
    slowest = sorted(pairs, key=lambda entry: -entry[0])
    slow = slowest[:max(1, math.ceil(len(pairs)/100))]
    slowest_01 = slowest[:max(1, math.ceil(len(pairs)/1000))]
    complete = []
    handoff_display = []
    for row in rows:
        try:
            handoff, actual = int(row['handoff_ns']), int(row['actual_present_ns'])
        except (KeyError, TypeError, ValueError):
            continue
        if row.get('window') == '1' and handoff > 0 and actual >= handoff:
            handoff_display.append(actual - handoff)
    for period, prev, row in slow:
        a, b = stages(prev), stages(row)
        if a is None or b is None:
            continue
        handoff = int(row['handoff_ns']) - int(prev['handoff_ns'])
        if handoff <= 0:
            continue
        deltas = [y-x for x, y in zip(a, b)]
        if handoff + sum(deltas) != period:
            raise ValueError('Stage boundaries do not account for the display interval')
        call = int(row['present_return_ns']) - int(row['present_call_ns'])
        complete.append([period, handoff, *deltas, call])
    result = dict(scene=scene, repeat=repeat, display_pairs=len(pairs), slow_pairs=len(slow),
                  complete_pairs=len(complete), average_display_fps=round(1e9/mean(periods), 3),
                  low_1pct_fps=round(1e9/mean(x[0] for x in slow), 3),
                  low_1pct_sample_count=len(slow), low_1pct_representative=len(pairs) >= 100,
                  low_0_1pct_fps=round(1e9/mean(x[0] for x in slowest_01), 3),
                  low_0_1pct_sample_count=len(slowest_01), low_0_1pct_representative=len(pairs) >= 1000,
                  display_p95_ms=round(percentile(periods, .95)/1e6, 6),
                  display_p99_ms=round(percentile(periods, .99)/1e6, 6),
                  handoff_to_display_avg_ms=round(mean(handoff_display)/1e6, 6) if handoff_display else '',
                  handoff_to_display_p95_ms=round(percentile(handoff_display, .95)/1e6, 6) if handoff_display else '',
                  handoff_to_display_p99_ms=round(percentile(handoff_display, .99)/1e6, 6) if handoff_display else '')
    names = ['display_ms', 'handoff_ms', *('delta_'+k+'_ms' for k in LABELS), 'present_call_ms']
    for i, name in enumerate(names):
        result[name] = round(mean(x[i] for x in complete)/1e6, 6) if complete else ''
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('frames', type=argparse.FileType('r', encoding='utf-8'))
    args = parser.parse_args()
    groups = {}
    with args.frames as stream:
        reader = csv.DictReader(stream)
        missing = set((*FIELDS, 'present_return_ns', 'display_present_id', 'display_period_ms',
                       'window', 'scene', 'repeat', 'frame')).difference(reader.fieldnames or ())
        if missing:
            parser.error('Missing columns. Enable LARECOMP_BENCHMARK_PRESENT_STAGES=1 and use a new output directory.')
        for row in reader:
            groups.setdefault((row['scene'], row['repeat']), []).append(row)
    if not groups:
        parser.error('No frames to analyze')
    output = [summarize(*key, rows) for key, rows in groups.items()]
    writer = csv.DictWriter(sys.stdout, fieldnames=list(output[0]), lineterminator='\n')
    writer.writeheader()
    writer.writerows(output)


if __name__ == '__main__':
    main()
