#!/usr/bin/env python3
"""Sums the console build's profile lines (port/xbox/src/nx_profile.c) by function.

    h3x_profile.py <guest.log> <halo3.map> [--report N] [--top N] [--thread NAME]

Takes the log's last run (after its last "=== " line, when the rig wrote one) and, of that run,
report N (default: the last complete one; 0 is the first, -1 the last, "all" sums them, "A:B" sums
reports A to B-1 as a Python slice).
A sample is an address where a thread was when the millisecond tick took the processor from
it; "returning" samples (a thread that gave the processor up itself) are listed apart, by
the call they return to.
"""

import argparse
import bisect
import re
import sys
from collections import defaultdict


def load_map(path):
    symbols = []
    pattern = re.compile(r"^\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{8}|[0-9a-f]{16})\s+(?:f\s+)?(?:i\s+)?(\S+)?")
    for line in open(path, errors="replace"):
        m = pattern.match(line)
        if m:
            symbols.append((int(m.group(2), 16), m.group(1), m.group(3) or ""))
    symbols.sort()
    return symbols


def demangle(name):
    # enough to read: ?function@class@@... -> class::function
    if name.startswith("?"):
        parts = name[1:].split("@@")[0].split("@")
        parts = [p for p in parts if p]
        return "::".join(reversed(parts)) if parts else name
    return name.lstrip("_")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("log")
    parser.add_argument("map")
    parser.add_argument("--report", default="-1")
    parser.add_argument("--top", type=int, default=40)
    parser.add_argument("--thread")
    parser.add_argument("--callers", type=int, default=10, help="how many of the busiest functions to list callers for")
    args = parser.parse_args()
    lines = open(args.log, errors="replace").read().split("\n")
    start = max((i for i, line in enumerate(lines) if line.startswith("=== ")), default=0)
    reports = []
    for line in lines[start:]:
        at = line.find("profile:")
        if at < 0:
            continue
        body = line[at + 8:].strip()
        if re.match(r"\d+ ticks", body):
            threads = {}
            for m in re.finditer(r"(\d+) ([^:;]+): (\d+) running, (\d+) returning, (\d+) waiting(?:, (\d+) ms, (\d+) switches)?", body):
                threads[int(m.group(1))] = (m.group(2), int(m.group(3)), int(m.group(4)), int(m.group(5)),
                                            int(m.group(6) or 0), int(m.group(7) or 0))
            ticks = int(body.split()[0])
            reports.append({"ticks": ticks, "threads": threads, "samples": [], "pairs": []})
        elif reports and body.startswith("system:"):
            reports[-1]["system"] = body
        elif reports and body.startswith("pairs:"):
            for pair in body[6:].split():
                m = re.match(r"([0-9a-f]+)>([0-9a-f]+)=(\d+)", pair)
                if m:
                    reports[-1]["pairs"].append((int(m.group(1), 16), int(m.group(2), 16), int(m.group(3))))
        elif reports and "=" in body:
            for pair in body.split():
                key, _, count = pair.partition("=")
                try:
                    reports[-1]["samples"].append((int(key, 16), int(count)))
                except ValueError:
                    pass
    if not reports:
        sys.exit("no profile lines in the log's last run")
    if args.report == "all":
        chosen = reports
    elif ":" in args.report:
        first, _, last = args.report.partition(":")
        chosen = reports[int(first) if first else None:int(last) if last else None]
    else:
        chosen = [reports[int(args.report)]]
    if not chosen:
        sys.exit(f"no reports in {args.report} (the run has {len(reports)})")
    symbols = load_map(args.map)
    addresses = [s[0] for s in symbols]
    ticks = sum(r["ticks"] for r in chosen)
    threads = {}
    for r in chosen:
        for index, (name, running, returning, waiting, cpu, switches) in r["threads"].items():
            t = threads.setdefault(index, [name, 0, 0, 0, 0, 0])
            t[1] += running
            t[2] += returning
            t[3] += waiting
            t[4] += cpu
            t[5] += switches
    print(f"{len(chosen)} report(s) of {len(reports)}, {ticks} ticks (ms)")
    for r in chosen:
        if "system" in r:
            head, _, tail = r["system"].partition("threads by start address:")
            print("  " + head.strip())
            times = []
            for m in re.finditer(r"([0-9a-f]{8})=(\d+)", tail):
                address = int(m.group(1), 16)
                at = bisect.bisect_right(addresses, address) - 1
                name = demangle(symbols[at][1]) if at >= 0 and address < 0x01000000 else f"{address:08x}"
                times.append((int(m.group(2)), name, address))
            print("  threads, ms of processor: " + ", ".join(f"{name} ({address:08x}) {ms}" for ms, name, address in sorted(times, reverse=True)[:14]))
    for index, (name, running, returning, waiting, cpu, switches) in sorted(threads.items()):
        total = max(1, running + returning + waiting)
        print(f"  thread {index} {name:<18} running {100 * running / total:5.1f}%  returning {100 * returning / total:5.1f}%  "
              f"waiting {100 * waiting / total:5.1f}%  processor {100 * cpu / max(1, ticks):5.1f}% ({cpu} ms, {switches} switches)")
    by_function = defaultdict(lambda: defaultdict(int))
    listed = defaultdict(int)
    for r in chosen:
        for key, count in r["samples"]:
            thread = (key >> 24) & 0x7F
            address = key & 0xFFFFFF
            at = bisect.bisect_right(addresses, address) - 1
            name, obj = (symbols[at][1], symbols[at][2]) if at >= 0 else (f"{address:08x}", "")
            kind = "returning" if key >> 31 else "running"
            by_function[(thread, kind)][(demangle(name), obj)] += count
            listed[(thread, kind)] += count
    for (thread, kind), functions in sorted(by_function.items()):
        name = threads.get(thread, ["?"])[0]
        if args.thread and args.thread not in name:
            continue
        total = threads.get(thread, [name, 0, 0, 0, 0, 0])[1 if kind == "running" else 2] or listed[(thread, kind)]
        print(f"\nthread {thread} {name}, {kind}: {total} samples ({100 * total / max(1, ticks):.1f}% of the time), "
              f"{listed[(thread, kind)]} of them listed")
        by_object = defaultdict(int)
        for (function, obj), count in functions.items():
            by_object[obj] += count
        for (function, obj), count in sorted(functions.items(), key=lambda e: -e[1])[:args.top]:
            print(f"  {100 * count / max(1, total):5.1f}%  {count:6d}  {function[:70]:<70} {obj}")
        print("  by object file:")
        for obj, count in sorted(by_object.items(), key=lambda e: -e[1])[:args.top]:
            print(f"    {100 * count / max(1, total):5.1f}%  {obj}")
        if kind == "running":
            # who called the busiest functions (the first code address on the stack above the interrupt)
            callers = defaultdict(lambda: defaultdict(int))
            for r in chosen:
                for key, caller, count in r["pairs"]:
                    if (key >> 24) & 0x7F != thread:
                        continue
                    at = bisect.bisect_right(addresses, key & 0xFFFFFF) - 1
                    cat = bisect.bisect_right(addresses, caller) - 1
                    leaf = demangle(symbols[at][1]) if at >= 0 else "?"
                    callers[leaf][demangle(symbols[cat][1]) if cat >= 0 else "?"] += count
            print("  callers of the busiest (first code address above the interrupted frame; approximate):")
            for (function, obj), count in sorted(functions.items(), key=lambda e: -e[1])[:args.callers]:
                top = sorted(callers.get(function, {}).items(), key=lambda e: -e[1])[:5]
                if top:
                    print(f"    {function[:44]:<44} <- " + ", ".join(f"{name[:40]} {n}" for name, n in top))


if __name__ == "__main__":
    main()
