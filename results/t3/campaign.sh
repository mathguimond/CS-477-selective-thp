#!/bin/bash
# khugepaged rerun after the monitor.c fix (MADV_NOHUGEPAGE before the pre-touch), glibc vs TCMalloc, with 4k/always controls
cd /tmp/eval
CONFIGS=(--config 4k --config always --config khugepaged --config khugepaged:256)
python3 scripts/run_benchmark.py --benchmark bfs --out results/t3/bfs "${CONFIGS[@]}" \
  --allocator glibc,tcmalloc --graph-scale 22 --threads 8 --reps 16 --repeat 3 --timeout 300
python3 scripts/run_benchmark.py --benchmark pagerank --out results/t3/pagerank "${CONFIGS[@]}" \
  --allocator glibc,tcmalloc --graph-scale 22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 3 --timeout 300
echo T3 DONE
