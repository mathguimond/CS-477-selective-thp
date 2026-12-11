#ifndef MONITOR_H
#define MONITOR_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct monitor monitor_t;
int monitor_start(monitor_t **monitor, void *address, size_t length);
int monitor_stop(monitor_t *monitor);

// like monitor_stop, for memory that is about to be freed: queued collapses
// are dropped instead of awaited
int monitor_release(monitor_t *monitor);

#ifdef __cplusplus
}
#endif

#endif
