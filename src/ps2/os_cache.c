/* PS2 shim: cache ops, address translation, DP status, printf.
 * Shim files include ONLY ps2sdk headers (see os_time.c note).
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel.h>

/* EE cache is managed by the compiler/SDK for CPU-written data; PI DMA copies
 * run synchronously on the CPU (os_pi.c), so cache ops are no-ops here. */
void osWritebackDCache(const void *addr, int nbytes) { (void) addr; (void) nbytes; }
void osWritebackDCacheAll(void) {}
void osInvalDCache(void *addr, int nbytes) { (void) addr; (void) nbytes; }
void osInvalICache(void *addr, int nbytes) { (void) addr; (void) nbytes; }

/* EE is flat; no segmented virtual addresses to translate. */
/* [port] PS2: the game keeps its pointers in the N64 K0 window
 * (0x80xxxxxx), because on N64 CPU pointers are K0 virtual and the physical
 * address is what the RSP/RDP/DMA see. EE RAM here is physical
 * 0x00xxxxxx..0x01xxxxxx, so strip the KSEG alias instead of passing the
 * pointer through unchanged — a leftover 0x80xxxxxx in a display list is
 * exactly what the segment resolver (gfx_pc.c seg_addr) must not see. */
unsigned int osVirtualToPhysical(const void *addr) {
    uintptr_t a = (uintptr_t) addr;
    if (a >= 0xA0000000u && a < 0xC0000000u) return (unsigned int) (a - 0xA0000000u); /* KSEG1 */
    if (a >= 0x80000000u && a < 0xA0000000u) return (unsigned int) (a - 0x80000000u); /* KSEG0 */
    if (a >= 0x20000000u && a < 0x40000000u) return (unsigned int) (a - 0x20000000u); /* uncached */
    return (unsigned int) a;
}

/* Interrupt-mask shim: audio code (alEvtqPostEvent, alEvtqNextEvent,
 * sChanTempoStates, n_alSynAddPlayer) uses osSetIntMask(OS_IM_NONE) /
 * osSetIntMask(old) as a short critical section between the game thread and
 * the audio thread. On PS2 EE, DIntr()/EIntr() prevents preemptive thread
 * switching across those linked-list mutations; nesting is preserved by
 * returning OS_IM_ALL (0x003fff01) if interrupts were enabled, or OS_IM_NONE
 * (1) if already disabled. */
int osSetIntMask(int mask) {
    if (mask == 1 /* OS_IM_NONE */) {
        return DIntr() ? 0x003fff01 : 1;
    } else {
        int prev = DIntr() ? 0x003fff01 : 1;
        EIntr();
        return prev;
    }
}

/* DP status: the renderer consumes display lists directly, so RDP state
 * registers do not exist. The decomp polls DPC_STATUS_FREEZE to pace task
 * submission — report not-frozen (0) so the normal path runs. */
unsigned int osDpGetStatus(void) { return 0; }
void osDpSetStatus(unsigned int status) { (void) status; }

void osSyncPrintf(const char *fmt, ...);
void osSyncPrintf(const char *fmt, ...) {
#if PS2_TRACE
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
#else
    (void) fmt;
#endif
}
#endif
