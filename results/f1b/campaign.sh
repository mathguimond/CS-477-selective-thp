#!/bin/bash
# New VM setup (pinned vCPUs, fixed 2.17 GHz). Sensitivity table + F1 (THP on/off vs threads).
cd /tmp/eval
OUT=results/f1b
mkdir -p $OUT
# F1: threads at the fixed working sets (their 1-thread micro / 8-thread GAPBS points are also table rows)
python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro-threads --config 4k --config always \
  --memory-mib 512 --reps 250 --threads 1,2,4,8 --repeat 5
python3 scripts/run_benchmark.py --benchmark pagerank --out $OUT/pagerank-threads --config 4k --config always \
  --graph-scale 22 --threads 1,2,4,8 --reps 3 --gapbs-args "-t 0" --repeat 3 --timeout 1800
python3 scripts/run_benchmark.py --benchmark bfs --out $OUT/bfs-threads --config 4k --config always \
  --graph-scale 22 --threads 1,2,4,8 --reps 16 --repeat 3 --timeout 1800
# sensitivity table: remaining working sets
for pair in 4:30000 8:15000 2048:60; do
  python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro-size --config 4k --config always \
    --memory-mib ${pair%%:*} --reps ${pair##*:} --threads 1 --repeat 5
done
python3 scripts/run_benchmark.py --benchmark pagerank --out $OUT/pagerank-scale --config 4k --config always \
  --graph-scale 20,21 --threads 8 --reps 3 --gapbs-args "-t 0" --repeat 3 --timeout 900
python3 scripts/run_benchmark.py --benchmark bfs --out $OUT/bfs-scale --config 4k --config always \
  --graph-scale 20 --threads 8 --reps 16 --repeat 3 --timeout 900
echo F1B DONE
