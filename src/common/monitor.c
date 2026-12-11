#include "monitor.h"
#include "fault_handler.h"
#include "policy.h"

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>

struct monitor {
    fault_handler_t *handler;
    promo_policy policy;
    promo_region *regions;
    size_t count;
};

int monitor_start(monitor_t **output, void *address, size_t length) {
    if (output == NULL || *output != NULL) {
        errno = EINVAL;
        return -1;
    }

    const char *spec = getenv("SELECTIVE_THP_POLICY");

    if (spec == NULL || *spec == '\0' || strcmp(spec, "off") == 0) { return 0; }

    if (address == NULL || length == 0 || (uintptr_t)address % PROMO_REGION_SIZE || length % PROMO_REGION_SIZE) {
        errno = EINVAL;
        return -1;
    }

    if (strcmp(spec, "khugepaged") == 0) {
        // khugepaged baseline: 4 KiB pages first, promotion by khugepaged later.
        // Touching one page per region before MADV_HUGEPAGE keeps the first
        // fault from getting a huge page directly; later faults stay 4 KiB
        // because the region already has a page table.
        if (madvise(address, length, MADV_DONTNEED) != 0) { return -1; }
        for (size_t offset = 0; offset < length; offset += PROMO_REGION_SIZE) {
            ((volatile char *)address)[offset] = 0;
        }
        return madvise(address, length, MADV_HUGEPAGE);
    }

    promo_config config;
    char error[128];

    int result = promo_config_parse(spec, &config, error, sizeof(error));
    if (result != 0) {
        fprintf(stderr, "Invalid policy: %s\n", error);
        errno = -result;
        return -1;
    }

    monitor_t *monitor = calloc(1, sizeof(*monitor));
    if (monitor == NULL) { return -1; }

    result = promo_policy_init(&monitor->policy, &config);
    if (result != 0) {
        free(monitor);
        errno = -result;
        return -1;
    }

    monitor->count = length / PROMO_REGION_SIZE;
    monitor->regions = calloc(monitor->count, sizeof(promo_region));

    if (monitor->regions == NULL) { goto fail; }

    if (fault_handler_start(&monitor->handler) != 0) { goto fail; }

    for (size_t i = 0; i < monitor->count; i++) {
        void *addr = (char *)address + i * PROMO_REGION_SIZE;

        if (promo_region_init(&monitor->regions[i], (uintptr_t)addr) != 0) {
            errno = EINVAL;
            goto fail;
        }

        if (fault_handler_attach_policy(monitor->handler, &monitor->policy, &monitor->regions[i]) != 0) {
            goto fail;
	}
    }

    if (madvise(address, length, MADV_DONTNEED) != 0) { goto fail; }
    for (size_t i = 0; i < monitor->count; i++) {
        void *addr = (char *)address + i * PROMO_REGION_SIZE;
        if (fault_handler_register(monitor->handler, addr, PROMO_REGION_SIZE) != 0) { goto fail; }
    }

    *output = monitor;
    return 0;

fail:
    {
        int saved_errno = errno;
        if (monitor->handler != NULL) { fault_handler_stop(monitor->handler); }

        free(monitor->regions);
        promo_policy_destroy(&monitor->policy);
        free(monitor);

        errno = saved_errno;
        return -1;
    }
}

static int finish(monitor_t *monitor, int release) {
    if (monitor == NULL) { return 0; }

    int saved_errno = 0;

    for (size_t i = 0; i < monitor->count; i++) {
        void *addr = (void *)(uintptr_t)monitor->regions[i].base;
        int result = release ? fault_handler_release(monitor->handler, addr, PROMO_REGION_SIZE)
                             : fault_handler_unregister(monitor->handler, addr, PROMO_REGION_SIZE);
        if (result != 0 && saved_errno == 0) { saved_errno = errno; }
    }

    size_t faults = fault_handler_count(monitor->handler);
    if (fault_handler_stop(monitor->handler) != 0 && saved_errno == 0) {saved_errno = errno; }

    promo_stats stats = promo_policy_stats(&monitor->policy);
    fprintf(stderr,
            "Policy: faults=%zu, decisions=%" PRIu64
            ", promoted=%" PRIu64 ", giveups=%" PRIu64
            ", collapse_ms=%.3f\n",
            faults, stats.promote_decisions, stats.collapse_ok,
            stats.giveups, stats.collapse_ns_total / 1000000.0);

    promo_policy_destroy(&monitor->policy);
    free(monitor->regions);
    free(monitor);

    if (saved_errno != 0) {
        errno = saved_errno;
        return -1;
    }

    return 0;
}

int monitor_stop(monitor_t *monitor) { return finish(monitor, 0); }

int monitor_release(monitor_t *monitor) { return finish(monitor, 1); }
