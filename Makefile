CC = gcc

CPPFLAGS = -Iinclude -D_GNU_SOURCE
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -pthread

DEBUG_FLAGS = -O0 -g3
RELEASE_FLAGS = -O2 -g

LINUX_SRC ?=

# Sanitizer builds
ASAN_FLAGS = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
TSAN_FLAGS = -O1 -g -fsanitize=thread

.PHONY: all check test test-asan test-tsan test-all check-kernel clean

all: check

check:
	@printf '#include "arena.h"\n#include "benchmark.h"\n#include "policy.h"\nint main(void) { return 0; }\n' | $(CC) $(CPPFLAGS) $(CFLAGS) -x c -fsyntax-only -
	@echo "Shared headers compile sucessfully."


TEST_SRCS = $(wildcard tests/test_*.c)
TEST_NAMES = $(patsubst tests/%.c,%,$(TEST_SRCS))
TEST_BINS = $(patsubst tests/%.c,bin/%,$(TEST_SRCS))
ASAN_BINS = $(addprefix bin/asan/,$(TEST_NAMES))
TSAN_BINS = $(addprefix bin/tsan/,$(TEST_NAMES))

COMMON_SRCS = $(wildcard src/common/*.c)
POLICY_SRCS = $(wildcard src/policy/*.c)
OBSERVER_SRCS = $(wildcard src/observer/*.c)
LIB_SRCS = $(COMMON_SRCS) $(POLICY_SRCS) $(OBSERVER_SRCS)
HEADERS = $(wildcard include/*.h)

bin/sequential: src/benchmarks/sequential.c $(LIB_SRCS) $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(RELEASE_FLAGS) $< $(LIB_SRCS) -o $@

GAPBS_DIR = third_party/gapbs
GAPBS_FLAGS = -std=c++11 -O3 -Wall -fopenmp -pthread -Iinclude

MONITOR_OBJS = $(patsubst %.c,build/%.o,$(LIB_SRCS))

build/%.o: %.c $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(RELEASE_FLAGS) -c $< -o $@

$(GAPBS_DIR)/bfs: $(GAPBS_DIR)/src/bfs.cc $(wildcard $(GAPBS_DIR)/src/*.h) $(MONITOR_OBJS)
	$(CXX) $(GAPBS_FLAGS) $< $(MONITOR_OBJS) -o $@

$(GAPBS_DIR)/pr: $(GAPBS_DIR)/src/pr.cc $(wildcard $(GAPBS_DIR)/src/*.h) $(MONITOR_OBJS)
	$(CXX) $(GAPBS_FLAGS) $< $(MONITOR_OBJS) -o $@

.PHONY: gapbs
gapbs: $(GAPBS_DIR)/bfs $(GAPBS_DIR)/pr


bin/%: tests/%.c $(LIB_SRCS) $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB_SRCS) -o $@
 
bin/asan/%: tests/%.c $(LIB_SRCS) $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ASAN_FLAGS) $< $(LIB_SRCS) -o $@
 
bin/tsan/%: tests/%.c $(LIB_SRCS) $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(TSAN_FLAGS) $< $(LIB_SRCS) -o $@

test: $(TEST_BINS)
	@set -e; for test in $(TEST_BINS); do \
		echo "Running $$test"; \
		./$$test; \
	done

test-asan: $(ASAN_BINS)
	@set -e; for test in $(ASAN_BINS); do \
		echo "Running $$test"; \
		./$$test; \
	done

test-tsan: $(TSAN_BINS)
	@set -e; for test in $(TSAN_BINS); do \
		echo "Running $$test"; \
		TSAN_OPTIONS=halt_on_error=1 ./$$test; \
	done

test-all: test test-asan test-tsan

check-kernel:
	@sh scripts/check_kernel.sh '$(LINUX_SRC)'

clean:
	rm -rf build bin
