/* TEMPORARY (Task 7 only): PS2-side core1_main stand-in. The real decomp
 * core1_main (src/core1/code_0.c) takes over in Task 11 when the full game
 * compiles; DELETE this file then. */
#ifdef TARGET_PS2
#include <stdio.h>

void core1_main(void *arg) {
    (void) arg;
    printf("[port] core1_main reached (temporary stub; core1 compiles in Task 11)\n");
    for (;;) {
        /* idle: Phase-1 boot gate ends here */
        // volatile loop
        for (volatile int i = 0; i < 1000000; i++) {}
    }
}
#endif
