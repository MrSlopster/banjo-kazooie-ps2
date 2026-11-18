/* PS2 port: C reimplementation of the decomp's handwritten N64 asm helpers
 * (asm/core1/bkmemops64.s, asm/core1/bkgetsr.s). Same semantics:
 *  - bkmemcpy64/bkmemset64 operate on 8-byte units
 *  - bkGetSR reads COP0 Status ($12) — on the EE this reads the real SR so
 *    the game's interrupt-enable checks see a sane value.
 */
#ifdef TARGET_PS2
#include <stdint.h>

void bkmemcpy64(void *dest, void *src, int size) {
    unsigned long long *d = (unsigned long long *) dest;
    const unsigned long long *s = (const unsigned long long *) src;
    for (int i = 0; i < size / 8; i++) {
        d[i] = s[i];
    }
}

void bkmemset64(void *dest, long long value, int size) {
    if ((unsigned int) dest >= 0x2000000) {
        void *ra = __builtin_return_address(0);
        printf("BKMEMSET64 GUARD: dest=%p size=%d val=%llx caller=%p\n", dest, size, (unsigned long long) value, ra);
    }
    unsigned long long *d = (unsigned long long *) dest;
    for (int i = 0; i < size / 8; i++) {
        d[i] = (unsigned long long) value;
    }
}

unsigned int bkGetSR(void) {
    unsigned int v;
    __asm__ volatile("mfc0 %0, $12" : "=r"(v));
    /* [port] PS2: report N64 pre-NMI-enable bit (SR_IBIT5) set — the R5900's
     * Status register has different bit semantics, and the game's pre-NMI
     * check (code_8C50.c thread5_checkAndExecutePreNMI) spins forever when
     * the bit reads clear. On N64 the OS sets this bit during normal boot. */
    return v | 0x00001000;
}
#endif
