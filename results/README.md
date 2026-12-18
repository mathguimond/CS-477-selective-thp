# Raw results behind the report

Each campaign directory holds the runner output (`runs.jsonl`, one JSON record per run,
plus `campaign.json` with the exact command line and system settings), the campaign
script (`campaign.sh`, where kept) and its log (`campaign.log`). All runs are from the
evaluation VM (12 vCPUs, Xeon 8276L, Linux 6.8.0-90) after the vCPU pinning change.
Summarize with `scripts/analyze.py`.

| Campaign | Used for |
|---|---|
| `f1d` | Figure 2, microbenchmark working-set sweep (1 thread) |
| `pr5` | Figure 2 and Table 3, PageRank (scales 20-22 at 8 threads; 1-4 threads at scale 22) |
| `f1b` | Figure 2 and Table 3, BFS (scale 20; scale 22 at 1-8 threads) and microbenchmark 1-4 threads (250 passes) |
| `f1e`, `f1f` | 2,500-pass thread reruns; host-split runs cited in Section 4.2 |
| `f2m` | Figure 3, Table 4 and Table 3's 8-thread microbenchmark point: microbenchmark at 100% and 25% density, 2,500 passes |
| `f2` | Figure 3 and Table 4, PageRank and BFS |
| `mix` | Figure 3, mixed-density microbenchmark |
| `tl-pr` | Figure 3, PageRank star (fault handler on the outgoing-contributions array only) |
| `t3` | Figure 4 and Section 3.5: THP off, always, khugepaged, khugepaged-256 with glibc and TCMalloc |
| `t2` | Figure 4, fault-handler bars (glibc and TCMalloc) |
| `alt` | Section 3.3, thresholds 1, 16 and 256 pages; size rule |
| `halt` | Section 4.2, vCPU halt/wake effect on the fault handler's cold phase |
