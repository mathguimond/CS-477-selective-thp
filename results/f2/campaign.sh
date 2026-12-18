#!/bin/bash
# F2 (tradeoff) + T1 (cost): 5 configs at the fixed working sets.
cd /tmp/eval
OUT=results/f2
mkdir -p $OUT
CONFIGS=(--config 4k --config always --config khugepaged --config khugepaged:256 --config "policy:kind=threshold,density=50%")
# micro: tradeoff at 8 threads, two densities; cost scaling over threads at 100%
python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro "${CONFIGS[@]}" \
  --memory-mib 512 --density 25,100 --threads 8 --reps 250 --wait 1 --repeat 5
python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro-threads "${CONFIGS[@]}" \
  --memory-mib 512 --density 100 --threads 1,2,4 --reps 250 --wait 1 --repeat 5
python3 scripts/run_benchmark.py --benchmark pagerank --out $OUT/pagerank "${CONFIGS[@]}" \
  --graph-scale 22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 3 --timeout 1800
python3 scripts/run_benchmark.py --benchmark bfs --out $OUT/bfs "${CONFIGS[@]}" \
  --graph-scale 22 --threads 8 --reps 16 --repeat 3 --timeout 1800
echo F2 DONE
