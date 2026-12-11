#include "phase.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/perf_event.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define MAX_CPUS 256

// raw Skylake / Cascade Lake encoding: event | umask << 8 | cmask << 24
#define RAW(event, umask, cmask) ((uint64_t)(event) | (uint64_t)(umask) << 8 | (uint64_t)(cmask) << 24)

static const struct {
	const char *name;
	uint32_t type;
	uint64_t config;
} events[] = {
	{ "cycles", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES },
	// cycles with a page walk in progress (dtlb_{load,store}_misses.walk_active)
	{ "load_walk_cycles", PERF_TYPE_RAW, RAW(0x08, 0x10, 1) },
	{ "store_walk_cycles", PERF_TYPE_RAW, RAW(0x49, 0x10, 1) },
	// completed load walks, split by the page size they found
	{ "load_walks_4k", PERF_TYPE_RAW, RAW(0x08, 0x02, 0) },
	{ "load_walks_2m", PERF_TYPE_RAW, RAW(0x08, 0x04, 0) },
};
#define EVENT_COUNT (sizeof(events) / sizeof(events[0]))

static const char *const vmstat_keys[] = {
	"thp_fault_alloc", "thp_fault_fallback", "thp_collapse_alloc",
	"thp_collapse_alloc_failed", "thp_split_pmd",
};
#define VMSTAT_COUNT (sizeof(vmstat_keys) / sizeof(vmstat_keys[0]))

struct sample {
	uint64_t ns;
	uint64_t value[EVENT_COUNT];
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int initialized;
static int log_fd = -1;
static int counting;
static int multiplexed;
static int cpu_count;
static int leaders[MAX_CPUS];
static int opened[MAX_CPUS][EVENT_COUNT];
static int available[EVENT_COUNT];

static uint64_t now_ns(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int perf_open(size_t event, int cpu, int group) {
	struct perf_event_attr attr;
	memset(&attr, 0, sizeof attr);
	attr.size = sizeof attr;
	attr.type = events[event].type;
	attr.config = events[event].config;
	attr.read_format = PERF_FORMAT_GROUP | PERF_FORMAT_TOTAL_TIME_ENABLED |
		PERF_FORMAT_TOTAL_TIME_RUNNING;
	// a pinned group never shares counters: it counts all the time or errors
	attr.pinned = group < 0;
	// pid -1 + cpu: everything on that CPU, including kernel threads
	return (int)syscall(SYS_perf_event_open, &attr, -1, cpu, group, 0);
}

static void close_counters(void) {
	for (int cpu = 0; cpu < cpu_count; cpu++) {
		for (size_t e = 0; e < EVENT_COUNT; e++) {
			if (opened[cpu][e] >= 0) {
				close(opened[cpu][e]);
			}
		}
	}
	counting = 0;
}

// CPUs to count on: PHASE_CPUS (e.g. "0-9"), or all of them
static void parse_cpus(int *wanted, int count) {
	const char *list = getenv("PHASE_CPUS");
	for (int cpu = 0; cpu < count; cpu++) {
		wanted[cpu] = list == NULL || *list == '\0';
	}
	for (const char *p = list; p != NULL && *p != '\0'; ) {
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
		for (long cpu = first; cpu <= last && cpu < count; cpu++) {
			wanted[cpu] = 1;
		}
		if (*end != ',') {
			break;
		}
		p = end + 1;
	}
}

// one counter group per CPU, made of the events this CPU model supports
static void open_counters(void) {
	long online = sysconf(_SC_NPROCESSORS_ONLN);
	cpu_count = online > MAX_CPUS ? MAX_CPUS : (int)online;
	int wanted[MAX_CPUS];
	parse_cpus(wanted, cpu_count);
	for (int cpu = 0; cpu < cpu_count; cpu++) {
		leaders[cpu] = -1;
		for (size_t e = 0; e < EVENT_COUNT; e++) {
			opened[cpu][e] = -1;
		}
	}
	int first_error = 0;
	for (size_t e = 0; e < EVENT_COUNT; e++) {
		int fd = perf_open(e, 0, -1);
		available[e] = fd >= 0;
		if (fd >= 0) {
			close(fd);
		} else if (first_error == 0) {
			first_error = errno;
		}
	}
	counting = 1;
	for (int cpu = 0; cpu < cpu_count && counting; cpu++) {
		if (!wanted[cpu]) {
			continue;
		}
		for (size_t e = 0; e < EVENT_COUNT; e++) {
			if (!available[e]) {
				continue;
			}
			int fd = perf_open(e, cpu, leaders[cpu]);
			if (fd < 0) {
				first_error = errno;
				close_counters();
				break;
			}
			opened[cpu][e] = fd;
			if (leaders[cpu] < 0) {
				leaders[cpu] = fd;
			}
		}
		if (counting && leaders[cpu] < 0) {
			close_counters();
		}
	}
	if (!counting || first_error != 0) {
		fprintf(stderr, "phase: %s hardware counters (%s); needs kernel.perf_event_paranoid <= 0\n",
			counting ? "missing some" : "no", strerror(first_error));
	}
}

static void read_counters(struct sample *sample) {
	memset(sample, 0, sizeof *sample);
	sample->ns = now_ns();
	if (!counting) {
		return;
	}
	for (int cpu = 0; cpu < cpu_count; cpu++) {
		struct {
			uint64_t nr, enabled, running, value[EVENT_COUNT];
		} group;
		if (leaders[cpu] < 0 || read(leaders[cpu], &group, sizeof group) < 0) {
			continue;
		}
		if (group.running < group.enabled) {
			multiplexed = 1;
		}
		size_t slot = 0;
		for (size_t e = 0; e < EVENT_COUNT && slot < group.nr; e++) {
			if (available[e]) {
				sample->value[e] += group.value[slot++];
			}
		}
	}
}

static size_t read_file(const char *path, char *buffer, size_t size) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		buffer[0] = '\0';
		return 0;
	}
	size_t used = 0;
	ssize_t got;
	while (used + 1 < size && (got = read(fd, buffer + used, size - 1 - used)) > 0) {
		used += (size_t)got;
	}
	close(fd);
	buffer[used] = '\0';
	return used;
}

// value after "key" at the start of a line, or -1
static long long find_value(const char *text, const char *key) {
	size_t length = strlen(key);
	for (const char *line = text; line != NULL && *line != '\0'; ) {
		if (strncmp(line, key, length) == 0 && (line[length] == ' ' || line[length] == ':')) {
			return strtoll(line + length + 1, NULL, 10);
		}
		line = strchr(line, '\n');
		if (line != NULL) {
			line++;
		}
	}
	return -1;
}

struct line {
	char text[4096];
	size_t used;
};

static void append(struct line *line, const char *format, ...) {
	if (line->used >= sizeof line->text) {
		return;
	}
	va_list args;
	va_start(args, format);
	int written = vsnprintf(line->text + line->used, sizeof line->text - line->used, format, args);
	va_end(args);
	if (written > 0) {
		line->used += (size_t)written;
	}
}

static void append_sample(struct line *line, const char *name, const struct sample *sample) {
	append(line, ",\"%s\":{\"ns\":%" PRIu64, name, sample->ns);
	for (size_t e = 0; e < EVENT_COUNT; e++) {
		if (counting && available[e]) {
			append(line, ",\"%s\":%" PRIu64, events[e].name, sample->value[e]);
		}
	}
	append(line, "}");
}

static void mark_exit(void) {
	phase_mark("exit");
}

static void initialize(void) {
	initialized = 1;
	const char *path = getenv("PHASE_LOG");
	if (path == NULL || *path == '\0') {
		return;
	}
	log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (log_fd < 0) {
		fprintf(stderr, "phase: cannot open %s: %s\n", path, strerror(errno));
		return;
	}
	// counters slow down fault handling in a VM, so timing runs turn them off
	const char *counters = getenv("PHASE_COUNTERS");
	if (counters == NULL || strcmp(counters, "0") != 0) {
		open_counters();
	}
	atexit(mark_exit);
}

void phase_mark(const char *label) {
	pthread_mutex_lock(&lock);
	if (!initialized) {
		initialize();
	}
	if (log_fd < 0) {
		pthread_mutex_unlock(&lock);
		return;
	}
	struct sample enter;
	read_counters(&enter);

	// everything between the two samples is the mark's own cost, excluded from phases
	static char text[16384];
	struct line line = { .used = 0 };
	append(&line, "{\"label\":\"%s\",\"pid\":%d,\"cpus\":%d", label, (int)getpid(), cpu_count);

	read_file("/proc/self/smaps_rollup", text, sizeof text);
	append(&line, ",\"rss_kb\":%lld,\"anon_huge_kb\":%lld",
		find_value(text, "Rss"), find_value(text, "AnonHugePages"));

	struct rusage usage;
	getrusage(RUSAGE_SELF, &usage);
	append(&line, ",\"maxrss_kb\":%ld,\"minflt\":%ld,\"majflt\":%ld,\"utime_us\":%lld,\"stime_us\":%lld",
		usage.ru_maxrss, usage.ru_minflt, usage.ru_majflt,
		(long long)usage.ru_utime.tv_sec * 1000000 + usage.ru_utime.tv_usec,
		(long long)usage.ru_stime.tv_sec * 1000000 + usage.ru_stime.tv_usec);

	read_file("/proc/vmstat", text, sizeof text);
	for (size_t k = 0; k < VMSTAT_COUNT; k++) {
		append(&line, ",\"%s\":%lld", vmstat_keys[k], find_value(text, vmstat_keys[k]));
	}
	read_file("/sys/kernel/mm/transparent_hugepage/khugepaged/pages_collapsed", text, sizeof text);
	append(&line, ",\"khugepaged_collapsed\":%lld", strtoll(text, NULL, 10));
	read_file("/sys/kernel/mm/transparent_hugepage/khugepaged/full_scans", text, sizeof text);
	append(&line, ",\"khugepaged_full_scans\":%lld", strtoll(text, NULL, 10));

	struct sample exit;
	read_counters(&exit);
	append_sample(&line, "enter", &enter);
	append_sample(&line, "exit", &exit);
	append(&line, ",\"multiplexed\":%s}\n", multiplexed ? "true" : "false");

	if (write(log_fd, line.text, line.used) < 0) {
		fprintf(stderr, "phase: write failed: %s\n", strerror(errno));
	}
	pthread_mutex_unlock(&lock);
}

__attribute__((constructor)) static void mark_start(void) {
	phase_mark("start");
}
