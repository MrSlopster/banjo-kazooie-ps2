/* PS2 shim: AI (audio interface) + libultra system globals.
 * Signatures per lib/ultralib/include/PR/os_ai.h. Output goes through audsrv
 * in Phase 3; Phase 1 records the configured rate and returns a fixed
 * buffer-queue length so the game's pacing math sees a healthy AI.
 */
#ifdef TARGET_PS2
#include <stdio.h>

int osAiSetFrequency(unsigned int freq) {
    printf("ps2ai: osAiSetFrequency(%u)\n", freq);
    return 32000; /* clamped; audsrv config in Phase 3 */
}

void osAiSetNextBuffer(void *buf, unsigned int size) {
    (void) buf; (void) size; /* audsrv ring buffer in Phase 3 */
}

unsigned int osAiGetLength(void) {
    return 0x380; /* half a DMA buffer queued, like a healthy AI */
}

/* libultra system data (os_system.h): */
unsigned int osCicId = 2;      /* retail CIC-NUS-6102 */
unsigned long long osClockRate = 46875000ULL; /* 3/4 of 62.5 MHz */
unsigned int osViClock = 15420375; /* NTSC VI dot clock, matches retail */
#endif
