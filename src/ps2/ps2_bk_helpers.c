/* PS2 port: C reimplementation of the decomp's handwritten N64 asm helpers
 * (asm/core1/bkmemops64.s, asm/core1/bkgetsr.s). Same semantics:
 *  - bkmemcpy64/bkmemset64 operate on 8-byte units
 *  - bkGetSR reads COP0 Status ($12) — on the EE this reads the real SR so
 *    the game's interrupt-enable checks see a sane value.
 */
#ifdef TARGET_PS2
#include <stdint.h>

typedef unsigned int ps2_u128 __attribute__((mode(TI)));

void bkmemcpy64(void *dest, void *src, int size) {
    int n = size & ~7;
    if ((((uintptr_t)dest | (uintptr_t)src) & 15u) == 0 && n >= 64) {
        ps2_u128 *d = (ps2_u128 *)dest;
        const ps2_u128 *s = (const ps2_u128 *)src;
        while (n >= 64) {
            ps2_u128 q0 = s[0], q1 = s[1], q2 = s[2], q3 = s[3];
            d[0] = q0; d[1] = q1; d[2] = q2; d[3] = q3;
            d += 4; s += 4; n -= 64;
        }
        dest = d; src = (void *)s;
    }
    unsigned long long *d = (unsigned long long *) dest;
    const unsigned long long *s = (const unsigned long long *) src;
    for (int i = 0; i < n / 8; i++) {
        d[i] = s[i];
    }
}

void bkmemset64(void *dest, long long value, int size) {
    int n = size & ~7;
    if (((uintptr_t)dest & 15u) == 0 && n >= 64) {
        ps2_u128 *d = (ps2_u128 *)dest;
        union { unsigned long long u64[2]; ps2_u128 u128; } u;
        u.u64[0] = (unsigned long long)value;
        u.u64[1] = (unsigned long long)value;
        ps2_u128 q = u.u128;
        while (n >= 64) {
            d[0] = q; d[1] = q; d[2] = q; d[3] = q;
            d += 4; n -= 64;
        }
        dest = d;
    }
    unsigned long long *d = (unsigned long long *) dest;
    for (int i = 0; i < n / 8; i++) {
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
