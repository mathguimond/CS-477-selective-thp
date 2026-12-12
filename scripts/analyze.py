#!/usr/bin/env python3
"""Summarize recorded runs (run_benchmark.py --out) into one CSV.

  analyze.py RESULTS_DIR [RESULTS_DIR ...] [--csv summary.csv]

Reads every runs.jsonl below the given directories and writes one row per
benchmark x config x parameters, with medians over repetitions (warm-up runs
excluded). Times come from runs without counters, page-walk shares from runs
with counters.

  runtime     micro: hot-phase ns per access; GAPBS: median trial time (ms)
  speedup     runtime of the matching 4k row / runtime
  walk_pct    share of cycles with a page walk in progress (hot phase / trials)
  huge_mib    AnonHugePages at the end of the hot phase / last trial
  rss_mib     RSS at the same point
  cold_ms     micro cold phase; build_s: GAPBS graph build
  promote_ms  micro --wait 1: time until huge-page coverage stopped changing
  faults, promoted, collapse_ms   policy statistics, summed over tracked ranges
"""
import argparse
import csv
import json
import re
import statistics as st
import sys
from collections import defaultdict
from pathlib import Path

KEYS = ["benchmark", "config", "threads", "memory_mib", "graph_scale", "density", "hot_density", "pattern", "mix", "reps",
        "wait", "allocator", "gapbs_args"]


def phases(run):
    """(label, counter/time deltas over the phase, mark at its end)"""
    marks = run["phases"]
    return [(b["label"], {k: b["enter"][k] - a["exit"][k] for k in b["enter"]}, b) for a, b in zip(marks, marks[1:])]


def walk_pct(delta):
    return 100 * (delta["load_walk_cycles"] + delta["store_walk_cycles"]) / delta["cycles"]


def metrics(run):
    """per-run values; None where they do not apply"""
    ph = phases(run)
    m = {}
    if run["benchmark"] == "micro":
        p = run["params"]
        hot = next((d, mark) for label, d, mark in ph if label == "hot")
        # the program prints the sum of the bytes read in the hot phase, all 1: the access count
        found = re.search(r"^Sum: (\d+)", run["stdout"], re.M)
        if found:
            accesses = int(found.group(1))
        else:
            density = p["hot_density"] if p.get("hot_density") is not None else p["density"]
            accesses = p["reps"] * p["memory_mib"] * 256 * density / 100
        m["runtime"] = hot[0]["ns"] / accesses if accesses else None
        m["cold_ms"] = next(d["ns"] / 1e6 for label, d, _ in ph if label == "cold")
        found = re.search(r"Promotion time: ([0-9.]+)", run["stdout"])
        m["promote_ms"] = float(found.group(1)) if found else None
        m["huge_mib"] = hot[1]["anon_huge_kb"] / 1024
        m["rss_mib"] = hot[1]["rss_kb"] / 1024
        m["walk_pct"] = walk_pct(hot[0]) if "cycles" in hot[0] else None
    else:
        trials = [(d, mark) for label, d, mark in ph if label == "trial"]
        m["runtime"] = st.median(d["ns"] / 1e6 for d, _ in trials)
        m["first_trial_ms"] = trials[0][0]["ns"] / 1e6
        m["build_s"] = next(d["ns"] / 1e9 for label, d, _ in ph if label == "build")
        m["huge_mib"] = trials[-1][1]["anon_huge_kb"] / 1024
        m["rss_mib"] = trials[-1][1]["rss_kb"] / 1024
        m["walk_pct"] = st.median(walk_pct(d) for d, _ in trials) if "cycles" in trials[0][0] else None
    stats = re.findall(r"Policy: faults=(\d+), decisions=(\d+), promoted=(\d+), giveups=\d+, collapse_ms=([0-9.]+)",
                       run["stderr"])
    if stats:
        m["faults"] = sum(int(s[0]) for s in stats)
        m["promoted"] = sum(int(s[2]) for s in stats)
        m["collapse_ms"] = sum(float(s[3]) for s in stats)
    return m


def key(run):
    p = run["params"]
    return tuple([run["benchmark"], run["config"]] + [p.get(k) for k in KEYS[2:-1]] + [run.get("gapbs_args") or ""])


def median(values):
    values = [v for v in values if v is not None]
    return st.median(values) if values else None


def summarize(directories):
    groups = defaultdict(lambda: {"time": [], "counters": []})
    for directory in directories:
        for path in sorted(Path(directory).rglob("runs.jsonl")):
            for line in open(path):
                run = json.loads(line)
                if run["warmup"] or run["exit"] != 0:
                    continue
                groups[key(run)]["counters" if run["counters"] else "time"].append(metrics(run))
    rows = []
    for k, g in groups.items():
        row = dict(zip(KEYS, k))
        timing = g["time"]
        row["runs"] = len(timing)
        for name in ["runtime", "cold_ms", "promote_ms", "build_s", "first_trial_ms", "huge_mib", "rss_mib",
                     "faults", "promoted", "collapse_ms"]:
            row[name] = median(m.get(name) for m in timing)
        runtimes = [m["runtime"] for m in timing]
        row["runtime_min"] = min(runtimes) if runtimes else None
        row["runtime_max"] = max(runtimes) if runtimes else None
        row["walk_pct"] = median(m.get("walk_pct") for m in g["counters"])
        rows.append(row)
    # speedup over the 4k row with the same parameters
    baseline = {tuple(r[k] for k in KEYS if k != "config"): r["runtime"] for r in rows if r["config"] == "4k"}
    for r in rows:
        base = baseline.get(tuple(r[k] for k in KEYS if k != "config"))
        r["speedup"] = base / r["runtime"] if base and r["runtime"] else None
    order = {"4k": 0, "always": 1, "khugepaged": 2}
    rows.sort(key=lambda r: tuple(str(r[k]) for k in KEYS if k != "config") + (order.get(r["config"], 3), r["config"]))
    return rows


COLUMNS = KEYS + ["runs", "runtime", "runtime_min", "runtime_max", "speedup", "walk_pct", "huge_mib", "rss_mib",
                  "cold_ms", "promote_ms", "build_s", "first_trial_ms", "faults", "promoted", "collapse_ms"]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("directories", nargs="+")
    parser.add_argument("--csv", type=Path, help="write the summary here (default: stdout only)")
    args = parser.parse_args()
    rows = summarize(args.directories)
    if args.csv:
        with open(args.csv, "w", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=COLUMNS)
            writer.writeheader()
            for r in rows:
                writer.writerow({c: (round(r[c], 4) if isinstance(r[c], float) else r[c]) for c in COLUMNS})
    shown = ["benchmark", "config", "threads", "memory_mib", "graph_scale", "density", "pattern", "mix", "allocator",
             "runtime", "speedup",
             "walk_pct", "huge_mib", "rss_mib", "cold_ms", "promote_ms", "build_s", "faults", "collapse_ms"]
    writer = csv.writer(sys.stdout, delimiter="\t")
    writer.writerow(shown)
    for r in rows:
        writer.writerow(["-" if r[c] is None else (f"{r[c]:.3g}" if isinstance(r[c], float) else r[c]) for c in shown])


if __name__ == "__main__":
    main()
