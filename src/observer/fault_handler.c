#include "fault_handler.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

struct fault_range {
	void *address;
	size_t length;
	promo_region *region;
	int active;
	int registered;
	int pending;
	int collapsing;
};

struct fault_handler {
	int uffd;
	int stop_fd;
	pthread_t thread;
	pthread_mutex_t mutex;
	void *zero_page;
	size_t page_size;
	_Atomic size_t count;
	int error;
	int worker_started;
	int worker_stop;
	int registration_started;
	pthread_t worker;
	pthread_cond_t condition;
	promo_policy *policy;
	struct fault_range *ranges;
	size_t range_count;
	size_t range_capacity;
};

static int grow_ranges(fault_handler_t *handler) {
	if (handler->range_count < handler->range_capacity) {
		return 0;
	}
	size_t capacity = handler->range_capacity == 0 ? 2 : handler->range_capacity * 2;
	struct fault_range *ranges = realloc(handler->ranges, capacity * sizeof(*ranges));
	if (ranges == NULL) {
		return -1;
	}
	handler->ranges = ranges;
	handler->range_capacity = capacity;
	return 0;
}

static int unregister_range(fault_handler_t *handler, struct fault_range *range) {
	if (!range->registered) {
		return 0;
	}
	struct uffdio_range request = {
		.start = (uintptr_t)range->address,
		.len = range->length
	};
	int result;
	do {
		result = ioctl(handler->uffd, UFFDIO_UNREGISTER, &request);
	} while (result < 0 && errno == EINTR);
	if (result == 0) {
		range->registered = 0;
	}
	return result;
}

// registered range containing page, or NULL; caller holds the mutex
static struct fault_range *find_range(fault_handler_t *handler, uintptr_t page) {
	if (handler->policy != NULL) {
		// policy ranges are consecutive 2 MiB regions (enforced on attach)
		uintptr_t base = (uintptr_t)handler->ranges[0].address;
		if (page < base) {
			return NULL;
		}
		size_t i = (page - base) / PROMO_REGION_SIZE;
		if (i >= handler->range_count || !handler->ranges[i].registered) {
			return NULL;
		}
		return &handler->ranges[i];
	}
	// without a policy there are only a few ranges of any length
	for (size_t i = 0; i < handler->range_count; i++) {
		struct fault_range *candidate = &handler->ranges[i];
		uintptr_t base = (uintptr_t)candidate->address;
		if (candidate->registered && page >= base && page - base < candidate->length) {
			return candidate;
		}
	}
	return NULL;
}

static void wake_page(fault_handler_t *handler, uintptr_t page) {
	struct uffdio_range request = {
		.start = page,
		.len = handler->page_size
	};
	int result;
	do {
		result = ioctl(handler->uffd, UFFDIO_WAKE, &request);
	} while (result < 0 && errno == EINTR);
}

static void *collapse_worker(void *argument) {
	fault_handler_t *handler = argument;
	pthread_mutex_lock(&handler->mutex);
	while (!handler->worker_stop) {
		struct fault_range *task = NULL;
		uint64_t next_due = UINT64_MAX;
		uint64_t now = promo_now_ns();
		for (size_t i = 0; i < handler->range_count; i++) {
			struct fault_range *range = &handler->ranges[i];
			if (!range->pending) {
				continue;
			}
			if (range->region->state != PROMO_STATE_RETRY_WAIT ||
				range->region->retry_at_ns <= now) {
				task = range;
				break;
			}
			if (range->region->retry_at_ns < next_due) {
				next_due = range->region->retry_at_ns;
			}
		}
		if (task == NULL) {
			if (next_due == UINT64_MAX) {
				// wait for a region that needs a collapse
				pthread_cond_wait(&handler->condition, &handler->mutex);
			} else {
				// use the same clock as the policy retry time
				struct timespec deadline = {
					.tv_sec = (time_t)(next_due / 1000000000ULL),
					.tv_nsec = (long)(next_due % 1000000000ULL)
				};
				pthread_cond_timedwait(&handler->condition, &handler->mutex, &deadline);
			}
			continue;
		}
		task->pending = 0;
		task->collapsing = 1;
		// release the lock while the kernel tries to collapse the region
		pthread_mutex_unlock(&handler->mutex);
		promo_next next = promo_run_collapse(handler->policy, task->region);
		pthread_mutex_lock(&handler->mutex);
		task->collapsing = 0;
		if (next == PROMO_NEXT_RETRY) {
			task->pending = 1;
		} else if (next == PROMO_NEXT_INVALID && handler->error == 0) {
			handler->error = EPROTO;
		}
		pthread_cond_broadcast(&handler->condition);
	}
	pthread_mutex_unlock(&handler->mutex);
	return NULL;
}

static void *handle_faults(void *argument) {
	fault_handler_t *handler = argument;
	// watch for page faults and requests to stop the thread
	struct pollfd fds[2] = {
		{ .fd = handler->uffd, .events = POLLIN },
		{ .fd = handler->stop_fd, .events = POLLIN }
	};

	for (;;) {
		int ready = poll(fds, 2, -1);
		if (ready < 0 && errno == EINTR) {
			continue;
		}
		if (ready < 0) {
			break;
		}
		if (fds[1].revents & POLLIN) {
			return NULL;
		}
		if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			errno = EIO;
			break;
		}
		if (!(fds[0].revents & POLLIN)) {
			continue;
		}

		struct uffd_msg message;
		ssize_t bytes = read(handler->uffd, &message, sizeof(message));
		if (bytes < 0 && (errno == EAGAIN || errno == EINTR)) {
			continue;
		}
		if (bytes != (ssize_t)sizeof(message) || message.event != UFFD_EVENT_PAGEFAULT ||
			(message.arg.pagefault.flags & (UFFD_PAGEFAULT_FLAG_WP | UFFD_PAGEFAULT_FLAG_MINOR))) {
			// this handler supports missing faults only
			errno = EPROTO;
			break;
		}

		uintptr_t page = message.arg.pagefault.address;
		page -= page % handler->page_size;
		pthread_mutex_lock(&handler->mutex);
		struct fault_range *range = find_range(handler, page);
		if (range == NULL) {
			// an event can remain after unregistering the range. The
			// faulting thread is still asleep on the userfaultfd, so it
			// must be woken; it then retries without uffd and faults
			// normally. Dropping the event silently hangs that thread.
			pthread_mutex_unlock(&handler->mutex);
			wake_page(handler, page);
			continue;
		}
		uintptr_t base = (uintptr_t)range->address;

		// copy a real page so a later huge page can use it
		struct uffdio_copy copy = {
			.dst = page,
			.src = (uintptr_t)handler->zero_page,
			.len = handler->page_size
		};
		int result;
		do {
			result = ioctl(handler->uffd, UFFDIO_COPY, &copy);
		} while (result < 0 && errno == EINTR);
		int failure = errno;
		if (result == 0) {
			atomic_fetch_add(&handler->count, 1);
			if (range->region != NULL) {
				// report the first touch after the missing page has backing memory
				unsigned page_index = (unsigned)((page - base) / handler->page_size);
				promo_decision decision = promo_policy_touch(handler->policy,
					range->region, page_index, promo_now_ns());
				if (decision == PROMO_NOW || decision == PROMO_NEVER) {
					// stop fault tracking before the worker tries to collapse the region
					if (unregister_range(handler, range) < 0) {
						result = -1;
						failure = errno;
					} else {
						if (decision == PROMO_NOW) {
							range->pending = 1;
							pthread_cond_signal(&handler->condition);
						}
					}
				}
			}
		}
		pthread_mutex_unlock(&handler->mutex);
		if (result < 0 && failure == EEXIST) {
			// the page is already mapped but UFFDIO_COPY did not wake the waiter
			wake_page(handler, page);
		}
		if (result < 0 && failure != EEXIST) {
			errno = failure;
			break;
		}
	}

	int failure = errno;
	pthread_mutex_lock(&handler->mutex);
	handler->error = failure == 0 ? EIO : failure;
	// remove all ranges so a failed handler does not leave threads blocked
	for (size_t i = 0; i < handler->range_count; i++) {
		if (unregister_range(handler, &handler->ranges[i]) < 0) {
			// closing the descriptor releases blocked faulting threads
			close(handler->uffd);
			handler->uffd = -1;
			break;
		}
	}
	for (size_t i = 0; i < handler->range_count; i++) {
		handler->ranges[i].registered = 0;
	}
	pthread_mutex_unlock(&handler->mutex);
	return NULL;
}

// Pin a helper thread to the CPUs listed in SELECTIVE_THP_CPUS (e.g. "10-11"),
// so it does not inherit the pinning of the benchmark thread that created it
// and compete with it. Unset keeps the inherited affinity.
static void place_thread(pthread_t thread) {
	const char *list = getenv("SELECTIVE_THP_CPUS");
	if (list == NULL || *list == '\0') {
		return;
	}
	cpu_set_t set;
	CPU_ZERO(&set);
	for (const char *p = list; *p != '\0'; ) {
		char *end;
		long first = strtol(p, &end, 10);
		if (end == p || first < 0) {
			break;
		}
		long last = first;
		if (*end == '-') {
			const char *q = end + 1;
			last = strtol(q, &end, 10);
			if (end == q) {
				break;
			}
		}
		for (long cpu = first; cpu <= last && cpu < CPU_SETSIZE; cpu++) {
			CPU_SET((int)cpu, &set);
		}
		if (*end != ',') {
			break;
		}
		p = end + 1;
	}
	int error = CPU_COUNT(&set) > 0 ? pthread_setaffinity_np(thread, sizeof set, &set) : EINVAL;
	if (error != 0) {
		fprintf(stderr, "fault_handler: cannot pin to SELECTIVE_THP_CPUS=%s\n", list);
	}
}

int fault_handler_start(fault_handler_t **output) {
	if (output == NULL || *output != NULL) {
		errno = EINVAL;
		return -1;
	}
	fault_handler_t *handler = calloc(1, sizeof(*handler));
	if (handler == NULL) {
		return -1;
	}
	handler->uffd = -1;
	handler->stop_fd = -1;
	long page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0) {
		errno = ENOTSUP;
		goto fail;
	}
	handler->page_size = (size_t)page_size;
	handler->zero_page = calloc(1, handler->page_size);
	if (handler->zero_page == NULL) {
		goto fail;
	}
	int error = pthread_mutex_init(&handler->mutex, NULL);
	if (error != 0) {
		errno = error;
		goto fail;
	}
	handler->uffd = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
	if (handler->uffd < 0) {
		goto fail_mutex;
	}
	struct uffdio_api api = { .api = UFFD_API };
	if (ioctl(handler->uffd, UFFDIO_API, &api) < 0) {
		goto fail_mutex;
	}
	if (!(api.ioctls & (1ULL << _UFFDIO_REGISTER))) {
		errno = ENOTSUP;
		goto fail_mutex;
	}
	handler->stop_fd = eventfd(0, EFD_CLOEXEC);
	if (handler->stop_fd < 0) {
		goto fail_mutex;
	}
	error = pthread_create(&handler->thread, NULL, handle_faults, handler);
	if (error != 0) {
		errno = error;
		goto fail_mutex;
	}
	place_thread(handler->thread);
	*output = handler;
	return 0;

fail_mutex:
	{
		int failure = errno;
		if (handler->stop_fd >= 0) {
			close(handler->stop_fd);
		}
		if (handler->uffd >= 0) {
			close(handler->uffd);
		}
		pthread_mutex_destroy(&handler->mutex);
		errno = failure;
	}
fail:
	{
		int failure = errno;
		free(handler->zero_page);
		free(handler);
		errno = failure;
		return -1;
	}
}

int fault_handler_attach_policy(fault_handler_t *handler, promo_policy *policy,
	promo_region *region) {
	if (handler == NULL || policy == NULL || region == NULL) {
		errno = EINVAL;
		return -1;
	}
	pthread_mutex_lock(&handler->mutex);
	if (handler->registration_started || handler->error) {
		pthread_mutex_unlock(&handler->mutex);
		errno = EBUSY;
		return -1;
	}
	if (handler->worker_started && handler->policy != policy) {
		pthread_mutex_unlock(&handler->mutex);
		errno = EINVAL;
		return -1;
	}
	// regions must be attached in order, each the 2 MiB block after the last,
	// so a fault address maps to its region by index
	if (handler->range_count > 0 && region->base != (uintptr_t)handler->ranges[0].address +
		handler->range_count * PROMO_REGION_SIZE) {
		pthread_mutex_unlock(&handler->mutex);
		errno = EINVAL;
		return -1;
	}
	if (grow_ranges(handler) < 0) {
		pthread_mutex_unlock(&handler->mutex);
		return -1;
	}
	if (handler->worker_started) {
		// keep one record for each 2 mib region
		handler->ranges[handler->range_count++] = (struct fault_range) {
			.address = (void *)(uintptr_t)region->base,
			.length = PROMO_REGION_SIZE,
			.region = region
		};
		pthread_mutex_unlock(&handler->mutex);
		return 0;
	}
	pthread_condattr_t attributes;
	int error = pthread_condattr_init(&attributes);
	int attributes_ready = error == 0;
	if (error == 0) {
		// the policy uses a monotonic time for retry deadlines
		error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	}
	if (error == 0) {
		error = pthread_cond_init(&handler->condition, &attributes);
	}
	if (attributes_ready) {
		pthread_condattr_destroy(&attributes);
	}
	if (error != 0) {
		pthread_mutex_unlock(&handler->mutex);
		errno = error;
		return -1;
	}
	handler->policy = policy;
	error = pthread_create(&handler->worker, NULL, collapse_worker, handler);
	if (error != 0) {
		handler->policy = NULL;
		pthread_cond_destroy(&handler->condition);
		pthread_mutex_unlock(&handler->mutex);
		errno = error;
		return -1;
	}
	place_thread(handler->worker);
	handler->worker_started = 1;
	handler->ranges[handler->range_count++] = (struct fault_range) {
		.address = (void *)(uintptr_t)region->base,
		.length = PROMO_REGION_SIZE,
		.region = region
	};
	pthread_mutex_unlock(&handler->mutex);
	return 0;
}

int fault_handler_register(fault_handler_t *handler, void *address, size_t length) {
	if (handler == NULL || address == NULL || length == 0 ||
		(uintptr_t)address % handler->page_size || length % handler->page_size) {
		errno = EINVAL;
		return -1;
	}
	pthread_mutex_lock(&handler->mutex);
	if (handler->error != 0) {
		int failure = handler->error;
		pthread_mutex_unlock(&handler->mutex);
		errno = failure;
		return -1;
	}
	struct fault_range *range = NULL;
	if (handler->policy != NULL) {
		if (length != PROMO_REGION_SIZE || handler->page_size != PROMO_PAGE_SIZE) {
			pthread_mutex_unlock(&handler->mutex);
			errno = EINVAL;
			return -1;
		}
		for (size_t i = 0; i < handler->range_count; i++) {
			if (handler->ranges[i].address == address) {
				range = &handler->ranges[i];
				break;
			}
		}
		if (range == NULL || range->active ||
			range->region->state != PROMO_STATE_TRACKING) {
			pthread_mutex_unlock(&handler->mutex);
			errno = EINVAL;
			return -1;
		}
	} else if (grow_ranges(handler) < 0) {
		pthread_mutex_unlock(&handler->mutex);
		return -1;
	}
	struct uffdio_register registration = {
		.range = { .start = (uintptr_t)address, .len = length },
		.mode = UFFDIO_REGISTER_MODE_MISSING
	};
	if (ioctl(handler->uffd, UFFDIO_REGISTER, &registration) < 0) {
		int failure = errno;
		pthread_mutex_unlock(&handler->mutex);
		errno = failure;
		return -1;
	}
	if (range == NULL) {
		// keep the address of a range without a policy
		range = &handler->ranges[handler->range_count++];
		*range = (struct fault_range) { .address = address, .length = length };
	}
	range->registered = 1;
	range->active = 1;
	handler->registration_started = 1;
	pthread_mutex_unlock(&handler->mutex);
	return 0;
}

static int unregister_or_release(fault_handler_t *handler, void *address, size_t length,
	int drop_queued) {
	if (handler == NULL) {
		errno = EINVAL;
		return -1;
	}
	pthread_mutex_lock(&handler->mutex);
	struct fault_range *range = NULL;
	for (size_t i = 0; i < handler->range_count; i++) {
		if (handler->ranges[i].active && handler->ranges[i].address == address &&
			handler->ranges[i].length == length) {
			range = &handler->ranges[i];
			break;
		}
	}
	if (range == NULL) {
		pthread_mutex_unlock(&handler->mutex);
		errno = EINVAL;
		return -1;
	}
	int result = unregister_range(handler, range);
	int failure = errno;
	if (result == 0) {
		// keep the region mapped until its collapse work is complete; a release
		// only waits for a running collapse, since a queued one could otherwise
		// hit whatever is mapped at this address after the free
		while (range->collapsing || (!drop_queued && range->pending)) {
			pthread_cond_wait(&handler->condition, &handler->mutex);
		}
		range->pending = 0;
		range->active = 0;
	}
	pthread_mutex_unlock(&handler->mutex);
	if (result < 0) {
		errno = failure;
		return -1;
	}
	return 0;
}

int fault_handler_unregister(fault_handler_t *handler, void *address, size_t length) {
	return unregister_or_release(handler, address, length, 0);
}

int fault_handler_release(fault_handler_t *handler, void *address, size_t length) {
	return unregister_or_release(handler, address, length, 1);
}

size_t fault_handler_count(fault_handler_t *handler) {
	return atomic_load(&handler->count);
}

int fault_handler_stop(fault_handler_t *handler) {
	if (handler == NULL) {
		errno = EINVAL;
		return -1;
	}
	uint64_t stop = 1;
	ssize_t written;
	do {
		written = write(handler->stop_fd, &stop, sizeof(stop));
	} while (written < 0 && errno == EINTR);
	if (written != (ssize_t)sizeof(stop)) {
		return -1;
	}
	pthread_join(handler->thread, NULL);
	int failure = 0;
	for (size_t i = 0; i < handler->range_count; i++) {
		if (handler->ranges[i].active &&
			fault_handler_unregister(handler, handler->ranges[i].address,
				handler->ranges[i].length) < 0 && failure == 0) {
			failure = errno;
		}
	}
	if (handler->worker_started) {
		pthread_mutex_lock(&handler->mutex);
		handler->worker_stop = 1;
		pthread_cond_signal(&handler->condition);
		pthread_mutex_unlock(&handler->mutex);
		pthread_join(handler->worker, NULL);
		pthread_cond_destroy(&handler->condition);
	}
	if (failure == 0) {
		failure = handler->error;
	}
	close(handler->stop_fd);
	if (handler->uffd >= 0) {
		close(handler->uffd);
	}
	pthread_mutex_destroy(&handler->mutex);
	free(handler->zero_page);
	free(handler->ranges);
	free(handler);
	if (failure != 0) {
		errno = failure;
		return -1;
	}
	return 0;
}


