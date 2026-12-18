#!/bin/bash
# Coverage-over-time + contributions-only PageRank (scratch tree /tmp/tl, meminfo sampler 10 ms)
cd /tmp/tl
CONFIGS=(--config 4k --config always --config khugepaged --config khugepaged:256 --config "policy:kind=threshold,density=50%")
taskset -c 8-9 python3 scripts/run_benchmark.py --benchmark pagerank --out results/tl-pr "${CONFIGS[@]}" \
  --config "contrib:kind=threshold,density=50%" \
  --graph-scale 22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 3 --timeout 300
taskset -c 8-9 python3 scripts/run_benchmark.py --benchmark micro --out results/tl-micro "${CONFIGS[@]}" \
  --memory-mib 512 --density 100 --threads 8 --reps 10000 --wait 0 --repeat 5 --timeout 300
echo TL DONE
