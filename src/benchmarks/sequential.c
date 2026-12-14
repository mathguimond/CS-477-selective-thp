#include "arena.h"
#include "monitor.h"
#include "phase.h"

#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>
#include <stdint.h>

// Hashed cache line per page, so accesses don't all hit the same cache sets
static inline size_t line_offset(size_t region, size_t page) {
	uint32_t key = (uint32_t)(region * (HUGE_PAGE_SIZE / 4096) + page);
	// Multiplicative hash: 2654435761 ~ 2^32/golden ratio spreads consecutive
	// keys evenly; keep the top 6 bits to pick one of the 64 lines in a page
	return (size_t)((key * 2654435761u) >> 26) * 64;
}

static double elapsed_ms(struct timespec from, struct timespec to) {
	return (to.tv_sec - from.tv_sec) * 1000.0 + (to.tv_nsec - from.tv_nsec) / 1000000.0;
}

// this process's huge-page memory, from /proc/self/smaps_rollup
static long anon_huge_kb(void) {
	FILE *file = fopen("/proc/self/smaps_rollup", "r");
	char line[256];
	long kb = -1;
	while (file != NULL && fgets(line, sizeof line, file) != NULL) {
		if (sscanf(line, "AnonHugePages: %ld kB", &kb) == 1) {
			break;
		}
	}
	if (file != NULL) {
		fclose(file);
	}
	return kb;
}

// Wait until huge-page coverage has not changed for a second (at most a
// minute), so the hot phase sees the promoted steady state. Returns the time
// until the last change: how long promotion took after the cold phase.
static double wait_for_promotion(void) {
	struct timespec start, now, changed;
	struct timespec poll = { .tv_sec = 0, .tv_nsec = 50 * 1000 * 1000 };
	clock_gettime(CLOCK_MONOTONIC, &start);
	changed = start;
	long last = anon_huge_kb();
	for (;;) {
		nanosleep(&poll, NULL);
		clock_gettime(CLOCK_MONOTONIC, &now);
		long kb = anon_huge_kb();
		if (kb != last) {
			last = kb;
			changed = now;
		}
		if (elapsed_ms(changed, now) >= 1000 || elapsed_ms(start, now) >= 60000) {
			return elapsed_ms(start, changed);
		}
	}
}

typedef struct {
	volatile char *memory;
	size_t start_region;
	size_t end_region;
	const size_t *touch;	// pages first-touched in each region (cold phase)
	const size_t *hot;	// pages read in each region per hot pass
	size_t reps;
	size_t sum;
	pthread_barrier_t *barrier;
	const size_t *page_order;
} worker_args_t;

void *worker(void *arg) {
	worker_args_t *w = arg;

	pthread_barrier_wait(w->barrier);

	for (size_t region = w->start_region; region < w->end_region; region++) {
		for (size_t p = 0; p < w->touch[region]; p++) {
			w->memory[region*HUGE_PAGE_SIZE + w->page_order[p]*4096 + line_offset(region, w->page_order[p])] = 1;
		}
	}

	pthread_barrier_wait(w->barrier);
	pthread_barrier_wait(w->barrier);

	size_t sum = 0;
	for (size_t r=0; r< w->reps; r++) {
		for (size_t region = w->start_region; region < w->end_region; region++) {
			for (size_t p=0; p < w->hot[region]; p++) {
				sum += w->memory[region*HUGE_PAGE_SIZE + w->page_order[p]*4096 + line_offset(region, w->page_order[p])];
			}
		}
	}

	w->sum = sum;
	pthread_barrier_wait(w->barrier);

	return NULL;
}

int main(int argc, char *argv[]) {
	// Get args
	size_t arena_size = (argc > 1) ? strtoul(argv[1], NULL, 10) : 64;
	size_t reps = (argc > 2) ? strtoul(argv[2], NULL, 10) : 100;
	size_t density = (argc > 3) ? strtoul(argv[3], NULL, 10) : 100;
	size_t nb_thread = (argc > 4) ? strtoul(argv[4], NULL, 10) : 1;
	int random_access = (argc > 5 && strcmp(argv[5], "random") == 0);
	size_t hot_density = (argc > 6) ? strtoul(argv[6], NULL, 10) : density;

	if (arena_size == 0 || arena_size%2 != 0 || reps == 0 || density > 100 || nb_thread == 0 || nb_thread > arena_size/2 || hot_density > density) {
		fprintf(stderr, "Invalid args\n");
		return 1;
	}

	// Allocate memory
	arena_t arena;
	if (arena_create(&arena, arena_size*1024*1024) == -1) {
		perror("arena_create");
		return 1;
	}

	monitor_t *monitor = NULL;

	if (monitor_start(&monitor, arena.addr, arena.size) != 0) {
		perror("monitor_start");
		arena_destroy(&arena);
		return 1;
	}

	size_t nb_region = arena.size / HUGE_PAGE_SIZE;
	// Pages touched and read per region. By default every region gets the
	// same density. A mix "PERIOD:DENSE%:SPARSE%:HOT" (argument 7) makes every
	// PERIOD-th region dense and the others sparse, with HOT = all, dense or
	// sparse choosing which regions the hot phase reads, e.g. 8:100:12.5:dense.
	const size_t pages = HUGE_PAGE_SIZE/4096;
	size_t *region_touch = malloc(nb_region * sizeof *region_touch);
	size_t *region_hot = malloc(nb_region * sizeof *region_hot);
	if (region_touch == NULL || region_hot == NULL) {
		perror("malloc");
		free(region_touch);
		free(region_hot);
		monitor_stop(monitor);
		arena_destroy(&arena);
		return 1;
	}
	const char *mix = (argc > 7 && strcmp(argv[7], "none") != 0) ? argv[7] : NULL;
	if (mix == NULL) {
		for (size_t r = 0; r < nb_region; r++) {
			region_touch[r] = pages * density / 100;
			region_hot[r] = pages * hot_density / 100;
		}
	} else {
		size_t period = 0;
		double dense_pct = -1, sparse_pct = -1;
		char which[16] = "";
		int end = 0;
		// !(x >= 0 && x <= 100) also rejects NaN; a leading '-' would wrap PERIOD
		if (mix[0] == '-' || sscanf(mix, "%zu:%lf:%lf:%15[a-z]%n", &period, &dense_pct, &sparse_pct, which, &end) != 4
		    || mix[end] != '\0' || period == 0 || !(dense_pct >= 0 && dense_pct <= 100) || !(sparse_pct >= 0 && sparse_pct <= 100)
		    || (strcmp(which, "all") != 0 && strcmp(which, "dense") != 0 && strcmp(which, "sparse") != 0)) {
			fprintf(stderr, "Invalid mix '%s', want PERIOD:DENSE%%:SPARSE%%:all|dense|sparse\n", mix);
			free(region_touch);
			free(region_hot);
			monitor_stop(monitor);
			arena_destroy(&arena);
			return 1;
		}
		size_t total_hot = 0;
		for (size_t r = 0; r < nb_region; r++) {
			int dense = (r % period == 0);
			region_touch[r] = (size_t)(pages * (dense ? dense_pct : sparse_pct) / 100 + 0.5);
			int is_hot = strcmp(which, "all") == 0 || (dense == (strcmp(which, "dense") == 0));
			region_hot[r] = is_hot ? region_touch[r] : 0;
			total_hot += region_hot[r];
		}
		if (total_hot == 0) {
			fprintf(stderr, "Mix '%s' leaves nothing for the hot phase to read\n", mix);
			free(region_touch);
			free(region_hot);
			monitor_stop(monitor);
			arena_destroy(&arena);
			return 1;
		}
		if ((nb_region / nb_thread) % period != 0 || nb_region % nb_thread != 0) {
			fprintf(stderr, "Warning: %zu regions over %zu threads is not a multiple of period %zu; "
			        "threads get different numbers of dense regions\n", nb_region, nb_thread, period);
		}
	}

	size_t page_order[HUGE_PAGE_SIZE/4096];
	for (size_t i=0; i<HUGE_PAGE_SIZE/4096; i++) {
		page_order[i] = i;
	}

	if (random_access) {
		srand(42);

		for (size_t i = HUGE_PAGE_SIZE/4096 -1; i>0; i--) {
			size_t j = rand() % (i+1);
			size_t temp = page_order[i];
			page_order[i] = page_order[j];
			page_order[j] = temp;
		}
	}

	pthread_t threads[nb_thread];
	worker_args_t args[nb_thread];
	pthread_barrier_t barrier;

	if (pthread_barrier_init(&barrier, NULL, nb_thread+1) != 0) {
		fprintf(stderr, "Failed to initialize barrier\n");
		monitor_stop(monitor);
		arena_destroy(&arena);
		return 1;
	}

	// Create threads
	for (size_t i=0; i<nb_thread; i++) {
		args[i] = (worker_args_t) {
			.memory = arena.addr,
			.start_region = i * nb_region / nb_thread,
			.end_region = (i+1) * nb_region / nb_thread,
			.touch = region_touch,
			.hot = region_hot,
			.reps = reps,
			.sum = 0,
			.barrier = &barrier,
			.page_order = page_order
		};

		if (pthread_create(&threads[i], NULL, worker, &args[i]) != 0) {
			fprintf(stderr, "Failed to create thread\n");
			exit(1);
		}
	}

	struct timespec cold_start, cold_end, hot_start, hot_end;

	phase_mark("setup");

	// Measure cold time
	clock_gettime(CLOCK_MONOTONIC, &cold_start);
	pthread_barrier_wait(&barrier);
	pthread_barrier_wait(&barrier);
	clock_gettime(CLOCK_MONOTONIC, &cold_end);
	phase_mark("cold");

	const char *wait = getenv("MICRO_WAIT_PROMOTION");
	if (wait != NULL && strcmp(wait, "1") == 0) {
		printf("Promotion time: %.3f ms\n", wait_for_promotion());
		phase_mark("promote");
	}

	// Measure hot time
	clock_gettime(CLOCK_MONOTONIC, &hot_start);
	pthread_barrier_wait(&barrier);
	pthread_barrier_wait(&barrier);
	clock_gettime(CLOCK_MONOTONIC, &hot_end);
	phase_mark("hot");

	size_t sum = 0;
	for (size_t i=0; i<nb_thread; i++) {
		pthread_join(threads[i], NULL);
		sum += args[i].sum;
	}

	double cold = (cold_end.tv_sec - cold_start.tv_sec)*1000.0 + (cold_end.tv_nsec - cold_start.tv_nsec)/1000000.0;
	double hot = (hot_end.tv_sec - hot_start.tv_sec)*1000.0 + (hot_end.tv_nsec - hot_start.tv_nsec)/1000000.0;

	printf("Cold time: %.3f ms\n", cold);
	printf("Hot time / reps: %.3f ms\n", hot/reps);
	printf("Sum: %zu\n", sum);

	pthread_barrier_destroy(&barrier);
	if (monitor_stop(monitor) != 0) {
		perror("monitor_stop");
		arena_destroy(&arena);
		return 1;
	}

	arena_destroy(&arena);
	free(region_touch);
	free(region_hot);

	return 0;
}
