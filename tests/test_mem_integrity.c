#include "arena.h"
#include "monitor.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
        setenv("SELECTIVE_THP_POLICY", "kind=threshold,density=25%", 1);

        arena_t arena;
        monitor_t *monitor = NULL;
        assert(arena_create(&arena, 2*HUGE_PAGE_SIZE) == 0);
        assert(monitor_start(&monitor, arena.addr, arena.size) == 0);

        volatile unsigned char *memory = arena.addr;

        for (size_t i=0; i<1024; i++) {
                if (i%512 < 128) {
                        memory[i*4096] = i % 251+1;
                        memory[i*4096 + 4095] = (i*3) % 251 + 1;
                }
        }

        assert(monitor_stop(monitor) == 0);

        for (size_t i=0; i<1024; i++) {
                unsigned char first = i % 512 < 128 ? i % 251 + 1 : 0;
                unsigned char last = i % 512 < 128 ? (i*3) % 251 + 1 : 0;
                assert(memory[i*4096] == first);
                assert(memory[i*4096 + 4095] == last);
        }

        arena_destroy(&arena);
        puts("Memory integrity test passed");
        return 0;
}
