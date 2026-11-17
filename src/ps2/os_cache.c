/* PS2 shim: cache ops, address translation, DP status, printf.
 * Shim files include ONLY ps2sdk headers (see os_time.c note).
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* EE cache is managed by the compiler/SDK for CPU-written data; PI DMA copies
 * run synchronously on the CPU (os_pi.c), so cache ops are no-ops here. */
void osWritebackDCache(const void *addr, int nbytes) { (void) addr; (void) nbytes; }
void osWritebackDCacheAll(void) {}
void osInvalDCache(void *addr, int nbytes) { (void) addr; (void) nbytes; }
void osInvalICache(void *addr, int nbytes) { (void) addr; (void) nbytes; }

/* EE is flat; no segmented virtual addresses to translate. */
unsigned int osVirtualToPhysical(const void *addr) { return (unsigned int) (uintptr_t) addr; }

/* Interrupt-mask shim: nothing to mask on the EE at this level. */
int osSetIntMask(int mask) { (void) mask; return 0; }

/* DP status: the renderer consumes display lists directly, so RDP state
 * registers do not exist. The decomp polls DPC_STATUS_FREEZE to pace task
 * submission — report not-frozen (0) so the normal path runs. */
unsigned int osDpGetStatus(void) { return 0; }
void osDpSetStatus(unsigned int status) { (void) status; }

void osSyncPrintf(const char *fmt, ...);
void osSyncPrintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}
#endif
