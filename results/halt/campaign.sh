#!/bin/bash
# does vCPU halt/wake inflate the handler cost on the pinned VM? policy cold phase with and without idle-priority spinners
cd /tmp/eval
P="policy:kind=threshold,density=50%"
run() { python3 scripts/run_benchmark.py --benchmark micro --out results/halt/$1 --config 4k --config "$P" \
  --memory-mib 512 --threads 8 --reps 20 --repeat 5 --counters off
  python3 scripts/run_benchmark.py --benchmark micro --out results/halt/$1-small --config 4k --config "$P" \
  --memory-mib 64 --threads 2 --reps 200 --repeat 5 --counters off; }
run idle
for c in 0 1 2 3 4 5 6 7 10 11; do taskset -c $c chrt -i 0 sh -c "while :; do :; done" & done
sleep 1; run spin
kill $(jobs -p); wait 2>/dev/null
echo HALT DONE
