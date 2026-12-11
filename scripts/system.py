#!/usr/bin/env python3
"""Apply and record the kernel settings an experiment depends on.

  system.py apply --thp never|madvise|always [--khugepaged default|selftest] [--max-ptes-none N]
  system.py compact     compact memory, before each run
  system.py show        print the current settings as JSON

Writes go through sudo when not run as root.
"""
import argparse
import json
import os
import platform
import subprocess
from pathlib import Path

THP = Path("/sys/kernel/mm/transparent_hugepage")

# "default" is Linux's (~1.6 MB/s of promotion, nothing within a run of a few
# seconds); "selftest" is what the kernel's own khugepaged selftests use
# (tools/testing/selftests/mm/khugepaged.c)
KHUGEPAGED = {
    "default": {"scan_sleep_millisecs": 10000, "alloc_sleep_millisecs": 60000,
                "pages_to_scan": 4096, "max_ptes_none": 511},
    "selftest": {"scan_sleep_millisecs": 10, "alloc_sleep_millisecs": 10,
                 "pages_to_scan": 4096, "max_ptes_none": 511},
}


def write(path, value):
    if os.geteuid() == 0:
        Path(path).write_text(f"{value}\n")
    else:
        subprocess.run(["sudo", "tee", str(path)], input=f"{value}\n", text=True,
                       stdout=subprocess.DEVNULL, check=True)


def selected(path):
    """'always [madvise] never' -> 'madvise'"""
    text = Path(path).read_text()
    return text[text.index("[") + 1:text.index("]")] if "[" in text else text.strip()


def apply(thp, khugepaged="selftest", max_ptes_none=None):
    write(THP / "enabled", thp)
    settings = dict(KHUGEPAGED[khugepaged])
    if max_ptes_none is not None:
        settings["max_ptes_none"] = max_ptes_none
    for name, value in settings.items():
        write(THP / "khugepaged" / name, value)
    # phase.c counts per CPU, which needs paranoid <= 0
    write("/proc/sys/kernel/perf_event_paranoid", -1)


def compact():
    write("/proc/sys/vm/compact_memory", 1)


def free_2m_blocks():
    """free physically contiguous 2 MiB blocks, from /proc/buddyinfo (order >= 9)"""
    total = 0
    for line in open("/proc/buddyinfo"):
        counts = [int(c) for c in line.split()[4:]]
        total += sum(n << (order - 9) for order, n in enumerate(counts) if order >= 9)
    return total


def snapshot():
    meminfo = {line.split(":")[0]: int(line.split()[1]) for line in open("/proc/meminfo")}
    cpu = next(line.split(":", 1)[1].strip() for line in open("/proc/cpuinfo")
               if line.startswith("model name"))
    return {
        "kernel": platform.release(),
        "cpu": cpu,
        "cpus": os.cpu_count(),
        "mem_total_kb": meminfo["MemTotal"],
        "mem_free_kb": meminfo["MemFree"],
        "free_2m_blocks": free_2m_blocks(),
        "thp_enabled": selected(THP / "enabled"),
        "thp_defrag": selected(THP / "defrag"),
        "mthp_enabled": {p.name: selected(p / "enabled") for p in sorted(THP.glob("hugepages-*"))},
        "khugepaged": {p.name: int(p.read_text()) for p in sorted((THP / "khugepaged").iterdir())},
        "perf_event_paranoid": int(Path("/proc/sys/kernel/perf_event_paranoid").read_text()),
        "nmi_watchdog": int(Path("/proc/sys/kernel/nmi_watchdog").read_text()),
        "load_avg": os.getloadavg(),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    apply_parser = commands.add_parser("apply")
    apply_parser.add_argument("--thp", choices=["never", "madvise", "always"], required=True)
    apply_parser.add_argument("--khugepaged", choices=sorted(KHUGEPAGED), default="selftest")
    apply_parser.add_argument("--max-ptes-none", type=int)
    commands.add_parser("compact")
    commands.add_parser("show")
    args = parser.parse_args()

    if args.command == "apply":
        apply(args.thp, args.khugepaged, args.max_ptes_none)
    elif args.command == "compact":
        compact()
    print(json.dumps(snapshot(), indent=2))


if __name__ == "__main__":
    main()
