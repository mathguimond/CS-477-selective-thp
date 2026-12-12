#!/usr/bin/env python3
"""Run a benchmark once, or run and record a whole experiment matrix.

Without --out, runs the benchmark once with the given options and prints its
output, leaving the system settings alone.

With --out DIR, runs a matrix and appends one JSON record per run to
DIR/runs.jsonl: configuration, command, system settings before the run,
stdout/stderr, steal time, and the phase marks written by the benchmark
(src/common/phase.c). Options marked "list" take comma-separated values; the
matrix is the product of all of them and of the --config values. Each
repetition (--repeat) runs the whole matrix in a new random order, after one
warm-up run per combination. Benchmark threads are pinned to the first CPUs;
the fault handler threads get the last two (SELECTIVE_THP_CPUS).

Hardware counters slow down fault handling in a VM (2x on the policy's cold
phase), so by default every combination runs twice per repetition: without
counters, for times and memory, and with counters on the benchmark and handler
CPUs only, for page walks.

  run_benchmark.py --benchmark micro --memory-mib 128 --threads 2 --density 25
  run_benchmark.py --benchmark micro --out results/t1 --config 4k --config always \\
      --config "policy:kind=threshold,density=50%" --memory-mib 128,512 --repeat 5
"""
import argparse
import itertools
import json
import os
import random
import socket
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import system  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
HELPER_CPUS = 2
# Google TCMalloc with Temeraire, built by scripts/build_tcmalloc.sh
TCMALLOC_LIB = Path(os.environ.get("TCMALLOC_LIB", "~/deps/lib/libtcmalloc-google-0013495e.so")).expanduser()

# THP mode and monitor policy of each --config; "policy:SPEC" passes SPEC to the monitor
CONFIGS = {
    "4k": {"thp": "never"},
    "always": {"thp": "always"},
    "khugepaged": {"thp": "madvise", "policy": "khugepaged"},
}

# options that take comma-separated lists, per benchmark
AXES = {
    "micro": ["threads", "reps", "memory_mib", "density", "hot_density", "pattern", "mix", "wait", "allocator"],
    "bfs": ["threads", "reps", "graph_scale", "allocator"],
    "pagerank": ["threads", "reps", "graph_scale", "allocator"],
}


def parse_config(name):
    if name.startswith("policy:"):
        return {"thp": "never", "policy": name.split(":", 1)[1]}
    if name.startswith("khugepaged:"):
        # khugepaged:M = khugepaged with max_ptes_none M, i.e. it collapses
        # regions with at least 512 - M pages present (the policy's density N)
        return dict(CONFIGS["khugepaged"], max_ptes_none=int(name.split(":", 1)[1]))
    if name not in CONFIGS:
        raise SystemExit(f"unknown config {name}; use one of {sorted(CONFIGS)} or policy:SPEC")
    return CONFIGS[name]


def command(benchmark, params, gapbs_args):
    if benchmark == "micro":
        hot = params["hot_density"] if params["hot_density"] is not None else params["density"]
        return [str(ROOT / "bin/sequential"), str(params["memory_mib"]), str(params["reps"]),
                str(params["density"]), str(params["threads"]), params["pattern"], str(hot)] + \
               ([params["mix"]] if params.get("mix") else [])
    executable = "pr" if benchmark == "pagerank" else "bfs"
    return ([str(ROOT / "third_party/gapbs" / executable), "-g", str(params["graph_scale"]),
             "-n", str(params["reps"])] + gapbs_args.split())


def base_env(params):
    env = os.environ.copy()
    env["OMP_NUM_THREADS"] = str(params["threads"])
    env["MICRO_WAIT_PROMOTION"] = str(params.get("wait") or 0)
    if params["allocator"] not in ("glibc", "tcmalloc"):
        raise SystemExit(f"unknown allocator {params['allocator']}: use glibc or tcmalloc")
    if params["allocator"] == "tcmalloc":
        if not TCMALLOC_LIB.exists():
            raise SystemExit(f"{TCMALLOC_LIB} not found: run scripts/build_tcmalloc.sh or set TCMALLOC_LIB")
        env["LD_PRELOAD"] = str(TCMALLOC_LIB)
    else:
        env.pop("LD_PRELOAD", None)
    env.pop("SELECTIVE_THP_POLICY", None)
    return env


def cpu_times():
    """aggregate jiffies from /proc/stat: (total, steal)"""
    fields = [int(v) for v in open("/proc/stat").readline().split()[1:]]
    return sum(fields), fields[7]


def git_state():
    def git(*args):
        return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True).stdout.strip()
    return {"commit": git("rev-parse", "HEAD"), "dirty": bool(git("status", "--porcelain", "--untracked-files=no"))}


def run_recorded(args, config_name, params, rep, warmup, counters):
    config = parse_config(config_name)
    threads = int(params["threads"])
    cpus = os.cpu_count()
    if threads > cpus - HELPER_CPUS:
        print(f"warning: {threads} threads overlap the helper CPUs", file=sys.stderr)

    system.compact()
    before = system.snapshot()
    phase_log = args.out / "phases.tmp.jsonl"
    phase_log.unlink(missing_ok=True)
    region_log = args.out / "regions.tmp.jsonl"
    region_log.unlink(missing_ok=True)
    helpers = f"{cpus - HELPER_CPUS}-{cpus - 1}"
    env = base_env(params)
    env.update(PHASE_LOG=str(phase_log), OMP_PROC_BIND="close", OMP_PLACES="cores",
               SELECTIVE_THP_CPUS=helpers, PHASE_COUNTERS="1" if counters else "0",
               PHASE_CPUS=f"0-{threads - 1},{helpers}", SELECTIVE_THP_REGION_LOG=str(region_log))
    if "policy" in config:
        env["SELECTIVE_THP_POLICY"] = config["policy"]
    cmd = ["taskset", "-c", f"0-{threads - 1}"] + command(args.benchmark, params, args.gapbs_args)

    total0, steal0 = cpu_times()
    start = time.time()
    try:
        result = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=args.timeout)
        exit_code, stdout, stderr = result.returncode, result.stdout, result.stderr
    except subprocess.TimeoutExpired as expired:
        exit_code, stdout, stderr = "timeout", expired.stdout or "", expired.stderr or ""
    wall = time.time() - start
    total1, steal1 = cpu_times()

    phases = [json.loads(line) for line in phase_log.read_text().splitlines()] if phase_log.exists() else []
    phase_log.unlink(missing_ok=True)
    regions = [json.loads(line) for line in region_log.read_text().splitlines()] if region_log.exists() else []
    region_log.unlink(missing_ok=True)
    record = {
        "benchmark": args.benchmark, "config": config_name, "thp": config["thp"],
        "policy": config.get("policy"), "max_ptes_none": config.get("max_ptes_none"), "params": params, "gapbs_args": args.gapbs_args,
        "rep": rep, "warmup": warmup, "counters": counters, "time": start, "wall_s": wall,
        "cmd": cmd, "exit": exit_code, "stdout": stdout, "stderr": stderr[-4000:],
        "steal_fraction": (steal1 - steal0) / max(total1 - total0, 1),
        "system": before, "phases": phases, "regions": regions,
    }
    with open(args.out / "runs.jsonl", "a") as f:
        f.write(json.dumps(record) + "\n")
    tag = "warmup" if warmup else f"rep {rep}"
    print(f"[{tag}{' +counters' if counters else ''}] {config_name} {params} -> exit {exit_code}, {wall:.2f} s",
          flush=True)


def run_campaign(args, combos):
    for config in args.config:
        parse_config(config)
    args.out.mkdir(parents=True, exist_ok=True)
    original = system.snapshot()
    with open(args.out / "campaign.json", "a") as f:
        f.write(json.dumps({"argv": sys.argv, "host": socket.gethostname(), "git": git_state(),
                            "system": original, "khugepaged": args.khugepaged}) + "\n")

    applied = None
    def run(config, params, rep, warmup, counters):
        nonlocal applied
        parsed = parse_config(config)
        setting = (parsed["thp"], parsed.get("max_ptes_none"))
        if applied != setting:
            system.apply(parsed["thp"], args.khugepaged, parsed.get("max_ptes_none"))
            applied = setting
        run_recorded(args, config, params, rep, warmup, counters)

    counter_modes = {"both": [False, True], "on": [True], "off": [False]}[args.counters]
    matrix = [(config, params, counters) for config in args.config for params in combos
              for counters in counter_modes]
    try:
        for _ in range(args.warmup):
            for config, params, counters in matrix:
                if not counters:
                    run(config, params, -1, True, False)
        for rep in range(args.repeat):
            order = matrix[:]
            random.Random(args.seed * 1000 + rep).shuffle(order)
            for config, params, counters in order:
                run(config, params, rep, False, counters)
    finally:
        system.write(system.THP / "enabled", original["thp_enabled"])
        for name in system.KHUGEPAGED["default"]:
            system.write(system.THP / "khugepaged" / name, original["khugepaged"][name])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--benchmark", choices=["micro", "bfs", "pagerank"], required=True)
    parser.add_argument("--threads", default="2", help="list")
    parser.add_argument("--reps", help="list; hot repetitions (micro, default 100) or trials (GAPBS, default 1)")
    parser.add_argument("--memory-mib", default="128", help="list")
    parser.add_argument("--graph-scale", default="18", help="list")
    parser.add_argument("--density", default="100", help="list")
    parser.add_argument("--hot-density", help="list; default: same as --density")
    parser.add_argument("--pattern", default="sequential", help="list: sequential, random")
    parser.add_argument("--mix", help="list; micro: PERIOD:DENSE%%:SPARSE%%:all|dense|sparse, e.g. 8:100:12.5:dense "
                        "(every PERIOD-th region dense, the hot phase reads the chosen regions)")
    parser.add_argument("--wait", default="0", help="list; micro: 1 waits for promotion before the hot phase")
    parser.add_argument("--allocator", default="glibc",
                        help="list: glibc, tcmalloc (Google, Temeraire; $TCMALLOC_LIB)")
    parser.add_argument("--gapbs-args", default="", help="extra GAPBS arguments, e.g. '-i 20 -t 0'")
    parser.add_argument("--policy", default="off", help="monitor policy for a single run")
    parser.add_argument("--out", type=Path, help="record a campaign into this directory")
    parser.add_argument("--config", action="append",
                        help="campaign config, repeatable: 4k, always, khugepaged, khugepaged:MAX_PTES_NONE, policy:SPEC")
    parser.add_argument("--repeat", type=int, default=5, help="campaign repetitions")
    parser.add_argument("--warmup", type=int, default=1, help="warm-up runs per combination")
    parser.add_argument("--counters", choices=["both", "on", "off"], default="both")
    parser.add_argument("--khugepaged", choices=sorted(system.KHUGEPAGED), default="selftest")
    parser.add_argument("--timeout", type=float, default=600)
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    if args.reps is None:
        args.reps = "100" if args.benchmark == "micro" else "1"
    def values(name):
        raw = getattr(args, name)
        if raw is None:
            return [None]
        return [int(v) if v.lstrip("-").isdigit() else v for v in str(raw).split(",")]
    axes = {name: values(name) for name in AXES[args.benchmark]}
    combos = [dict(zip(axes, combo)) for combo in itertools.product(*axes.values())]

    if args.out is not None:
        if not args.config:
            raise SystemExit("--out needs at least one --config")
        run_campaign(args, combos)
        return
    if args.config:
        raise SystemExit("--config needs --out")
    for params in combos:
        env = base_env(params)
        if args.policy != "off":
            env["SELECTIVE_THP_POLICY"] = args.policy
        subprocess.run(command(args.benchmark, params, args.gapbs_args), env=env, check=True)


if __name__ == "__main__":
    main()
