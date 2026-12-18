#!/bin/bash
# micro F2 + cost rerun with a 10x longer hot phase (250 reps were too short at 8 threads)
cd /tmp/eval
OUT=results/f2m
mkdir -p $OUT
CONFIGS=(--config 4k --config always --config khugepaged --config khugepaged:256 --config "policy:kind=threshold,density=50%")
python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro "${CONFIGS[@]}" \
  --memory-mib 512 --density 25,100 --threads 8 --reps 2500 --wait 1 --repeat 5
python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro-threads "${CONFIGS[@]}" \
  --memory-mib 512 --density 100 --threads 1,2,4 --reps 2500 --wait 1 --repeat 5 --timeout 1200
echo F2M DONE
