import argparse
import os
import subprocess
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--benchmark", choices=["micro", "bfs", "pagerank"], required=True)
parser.add_argument("--threads", type=int, default=2)
parser.add_argument("--reps", type=int)
parser.add_argument("--memory-mib", type=int, default=128)
parser.add_argument("--graph-scale", type=int, default=18)
parser.add_argument("--density", type=int, default=100)
parser.add_argument("--hot-density", type=int)
parser.add_argument("--pattern", choices=["sequential", "random"], default="sequential")
parser.add_argument("--allocator", choices=["glibc", "tcmalloc"], default="glibc")
parser.add_argument("--policy", default="off")
args = parser.parse_args()

root = Path(__file__).resolve().parents[1]
env = os.environ.copy()
env["OMP_NUM_THREADS"] = str(args.threads)

# Google TCMalloc with Temeraire, built by scripts/build_tcmalloc.sh
tcmalloc_lib = Path(os.environ.get("TCMALLOC_LIB", "~/deps/lib/libtcmalloc-google-0013495e.so")).expanduser()

if args.allocator == "tcmalloc":
    if not tcmalloc_lib.exists():
        raise SystemExit(f"{tcmalloc_lib} not found: run scripts/build_tcmalloc.sh or set TCMALLOC_LIB")
    env["LD_PRELOAD"] = str(tcmalloc_lib)
else:
    env.pop("LD_PRELOAD", None)

if args.policy == "off":
    env.pop("SELECTIVE_THP_POLICY", None)
else:
    env["SELECTIVE_THP_POLICY"] = args.policy

if args.benchmark == "micro":
    reps = args.reps if args.reps is not None else 100
    hot_density = args.hot_density if args.hot_density is not None else args.density

    cmd = [str(root / "bin/sequential"), str(args.memory_mib), str(reps), str(args.density), str(args.threads), args.pattern, str(hot_density)]

else:
    reps = args.reps if args.reps is not None else 1
    executable = "pr" if args.benchmark == "pagerank" else "bfs"

    cmd = [str(root / "third_party/gapbs" / executable), "-g", str(args.graph_scale), "-n", str(reps)]

subprocess.run(cmd, env=env, check=True)
