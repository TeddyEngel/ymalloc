#!/usr/bin/env python3
"""Compare ym_bench CSV outputs.

Usage:
  compare.py BASELINE.csv CANDIDATE.csv [--threshold=5] [--markdown]
      Per-key (row, benchmark, allocator, size, threads) change in median
      ns per op. Exits 1 when any key regresses by more than the threshold.

  compare.py --versus=system CANDIDATE.csv
      Within one file, compare every non-system allocator against the
      system allocator for the same (row, benchmark, size, threads).
      Prints speedup = system_median / other_median and marks LOSS below
      0.97. Always exits 0.

Standard library only.
"""

import csv
import sys

KEY_FIELDS = ("row", "benchmark", "allocator", "size", "threads")
MEDIAN_FIELD = "median_ns_per_op"


def fail(message):
    print("compare.py: " + message, file=sys.stderr)
    sys.exit(2)


def load_medians(path):
    medians = {}
    with open(path, newline="") as handle:
        reader = csv.DictReader(handle)
        for line in reader:
            key = tuple(line[field] for field in KEY_FIELDS)
            try:
                medians[key] = float(line[MEDIAN_FIELD])
            except (KeyError, TypeError, ValueError):
                fail("%s: bad or missing %s column" % (path, MEDIAN_FIELD))
    return medians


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


def parse_threshold(argv):
    threshold = 5.0
    remaining = []
    for argument in argv:
        if argument.startswith("--threshold="):
            try:
                threshold = float(argument[len("--threshold="):])
            except ValueError:
                fail("bad --threshold value: " + argument)
        else:
            remaining.append(argument)
    return threshold, remaining


def compare_mode(baseline_path, candidate_path, threshold, markdown):
    baseline = load_medians(baseline_path)
    candidate = load_medians(candidate_path)

    rows = []
    regression = False
    for key in sorted(set(baseline) | set(candidate)):
        formatted = format_key(key)
        if key in baseline and key in candidate:
            baseline_median = baseline[key]
            candidate_median = candidate[key]
            if baseline_median == 0:
                rows.append((formatted, "-", "-", "-", "invalid baseline"))
                continue
            change = (candidate_median - baseline_median) / baseline_median * 100.0
            flag = ""
            if change > threshold:
                flag = "REGRESSION"
                regression = True
            rows.append((formatted, "%.2f" % baseline_median, "%.2f" % candidate_median,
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


def versus_mode(candidate_path):
    medians = load_medians(candidate_path)

    groups = {}
    for key, median in medians.items():
        row, benchmark, allocator, size, threads = key
        group_key = (row, benchmark, size, threads)
        groups.setdefault(group_key, {})[allocator] = median

    rows = []
    loss_count = 0
    for group_key in sorted(groups):
        allocators = groups[group_key]
        if "system" not in allocators:
            continue
        system_median = allocators["system"]
        for allocator in sorted(allocators):
            if allocator == "system" or system_median == 0:
                continue
            speedup = system_median / allocators[allocator]
            flag = ""
            if speedup < 0.97:
                flag = "LOSS"
                loss_count += 1
            rows.append(("%s|%s|%s|%s" % group_key, allocator,
                         "%.2f" % system_median, "%.2f" % allocators[allocator],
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
    if len(argv) >= 2 and argv[1].startswith("--versus="):
        if len(argv) != 3:
            fail("usage: compare.py --versus=system CANDIDATE.csv")
        return versus_mode(argv[2])

    threshold, remaining = parse_threshold(argv[1:])
    markdown = "--markdown" in remaining
    positional = [argument for argument in remaining if not argument.startswith("--")]
    if len(positional) != 2:
        fail("usage: compare.py BASELINE.csv CANDIDATE.csv [--threshold=5] [--markdown]")
    return compare_mode(positional[0], positional[1], threshold, markdown)


if __name__ == "__main__":
    sys.exit(main(sys.argv))