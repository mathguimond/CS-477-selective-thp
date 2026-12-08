#include "arena.h"
#include "fault_handler.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>

struct write_args {
	volatile char *address;
	pthread_barrier_t *barrier;
};

static void *write_page(void *argument) {
	struct write_args *args = argument;
	pthread_barrier_wait(args->barrier);
	*args->address = 7;
	return NULL;
}

static void wait_for_count(fault_handler_t *handler, size_t expected) {
	for (int attempt = 0; attempt < 1000; attempt++) {
		if (fault_handler_count(handler) == expected) {
			return;
		}
		usleep(1000);
	}
	assert(fault_handler_count(handler) == expected);
}

static void test_missing_faults(void) {
	arena_t arena;
	fault_handler_t *handler = NULL;
	assert(arena_create(&arena, HUGE_PAGE_SIZE) == 0);
	assert(fault_handler_start(&handler) == 0);
	assert(fault_handler_register(handler, arena.addr, arena.size) == 0);

	volatile char *memory = arena.addr;
	size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
	assert(memory[0] == 0);
	wait_for_count(handler, 1);

	pthread_barrier_t barrier;
	pthread_t first;
	pthread_t second;
	struct write_args first_args = { memory + page_size, &barrier };
	struct write_args second_args = { memory + page_size + 1, &barrier };
	assert(pthread_barrier_init(&barrier, NULL, 3) == 0);
	assert(pthread_create(&first, NULL, write_page, &first_args) == 0);
	assert(pthread_create(&second, NULL, write_page, &second_args) == 0);
	pthread_barrier_wait(&barrier);
	assert(pthread_join(first, NULL) == 0);
	assert(pthread_join(second, NULL) == 0);
	assert(pthread_barrier_destroy(&barrier) == 0);
	assert(memory[page_size] == 7);
	assert(memory[page_size + 1] == 7);
	wait_for_count(handler, 2);

	assert(fault_handler_unregister(handler, arena.addr, arena.size) == 0);
	assert(fault_handler_stop(handler) == 0);
	arena_destroy(&arena);
}

static void test_policy(promo_policy_kind kind) {
	arena_t arena;
	fault_handler_t *handler = NULL;
	promo_policy policy;
	promo_region region;
	promo_config config;
	promo_config_default(&config);
	config.kind = kind;
	config.max_attempts = 1;
	config.min_touched = 2;
	assert(arena_create(&arena, HUGE_PAGE_SIZE) == 0);
	assert(promo_policy_init(&policy, &config) == 0);
	assert(promo_region_init(&region, (uintptr_t)arena.addr) == 0);
	assert(fault_handler_start(&handler) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &region) == 0);
	assert(fault_handler_register(handler, arena.addr, arena.size) == 0);
	volatile char *memory = arena.addr;
	assert(memory[0] == 0);
	wait_for_count(handler, 1);
	if (kind == PROMO_POLICY_THRESHOLD) {
		assert(memory[PROMO_PAGE_SIZE] == 0);
		wait_for_count(handler, 2);
	}
	assert(fault_handler_unregister(handler, arena.addr, arena.size) == 0);
	if (kind != PROMO_POLICY_NEVER) {
		assert(promo_policy_stats(&policy).promote_decisions == 1);
		assert(region.attempts == 1);
		assert(region.state == PROMO_STATE_PROMOTED ||
			region.state == PROMO_STATE_ABANDONED);
	} else {
		assert(promo_policy_stats(&policy).never_decisions == 1);
		assert(region.attempts == 0);
	}
	assert(fault_handler_stop(handler) == 0);
	promo_policy_destroy(&policy);
	arena_destroy(&arena);
}

static void test_two_regions(promo_policy_kind kind) {
	arena_t arena;
	fault_handler_t *handler = NULL;
	promo_policy policy;
	promo_region regions[2];
	promo_config config;
	promo_config_default(&config);
	config.kind = kind;
	config.max_attempts = 1;
	assert(arena_create(&arena, 2 * HUGE_PAGE_SIZE) == 0);
	assert(promo_policy_init(&policy, &config) == 0);
	assert(promo_region_init(&regions[0], (uintptr_t)arena.addr) == 0);
	assert(promo_region_init(&regions[1],
		(uintptr_t)arena.addr + HUGE_PAGE_SIZE) == 0);
	assert(fault_handler_start(&handler) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &regions[0]) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &regions[1]) == 0);
	assert(fault_handler_register(handler, arena.addr, HUGE_PAGE_SIZE) == 0);
	assert(fault_handler_register(handler,
		(char *)arena.addr + HUGE_PAGE_SIZE, HUGE_PAGE_SIZE) == 0);

	volatile char *memory = arena.addr;
	assert(memory[0] == 0);
	assert(memory[HUGE_PAGE_SIZE] == 0);
	wait_for_count(handler, 2);
	assert(fault_handler_unregister(handler, arena.addr, HUGE_PAGE_SIZE) == 0);
	assert(fault_handler_unregister(handler,
		(char *)arena.addr + HUGE_PAGE_SIZE, HUGE_PAGE_SIZE) == 0);
	if (kind == PROMO_POLICY_ALWAYS) {
		assert(promo_policy_stats(&policy).promote_decisions == 2);
		for (size_t i = 0; i < 2; i++) {
			assert(regions[i].attempts == 1);
			assert(regions[i].state == PROMO_STATE_PROMOTED ||
				regions[i].state == PROMO_STATE_ABANDONED);
		}
	} else {
		assert(promo_policy_stats(&policy).never_decisions == 2);
		assert(regions[0].attempts == 0);
		assert(regions[1].attempts == 0);
	}
	assert(fault_handler_stop(handler) == 0);
	promo_policy_destroy(&policy);
	arena_destroy(&arena);
}

static void test_region_isolation(void) {
	arena_t arena;
	fault_handler_t *handler = NULL;
	promo_policy policy;
	promo_region regions[2];
	promo_config config;
	promo_config_default(&config);
	config.kind = PROMO_POLICY_THRESHOLD;
	config.min_touched = 2;
	config.max_attempts = 1;
	assert(arena_create(&arena, 2 * HUGE_PAGE_SIZE) == 0);
	assert(promo_policy_init(&policy, &config) == 0);
	assert(promo_region_init(&regions[0], (uintptr_t)arena.addr) == 0);
	assert(promo_region_init(&regions[1],
		(uintptr_t)arena.addr + HUGE_PAGE_SIZE) == 0);
	assert(fault_handler_start(&handler) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &regions[0]) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &regions[1]) == 0);
	assert(fault_handler_register(handler, arena.addr, HUGE_PAGE_SIZE) == 0);
	assert(fault_handler_register(handler,
		(char *)arena.addr + HUGE_PAGE_SIZE, HUGE_PAGE_SIZE) == 0);

	volatile char *memory = arena.addr;
	assert(memory[0] == 0);
	assert(memory[HUGE_PAGE_SIZE] == 0);
	assert(memory[PROMO_PAGE_SIZE] == 0);
	wait_for_count(handler, 3);
	assert(fault_handler_unregister(handler, arena.addr, HUGE_PAGE_SIZE) == 0);
	assert(regions[0].attempts == 1);
	assert(memory[HUGE_PAGE_SIZE + PROMO_PAGE_SIZE] == 0);
	wait_for_count(handler, 4);
	assert(fault_handler_unregister(handler,
		(char *)arena.addr + HUGE_PAGE_SIZE, HUGE_PAGE_SIZE) == 0);
	assert(regions[1].attempts == 1);
	assert(promo_policy_stats(&policy).promote_decisions == 2);
	assert(fault_handler_stop(handler) == 0);
	promo_policy_destroy(&policy);
	arena_destroy(&arena);
}

static void test_four_concurrent_regions(void) {
	arena_t arena;
	fault_handler_t *handler = NULL;
	promo_policy policy;
	promo_region regions[4];
	promo_config config;
	pthread_t threads[4];
	struct write_args args[4];
	pthread_barrier_t barrier;
	promo_config_default(&config);
	config.kind = PROMO_POLICY_ALWAYS;
	config.max_attempts = 1;
	assert(arena_create(&arena, 4 * HUGE_PAGE_SIZE) == 0);
	assert(promo_policy_init(&policy, &config) == 0);
	assert(fault_handler_start(&handler) == 0);
	for (size_t i = 0; i < 4; i++) {
		char *address = (char *)arena.addr + i * HUGE_PAGE_SIZE;
		assert(promo_region_init(&regions[i], (uintptr_t)address) == 0);
		assert(fault_handler_attach_policy(handler, &policy, &regions[i]) == 0);
	}
	for (size_t i = 0; i < 4; i++) {
		char *address = (char *)arena.addr + i * HUGE_PAGE_SIZE;
		assert(fault_handler_register(handler, address, HUGE_PAGE_SIZE) == 0);
	}
	assert(pthread_barrier_init(&barrier, NULL, 5) == 0);
	for (size_t i = 0; i < 4; i++) {
		args[i] = (struct write_args) {
			.address = (char *)arena.addr + i * HUGE_PAGE_SIZE,
			.barrier = &barrier
		};
		assert(pthread_create(&threads[i], NULL, write_page, &args[i]) == 0);
	}
	pthread_barrier_wait(&barrier);
	for (size_t i = 0; i < 4; i++) {
		assert(pthread_join(threads[i], NULL) == 0);
	}
	assert(pthread_barrier_destroy(&barrier) == 0);
	wait_for_count(handler, 4);
	for (size_t i = 0; i < 4; i++) {
		char *address = (char *)arena.addr + i * HUGE_PAGE_SIZE;
		assert(*(volatile char *)address == 7);
		assert(fault_handler_unregister(handler, address, HUGE_PAGE_SIZE) == 0);
		assert(regions[i].attempts == 1);
	}
	assert(promo_policy_stats(&policy).promote_decisions == 4);
	assert(fault_handler_stop(handler) == 0);
	promo_policy_destroy(&policy);
	arena_destroy(&arena);
}

static void test_attach_order(void) {
	arena_t arena;
	fault_handler_t *handler = NULL;
	promo_policy policy;
	promo_region regions[3];
	promo_config config;
	promo_config_default(&config);
	assert(arena_create(&arena, 3 * HUGE_PAGE_SIZE) == 0);
	assert(promo_policy_init(&policy, &config) == 0);
	for (size_t i = 0; i < 3; i++) {
		assert(promo_region_init(&regions[i],
			(uintptr_t)arena.addr + i * HUGE_PAGE_SIZE) == 0);
	}
	assert(fault_handler_start(&handler) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &regions[0]) == 0);
	// regions must be consecutive: a gap or a repeat is rejected
	assert(fault_handler_attach_policy(handler, &policy, &regions[2]) == -1 && errno == EINVAL);
	assert(fault_handler_attach_policy(handler, &policy, &regions[0]) == -1 && errno == EINVAL);
	assert(fault_handler_attach_policy(handler, &policy, &regions[1]) == 0);
	assert(fault_handler_attach_policy(handler, &policy, &regions[2]) == 0);
	assert(fault_handler_stop(handler) == 0);
	promo_policy_destroy(&policy);
	arena_destroy(&arena);
}

int main(void) {
	test_missing_faults();
	test_policy(PROMO_POLICY_NEVER);
	test_policy(PROMO_POLICY_ALWAYS);
	test_policy(PROMO_POLICY_THRESHOLD);
	test_two_regions(PROMO_POLICY_NEVER);
	test_two_regions(PROMO_POLICY_ALWAYS);
	test_region_isolation();
	test_four_concurrent_regions();
	test_attach_order();
	puts("all fault handler tests passed");
	return 0;
}



