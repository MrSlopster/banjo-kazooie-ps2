/* PS2 port: C reimplementation of asm/core1/code_1E820.s — the CRC PRNG
 * transform used by glcrc_calcChecksum (func_8025C29C) plus its siblings.
 * Transcribed instruction-by-instruction from the spimdisasm output so the
 * bit arithmetic matches the retail code exactly. */
#ifdef TARGET_PS2
#include <stdint.h>

/* func_8025C240: advance the global seed D_80276E70 */
void func_8025C240(void);
void func_8025C288(long long a0);

extern unsigned long long D_80276E70;

void func_8025C240(void) {
    unsigned long long a0 = D_80276E70;
    unsigned long long a2 = ((a0 << 63) >> 31);   /* dsll32 31, dsrl 31 */
    unsigned long long a1 = ((a0 << 31) >> 32);   /* dsll 31, dsrl32 0 */
    unsigned long long a0b = (a0 << 44) >> 32;    /* dsll32 12, dsrl32 0 */
    a2 |= a1;
    a2 ^= a0b;
    a0 = ((a2 >> 20) & 0xFFF) ^ a2;
    D_80276E70 = a0;
}

void func_8025C288(long long a0) {
    D_80276E70 = (unsigned long long) (a0 + 1);
}

/* func_8025C29C(seed*) — the glcrc transform */
int func_8025C29C(unsigned long long *seed) {
    unsigned long long a3 = *seed;
    unsigned long long a2 = ((a3 << 63) >> 31);
    unsigned long long a1 = ((a3 << 31) >> 32);
    unsigned long long a3b = (a3 << 44) >> 32;
    a2 |= a1;
    a2 ^= a3b;
    a3 = ((a2 >> 20) & 0xFFF) ^ a2;
    *seed = a3;
    return (int) (unsigned int) a3;
}
#endif
