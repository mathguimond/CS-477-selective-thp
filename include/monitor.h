#ifndef MONITOR_H
#define MONITOR_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct monitor monitor_t;
int monitor_start(monitor_t **monitor, void *address, size_t length);
int monitor_stop(monitor_t *monitor);

#ifdef __cplusplus
}
#endif

#endif
