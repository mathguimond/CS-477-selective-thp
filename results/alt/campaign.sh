#!/bin/bash
# alternative policies: early promotion (kind=always, density=16) and a size rule (PageRank, neighbour array untracked)
OUT=/tmp/eval/results/alt
mkdir -p $OUT
P50="policy:kind=threshold,density=50%"
EARLY=(--config "policy:kind=always" --config "policy:kind=threshold,density=16")
cd /tmp/eval
python3 scripts/run_benchmark.py --benchmark micro --out $OUT/micro --config 4k --config "$P50" "${EARLY[@]}" \
  --memory-mib 512 --density 25,100 --threads 8 --reps 2500 --wait 1 --repeat 3
python3 scripts/run_benchmark.py --benchmark bfs --out $OUT/bfs --config 4k --config "$P50" "${EARLY[@]}" \
  --graph-scale 22 --threads 8 --reps 16 --repeat 3 --timeout 1800
python3 scripts/run_benchmark.py --benchmark pagerank --out $OUT/pagerank --config 4k --config always --config "$P50" "${EARLY[@]}" \
  --graph-scale 22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 2 --timeout 1800
cd /tmp/alt
python3 scripts/run_benchmark.py --benchmark pagerank --out $OUT/pagerank-size --config "$P50" --config "policy:kind=always" \
  --graph-scale 22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 2 --timeout 1800
echo ALT DONE
