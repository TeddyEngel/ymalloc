#!/usr/bin/env python3
"""Compare ym_bench CSV outputs.

Usage:
  compare.py BASELINE.csv CANDIDATE.csv [--threshold=5] [--metric=median|minimum]
      [--noise-floor=0.5] [--markdown]
      Per-key (row, benchmark, allocator, size, threads) change in the
      chosen metric. Exits 1 when any key regresses by more than the
      threshold. The metric defaults to minimum, because the minimum of N
      repetitions is far less noisy for microbenchmarks; the two-file
      regression mode is the gate.

  compare.py --versus=system CANDIDATE.csv [--metric=median|minimum]
      [--noise-floor=0.5]
      Within one file, compare every non-system allocator against the
      system allocator for the same (row, benchmark, size, threads).
      Prints speedup = system_metric / other_metric and marks LOSS below
      0.97. The metric defaults to median here. Always exits 0.

--noise-floor=<ns> (default 0.5): a change whose absolute difference is
below this many nanoseconds per op is never flagged, in either mode.

Standard library only.
"""

import csv
import sys

KEY_FIELDS = ("row", "benchmark", "allocator", "size", "threads")
METRIC_FIELDS = {"median": "median_ns_per_op", "minimum": "minimum_ns_per_op"}


def fail(message):
    print("compare.py: " + message, file=sys.stderr)
    sys.exit(2)


def load_metric(path, metric):
    field = METRIC_FIELDS[metric]
    values = {}
    with open(path, newline="") as handle:
        reader = csv.DictReader(handle)
        for line in reader:
            key = tuple(line[key_field] for key_field in KEY_FIELDS)
            try:
                values[key] = float(line[field])
            except (KeyError, TypeError, ValueError):
                fail("%s: bad or missing %s column" % (path, field))
    return values


def format_key(key):
    return "%s|%s|%s|%s|%s" % key


def print_table(rows, markdown):
    if markdown:
        print("| key | baseline ns | candidate ns | change % | flag |")
        print("| --- | --- | --- | --- | --- |")
        for row in rows:
            print("| " + " | ".join(row) + " |")
        return

    widths = [max(len(row[column]) for row in rows + [HEADER]) for column in range(len(HEADER))]
    for row in [HEADER] + rows:
        print("  ".join(cell.ljust(widths[column]) for column, cell in enumerate(row)))


HEADER = ("key", "baseline_ns", "candidate_ns", "change_pct", "flag")


def parse_arguments(argv):
    threshold = 5.0
    metric = None
    noise_floor = 0.5
    remaining = []
    for argument in argv:
        if argument.startswith("--threshold="):
            try:
                threshold = float(argument[len("--threshold="):])
            except ValueError:
                fail("bad --threshold value: " + argument)
        elif argument.startswith("--metric="):
            metric = argument[len("--metric="):]
            if metric not in METRIC_FIELDS:
                fail("bad --metric value (expected median or minimum): " + argument)
        elif argument.startswith("--noise-floor="):
            try:
                noise_floor = float(argument[len("--noise-floor="):])
            except ValueError:
                fail("bad --noise-floor value: " + argument)
        else:
            remaining.append(argument)
    return threshold, metric, noise_floor, remaining


def compare_mode(baseline_path, candidate_path, threshold, metric, noise_floor, markdown):
    baseline = load_metric(baseline_path, metric)
    candidate = load_metric(candidate_path, metric)

    rows = []
    regression = False
    for key in sorted(set(baseline) | set(candidate)):
        formatted = format_key(key)
        if key in baseline and key in candidate:
            baseline_value = baseline[key]
            candidate_value = candidate[key]
            if baseline_value == 0:
                rows.append((formatted, "-", "-", "-", "invalid baseline"))
                continue
            change = (candidate_value - baseline_value) / baseline_value * 100.0
            absolute_difference = abs(candidate_value - baseline_value)
            flag = ""
            if change > threshold and absolute_difference >= noise_floor:
                flag = "REGRESSION"
                regression = True
            rows.append((formatted, "%.2f" % baseline_value, "%.2f" % candidate_value,
                         "%+.2f" % change, flag))
        elif key in baseline:
            rows.append((formatted, "%.2f" % baseline[key], "-", "-", "missing"))
        else:
            rows.append((formatted, "-", "%.2f" % candidate[key], "-", "new"))

    if not rows:
        print("compare.py: no comparable keys")
        return 1 if regression else 0

    print_table(rows, markdown)
    return 1 if regression else 0


def versus_mode(candidate_path, metric, noise_floor):
    values = load_metric(candidate_path, metric)

    groups = {}
    for key, value in values.items():
        row, benchmark, allocator, size, threads = key
        group_key = (row, benchmark, size, threads)
        groups.setdefault(group_key, {})[allocator] = value

    rows = []
    loss_count = 0
    for group_key in sorted(groups):
        allocators = groups[group_key]
        if "system" not in allocators:
            continue
        system_value = allocators["system"]
        for allocator in sorted(allocators):
            if allocator == "system" or system_value == 0:
                continue
            speedup = system_value / allocators[allocator]
            absolute_difference = abs(system_value - allocators[allocator])
            flag = ""
            if speedup < 0.97 and absolute_difference >= noise_floor:
                flag = "LOSS"
                loss_count += 1
            rows.append(("%s|%s|%s|%s" % group_key, allocator,
                         "%.2f" % system_value, "%.2f" % allocators[allocator],
                         "%.3f" % speedup, flag))

    if not rows:
        print("compare.py: no non-system allocator rows to compare")
        return 0

    header = ("key", "allocator", "system_ns", "allocator_ns", "speedup", "flag")
    widths = [max(len(row[column]) for row in rows + [header]) for column in range(len(header))]
    for row in [header] + rows:
        print("  ".join(cell.ljust(widths[column]) for column, cell in enumerate(row)))

    if loss_count:
        print("compare.py: %d loss(es) against system" % loss_count)
    return 0


def main(argv):
    versus = len(argv) >= 2 and argv[1].startswith("--versus=")

    threshold, metric, noise_floor, remaining = parse_arguments(argv[1:])
    positional = [argument for argument in remaining if not argument.startswith("--")]

    if versus:
        if len(positional) != 1:
            fail("usage: compare.py --versus=system CANDIDATE.csv "
                 "[--metric=median|minimum] [--noise-floor=0.5]")
        if metric is None:
            metric = "median"
        return versus_mode(positional[0], metric, noise_floor)

    markdown = "--markdown" in remaining
    if len(positional) != 2:
        fail("usage: compare.py BASELINE.csv CANDIDATE.csv [--threshold=5] "
             "[--metric=median|minimum] [--noise-floor=0.5] [--markdown]")
    if metric is None:
        metric = "minimum"
    return compare_mode(positional[0], positional[1], threshold, metric, noise_floor, markdown)


if __name__ == "__main__":
    sys.exit(main(sys.argv))