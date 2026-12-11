#ifndef PHASE_H
#define PHASE_H

#ifdef __cplusplus
extern "C" {
#endif

// Records a phase boundary as one JSON line in the file named by PHASE_LOG
// (no-op when unset): time, hardware counters summed over all CPUs, and this
// process's memory and THP state. A phase is the span between two marks.
// "start" and "exit" are marked automatically. Call from one thread at a time.
// PHASE_COUNTERS=0 skips the counters; PHASE_CPUS (e.g. "0-3,10-11") limits
// them to some CPUs. Counters slow down fault handling noticeably in a VM.
void phase_mark(const char *label);

#ifdef __cplusplus
}
#endif

#endif
