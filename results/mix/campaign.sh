#!/bin/bash
# mixed-density micro: every 8th region 100%, the rest 12.5%; hot phase reads dense / all / sparse regions
cd /tmp/eval
CONFIGS=(--config 4k --config always --config khugepaged --config khugepaged:256 --config "policy:kind=threshold,density=50%")
python3 scripts/run_benchmark.py --benchmark micro --out results/mix "${CONFIGS[@]}" \
  --memory-mib 512 --threads 8 --reps 50000 --mix 8:100:12.5:dense,8:100:12.5:all,8:100:12.5:sparse \
  --wait 1 --repeat 5 --timeout 300
echo MIX DONE
