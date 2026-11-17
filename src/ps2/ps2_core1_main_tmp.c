/* TEMPORARY (Tasks 7-10 only): PS2-side core1_main stand-in. The real decomp
 * core1_main (src/core1/code_0.c) takes over in Task 11 when the full game
 * compiles; DELETE this file then. */
#ifdef TARGET_PS2
#include <stdio.h>
#include <kernel.h>

void osViSwapBuffer(void *buf);
unsigned long long osGetTime(void);

void core1_main(void *arg) {
    (void) arg;
    printf("[port] core1_main reached (temporary stub; core1 compiles in Task 11)\n");
    int frames = 0;
    for (;;) {
        osViSwapBuffer(NULL); /* solid frames via gsKit — proves the VI path */
        for (volatile int i = 0; i < 200000; i++) {}
        if (++frames == 120) {
            printf("[port] stub heartbeat: 120 swaps, osGetTime=%llu\n", osGetTime());
            frames = 0;
        }
    }
}
#endif
