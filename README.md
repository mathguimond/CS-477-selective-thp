
# CS-477 Project 3: Fault-Guided Selective Huge Pages

Advanced Operating Systems — EPFL, Fall 2026

## Overview

This project investigates whether first-touch memory access patterns
can guide the selective promotion of regular 4 KiB pages into 2 MiB
Transparent Huge Pages (THPs).

The goal is to achieve performance comparable to Linux's automatic
THP management while reducing unnecessary huge-page usage and
memory overhead.

The project uses Linux's `userfaultfd` interface to track first
accesses and `MADV_COLLAPSE` to request huge-page promotion.

## Project Components

### 1. Benchmarks and Application Analysis

Three benchmarks:
- A configurable microbenchmark (access pattern, density, working-set size)
- Breadth-first search (BFS) from GAPBS
- PageRank from GAPBS

Analyze TLB behavior and sensitivity to huge pages.

### 2. Fault Handler and Promotion Policy

- Track first page accesses using `userfaultfd`.
- Record page density and contiguous access patterns.
- Implement basic and configurable promotion policies.
- Promote eligible regions using `MADV_COLLAPSE`.
- Test correctness and concurrent access handling.

### 3. Performance Evaluation

Compare five memory management approaches:
- THP disabled
- Automatic THP allocation
- Background promotion using khugepaged
- khugepaged limited to dense regions (`max_ptes_none` = 256)
- Custom fault-guided promotion policy

Measure runtime, memory usage, THP coverage, TLB misses,
and promotion overhead.

### 4. Memory Allocator Comparison

Compare glibc malloc and Google TCMalloc (with Temeraire) on BFS and
PageRank under identical THP settings.

## Repository Structure

- `include/` — Shared interfaces and data structures
- `src/common/` — Shared memory allocation utilities
- `src/benchmarks/` — Benchmark implementations
- `src/observer/` — Fault handler and promotion worker
- `src/policy/` — Promotion policies
- `scripts/` — Experiment automation
- `configs/` — Experiment configurations
- `tests/` — Correctness and integration tests
- `results/` — Experimental results
- `docs/` — Project documentation

## Requirements

- Linux with Transparent Huge Pages and userfaultfd support
- Linux 6.1 or newer at runtime (`MADV_COLLAPE`)
- GCC with C11 support (and the ASan/UBSan/TSan runtimes for `make test-asan` / `make test-tsan`)
- GNU Make
- Python 3 (for evaluation scripts)
- Linux perf (for hardware performance measurements)
- Google TCMalloc (for allocator comparison)

## Building

The project uses a Makefile.

```bash
make               # Build or validate the current project
make check         # Verify shared headers (including policy.h)
make test          # Build and run every tests/test_*.c
make test-asan     # Same tests under AddressSanitizer + UBSan
make test-tsan     # Same tests under ThreadSanitizer
make test-all      # test + test-asan + test-tsan
make check-kernel LINUX_SRC=path/to/linux  # Verify kernel assumptions
make clean         # Remove generated build files
```


Tests link the common, observer, and policy sources. `make` checks the shared headers, while `make test` runs the unit tests.
Build the benchmarks from the project root:

```bash
make bin/sequential
make gapbs
make test
```

Executables are located in `bin/sequential`, `third_party/gapbs/bfs`, and `third_party/gapbs/pr`.


## Benchmarks

The project includes three benchmarks:
- **Microbenchmark:** Configurable memory access patterns, density, and working-set size.
- **BFS:** Breadth-First Search from the GAP Benchmark Suite (GAPBS).
- **PageRank:** PageRank from GAPBS.

### Setup

Clone the repository with its submodules:

```bash
git clone --recurse-submodules https://github.com/mathguimond/CS-477-selective-thp.git project
cd project
```

If already cloned:

```bash
git submodule update --init --recursive
```

Apply our GAPBS modifications (2 MiB-aligned, tracked allocations and per-trial phase marks):

```bash
cd third_party/gapbs
git apply ../../patches/gapbs-alignment.patch
cd ../..
```

If an older version of the patch is already applied, reset the submodule first:

```bash
git -C third_party/gapbs checkout -- . && rm -f third_party/gapbs/src/aligned_alloc.h
```

Compile the benchmarks:

```bash
make bin/sequential
make gapbs
```

### Running Benchmarks

All benchmarks can be executed from the project root using `scripts/run_benchmark.py`.

**Microbenchmark:**

```bash
python3 scripts/run_benchmark.py --benchmark micro \
    --memory-mib 128 --threads 2 --density 25 --pattern random
```

Additional options:
- `--hot-density`: Density during the hot phase (default: same as cold density; must not exceed it).
- `--reps`: Number of hot-phase repetitions (default: 100).
- `--pattern`: `sequential` or `random`.
- `--wait 1`: wait until huge-page coverage is stable before the hot phase, and print the promotion time (sets `MICRO_WAIT_PROMOTION=1`).
- `--mix PERIOD:DENSE%:SPARSE%:HOT`: two densities instead of one. Every PERIOD-th 2 MiB region gets DENSE% of its pages touched, the others SPARSE%, and HOT (`all`, `dense` or `sparse`) picks which regions the hot phase reads. `--mix 8:100:12.5:dense` is the report's upper-bound case, where first-touch density predicts later use.

**BFS:**

```bash
python3 scripts/run_benchmark.py --benchmark bfs \
    --graph-scale 18 --threads 2
```

**PageRank:**

```bash
python3 scripts/run_benchmark.py --benchmark pagerank \
    --graph-scale 18 --threads 2
```

For GAPBS, `--graph-scale N` generates a graph with approximately 2^N vertices. The default is 18.


### Selective THP Monitoring

Monitoring is disabled by default. Use `--policy` to enable the fault handler and choose a promotion policy.

```bash
python3 scripts/run_benchmark.py --benchmark micro \
    --memory-mib 128 --density 25 --policy "kind=threshold,density=25%"

python3 scripts/run_benchmark.py --benchmark bfs \
    --graph-scale 18 --policy "kind=threshold,density=25%"
```

Use `--policy off` to run without monitoring.

`--policy khugepaged` is the khugepaged baseline instead: the monitored memory starts with 4 KiB pages (one page per 2 MiB region is touched first) and is marked `MADV_HUGEPAGE`, so khugepaged promotes it later. The range is marked `MADV_NOHUGEPAGE` before that first touch, because an allocator that reuses freed memory (TCMalloc) can hand back a range still marked `MADV_HUGEPAGE`, where the touch would fault in a whole huge page. It needs THP `enabled=madvise`.

`SELECTIVE_THP_CPUS` (e.g. `10-11`) pins the fault handler and collapse worker threads; otherwise they inherit the affinity of the thread that started monitoring.

The handler tracks initial 4 KiB page faults and promotes selected 2 MiB regions using `MADV_COLLAPSE`. It reports fault counts, promotion decisions, successful promotions, failures, and collapse time.


### Recorded Experiments

With `--out DIR`, the runner runs a matrix and appends one JSON record per run to `DIR/runs.jsonl`: system settings, benchmark output, and per phase the time, page-walk counters, RSS and huge-page coverage. Options take comma-separated lists, and `--config` (repeatable) selects the system configuration:

| Config | THP `enabled` | Huge pages come from |
|---|---|---|
| `4k` | `never` | nowhere |
| `always` | `always` | the kernel, at fault time |
| `khugepaged` | `madvise` | khugepaged, after 4 KiB first touches |
| `khugepaged:M` | `madvise` | khugepaged with `max_ptes_none` M (the report's khugepaged-256 is `khugepaged:256`) |
| `policy:SPEC` | `never` | the fault handler only, with promotion policy SPEC (`MADV_COLLAPSE` works under `never`) |

The THP and khugepaged settings are applied through `scripts/system.py` (uses sudo) and restored afterwards. `--khugepaged` picks the khugepaged settings: `selftest` (default: 10 ms scan interval, as in the kernel's khugepaged selftests) or `default` (Linux defaults, 10 s). `system.py` can also be used directly:

```bash
python3 scripts/system.py show                       # current settings as JSON
python3 scripts/system.py apply --thp madvise --khugepaged selftest
python3 scripts/system.py compact                    # compact memory
```

```bash
python3 scripts/run_benchmark.py --benchmark micro --out results/t1 \
    --config 4k --config always --config "policy:kind=threshold,density=50%" \
    --memory-mib 128,512 --density 25,100 --repeat 5
```

Each repetition runs every combination in a new random order, after one warm-up run per combination. Hardware counters slow down fault handling in a VM, so each combination also runs twice per repetition: without counters (use these for times) and with counters (for page walks); `--counters on|off` runs only one of the two. Benchmark threads are pinned to the first CPUs and the fault handler threads to the last two.

Phases are recorded by `phase_mark()` (`include/phase.h`): the microbenchmark marks `setup`, `cold`, optionally `promote`, and `hot`; GAPBS marks `build` and, for each trial, `between` and `trial`. The recorder is controlled by environment variables, which the runner sets: `PHASE_LOG` (output file; unset disables it), `PHASE_COUNTERS=0` (no counters), and `PHASE_CPUS` (CPUs to count on). Counting on all CPUs needs `kernel.perf_event_paranoid <= 0`, which `system.py apply` sets.

**Analysis and figures.** `scripts/analyze.py` summarizes one or more result directories into one row per combination, excluding warm-ups: medians of the runs without counters for times (`runtime` is ns per hot access for the microbenchmark and the median trial in ms for GAPBS), and the page-walk share from the runs with counters. `scripts/figures.py` turns a summary into the report's figures: `tradeoff.tex` (Figure 3, speedup vs. huge-page memory, with a mixed-density panel when the summary has `--mix` runs) and, with `--allocators`, `allocators.tex` (Figure 4, BFS with glibc vs. TCMalloc). The PageRank star in Figure 3 (fault handler on the outgoing-contributions array only) was added to `tradeoff.tex` by hand; regenerating the figure drops it.

```bash
python3 scripts/analyze.py results/t1 results/t2 --csv summary.csv
python3 scripts/figures.py summary.csv --out report/figures --allocators allocators.csv
```


### Allocator Selection

The runner supports two allocators:

```bash
--allocator glibc
--allocator tcmalloc     # Google TCMalloc with Temeraire (hugepage-aware), LD_PRELOADed
```

Example:

```bash
python3 scripts/run_benchmark.py --benchmark bfs \
    --graph-scale 18 --threads 2 --allocator tcmalloc
```

`tcmalloc` is Google TCMalloc with Temeraire (hugepage-aware), loaded with `LD_PRELOAD`. It has no releases, so `scripts/build_tcmalloc.sh` builds a pinned commit as a shared library (needs `git` and [bazelisk](https://github.com/bazelbuild/bazelisk)):

```bash
scripts/build_tcmalloc.sh    # -> ~/deps/lib/libtcmalloc-google-0013495e.so
```

Set `TCMALLOC_LIB` to use a library elsewhere.

The allocator comparison is primarily intended for BFS and PageRank, since the microbenchmark allocates its main arena directly using `mmap()`.


### Integration Details

All three benchmarks are integrated with the fault handler through `include/monitor.h` and `src/common/monitor.c`.

- The microbenchmark registers its arena before the first memory access.
- BFS and PageRank track every array of at least 2 MiB that the timed kernels use: the final graph's index and neighbour arrays, PageRank's `scores` and `outgoing_contrib`, and BFS's `parent` array and frontier queue. Arrays used only while building the graph are not tracked.
- Graph arrays are first touched during graph construction, per-trial arrays inside each trial. Trials do not wait for pending promotions: collapses continue in the background, as khugepaged's would.
- All monitored regions are unregistered before their memory is freed; when GAPBS frees an array, queued collapses are dropped and only a running one is awaited.
- GAPBS modifications are maintained in `patches/gapbs-alignment.patch`.
- Hardware TLB-miss measurements should be performed on a machine with accessible performance counters.

The three benchmarks have passed correctness tests with monitoring enabled and disabled. The performance evaluation is in the report (`report/main.tex`).


## Promotion Policy
 
`include/policy.h` and `src/policy/` decide which 2 MiB regions to
promote. The policy is pure logic: it receives first-touch events and
answers "keep tracking", "promote now" or "stop tracking". Only
`collapse.c` makes a syscall (`madvise(MADV_COLLAPSE)`); all
`userfaultfd` handling stays in the observer.
 
| File | Role |
|---|---|
| `include/policy.h` | Config, per-region state, API, statistics |
| `src/policy/policy.c` | Density/run thresholds, promotion budget, retry/backoff state machine |
| `src/policy/policy_config.c` | Parser for config spec strings |
| `src/policy/collapse.c` | One `MADV_COLLAPSE` per 2 MiB region, reports result to the policy |
| `tests/test_policy.c` | Unit, property and thread-race tests |
 
All API calls take one internal lock, so the fault handler and the
collapse workers may call the policy concurrently.
 
### Configuration
 
A policy is configured with a spec string of `key=value` pairs, parsed
by `promo_config_parse()`. Unspecified keys keep their defaults.
 
| Key | Values | Default | Meaning |
|---|---|---|---|
| `kind` | `never`, `always`, `threshold` | `threshold` | Policy family |
| `density` | pages `1..512`, or percent such as `25%` | `256` (50%) | Touched pages needed |
| `run` | pages `1..512` | `64` | Contiguous touched pages needed |
| `combine` | `density`, `run`, `and`, `or` | `density` | How the two tests combine |
| `budget` | integer, `0` = unlimited | `0` | Maximum regions held for promotion |
| `attempts` | `1..1000` | `3` | Collapse attempts per region |
| `backoff_ms` | `0..3600000` | `5` | Delay after first transient failure (doubles) |
| `backoff_max_ms` | `0..3600000` | `200` | Cap on the delay |
| `workers` | `1..1024` | `1` | Advisory: collapse worker threads |
 
```
kind=threshold,density=25%                       # promote at 128 touched pages
kind=threshold,density=12.5%,run=64,combine=or   # sparse but locally dense
kind=always                                      # promote every region on first touch
kind=never                                       # stop tracking at first touch, never promote
```
 
`kind=always` and `kind=never` run the same tracking and collapse path
as `threshold`, so they isolate the policy decision. They are not the
system baselines: "THP disabled", "always-THP" and khugepaged are
kernel settings, and `kind=always` still promotes through `MADV_COLLAPSE`.
 
### Observer contract
 
```c
/* fault handler */
promo_decision d = promo_policy_touch(&pol, region, page_idx, now_ns);
if (d == PROMO_NOW || d == PROMO_NEVER)
    /* UFFDIO_UNREGISTER exactly this 2 MiB range */;
if (d == PROMO_NOW)
    /* enqueue region for a collapse worker */;
 
/* collapse worker, when the region is due */
promo_next n = promo_run_collapse(&pol, region);
if (n == PROMO_NEXT_RETRY)
    /* requeue at region->retry_at_ns */;
```
 
- Region bases must be 2 MiB aligned; `promo_region_init()` rejects others.
- Register with `UFFDIO_REGISTER_MODE_MISSING` only, and resolve faults
  with `UFFDIO_COPY` from a zero-filled buffer. Do not use
  `UFFDIO_ZEROPAGE`: a region populated only by zero-page mappings
  cannot collapse (see below).
- Unregister the range before calling `promo_run_collapse()`.
- Faults already read from the userfaultfd when the range is
  unregistered still arrive; the policy counts them as `late_touches`
  and ignores them. Treat `EEXIST`, `ENOENT` and `EINVAL` from resolving
  them as harmless.
- Create the userfaultfd with `UFFD_USER_MODE_ONLY` (or use
  `/dev/userfaultfd`) unless the process has the privileges to trap
  kernel faults; `vm.unprivileged_userfaultfd` defaults to 0.
### Kernel assumptions
 
The policy's error handling depends on these properties of
`mm/khugepaged.c`:
 
| Assumption | Consequence in the code |
|---|---|
| `collapse_max_ptes_none()` returns 0 for a userfaultfd-armed VMA | A registered region with holes fails (`EBUSY`), so unregister first |
| `MADV_COLLAPSE` ignores khugepaged's `max_ptes_none` (`collapse_policy_madvise()` allows `HPAGE_PMD_NR`) | The density threshold is the only gate; a promoted region adds `(512 - touched) * 4 KiB` of zero-filled memory |
| `madvise_collapse()` returns only the errno of the last failed region | One region per call |
| No whole aligned 2 MiB region in the range: returns 0, does nothing | Bases are validated up front |
| `hugepage_vma_revalidate()` requires `vma_has_anon_rmap()` | Zero-page-only regions fail with `EINVAL`; resolve with `UFFDIO_COPY` |
| `madvise_collapse_errno()`: `ENOMEM` (no hugepage), `EBUSY` (cgroup charge or none-PTE limit), `EAGAIN` (page locked/pinned/off-LRU), anything else `EINVAL` | `ENOMEM`/`EBUSY`/`EAGAIN` retry with backoff; the rest give up |
| `MADV_COLLAPSE` is independent of the THP sysfs settings (kernel THP docs) | Works with `enabled=never`; not covered by `check-kernel` |
 
`make check-kernel` greps `../linux/mm/khugepaged.c` for all of these
except the last, and checks `MADV_COLLAPSE == 25` (the fallback value in
`collapse.c`). It exits non-zero if the kernel source no longer matches,
in which case the comments and retry classification in `src/policy/`
need a second look. A version other than 7.1 only produces a warning.
 
### Tests
 
`make test`, `make test-asan` and `make test-tsan` build and run every
`tests/test_*.c`. `tests/test_policy.c` covers:
 
- Run-length tracking across bitmap word boundaries, density and run
  thresholds, and the `and`/`or` combinations.
- `always`/`never`, the promotion budget (and its refund on give-up).
- The collapse state machine: retries, exponential backoff and cap,
  attempt exhaustion, permanent errors, invalid transitions.
- Late and duplicate touches, invalid indices, misaligned bases.
- A property test: the decision depends only on the set of touched
  pages, not the order.
- A thread race: eight threads cross the threshold together and exactly
  one receives `PROMO_NOW`.
- The config parser, including malformed specs.
`tests/test_fault_handler.c` and `tests/test_mem_integrity.c` test the
fault handler against a real `userfaultfd` and `MADV_COLLAPSE`
(zero-filled pages, concurrent faults on one page, the policy modes,
multiple regions, data kept intact after collapse; report Section 4.1), and
`tests/test_arena.c` tests the arena.
 
### Limitations
 
- The policy only sees first touches. Density means "populated", not
  "reused", and a region that never reaches its threshold stays
  registered and keeps paying a fault per page (there is no timeout).
- There is no demotion path for a region promoted in an earlier phase.
- `budget` counts regions, not bytes of RSS.


## References

- Linux kernel documentation: Transparent Hugepage Support
- Linux manual: userfaultfd(2)
- Linux manual: madvise(2)
- Temeraire: Hugepage-Aware Allocator (OSDI 2021)

