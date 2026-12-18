#!/bin/bash
# access order on the pinned VM, then glibc vs TCMalloc on GAPBS (micro uses mmap, so no allocator)
cd /tmp/eval
python3 scripts/run_benchmark.py --benchmark micro --out results/order --config 4k --config always \
  --memory-mib 512 --pattern sequential,random --threads 1 --reps 250 --repeat 5
python3 scripts/run_benchmark.py --benchmark micro --out results/order --config 4k --config always \
  --memory-mib 512 --pattern sequential,random --threads 8 --reps 2500 --repeat 5
CONFIGS=(--config 4k --config always --config khugepaged --config khugepaged:256 --config "policy:kind=threshold,density=50%")
python3 scripts/run_benchmark.py --benchmark pagerank --out results/t2/pagerank "${CONFIGS[@]}" \
  --allocator glibc,tcmalloc --graph-scale 22 --threads 8 --reps 5 --gapbs-args "-t 0" --repeat 3 --timeout 1800
python3 scripts/run_benchmark.py --benchmark bfs --out results/t2/bfs "${CONFIGS[@]}" \
  --allocator glibc,tcmalloc --graph-scale 22 --threads 8 --reps 16 --repeat 3 --timeout 1800
echo T2 DONE
