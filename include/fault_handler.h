#ifndef FAULT_HANDLER_H
#define FAULT_HANDLER_H

#include <stddef.h>

#include "policy.h"

typedef struct fault_handler fault_handler_t;

int fault_handler_start(fault_handler_t **handler);

// attach each policy region before registration, in address order: each
// region must be the 2 MiB block right after the previous one (EINVAL otherwise)
int fault_handler_attach_policy(fault_handler_t *handler, promo_policy *policy,
	promo_region *region);

// register each untouched page aligned range before the first access
int fault_handler_register(fault_handler_t *handler, void *address, size_t length);

// stop benchmark access before unregistering or freeing memory

int fault_handler_unregister(fault_handler_t *handler, void *address, size_t length);

// like unregister, for memory that is about to be freed: a queued collapse is
// dropped instead of awaited (only one already running is waited for)
int fault_handler_release(fault_handler_t *handler, void *address, size_t length);

size_t fault_handler_count(fault_handler_t *handler);

int fault_handler_stop(fault_handler_t *handler);

#endif







