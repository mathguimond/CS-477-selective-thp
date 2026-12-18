#!/bin/bash
# PageRank rows of Tables 3 and 4 with 5 trials per run (was 3), matching Figure 2
cd /tmp/eval
python3 scripts/run_benchmark.py --benchmark pagerank --out results/pr5/scale --config 4k --config always \
  --graph-scale 20,21,22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 3 --timeout 300
python3 scripts/run_benchmark.py --benchmark pagerank --out results/pr5/threads --config 4k --config always \
  --graph-scale 22 --threads 1,2,4 --reps 5 --gapbs-args "-t 0" --repeat 3 --counters off --timeout 300
echo PR5 DONE
