/* PS2 shim: time functions.
 * NOTE: shim files include ONLY ps2sdk headers and declare os* functions
 * with stdint types. ultralib's u32 (unsigned long) and ps2sdk's u32
 * (unsigned int) conflict in one TU; both are 32-bit on the EE ABI, so
 * register-level signatures match exactly. Game code keeps ultralib
 * prototypes; we keep SDK ones. Never include <ultra64.h> here.
 */
#ifdef TARGET_PS2
#include <kernel.h>
#include <timer.h>

/* N64's counter runs at 46.875 MHz. GetTimerSystemTime() reports
 * microseconds; convert with exact integer math (46.875 = 46875/1000).
 * Units verified against boot pacing in Task 7; adjust the ratio there if
 * the game's timers run fast/slow. */
unsigned long long osGetTime(void) {
    return GetTimerSystemTime() * 46875ULL / 1000ULL;
}

unsigned int osGetCount(void) {
    return (unsigned int) (osGetTime() & 0xFFFFFFFFu);
}

/* No real timer queue yet (Phase 1 scaffolding); real osSetTimer lands with
 * the VI/event work. The game's early boot uses osGetTime only. */
unsigned long long osSetTimer(void *t, unsigned long long countdown,
                              unsigned long long interval, void *mq, void *msg) {
    (void) t; (void) countdown; (void) interval; (void) mq; (void) msg;
    return 0;
}

int osStopTimer(void *t) {
    (void) t;
    return 0;
}
#endif
