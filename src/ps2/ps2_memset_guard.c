/* PS2 port: memset clamp (kept from Task-11 triage — protective, not debug).
 *
 * The decomp computes a few clear sizes from N64 linker symbols that our port
 * does not model yet (e.g. overlay bss spans). Until each site is [port]-ed,
 * a negative/huge size here would fault. This override skips stores whose
 * range would leave mapped RAM and records the caller; the retrace thread
 * prints the last offender (rate-limited to 2). */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

static unsigned int g_blackbox[4];
int g_blackbox_printed;

__attribute__((optimize("O0")))
void *memset(void *s, int c, size_t n) {
    uintptr_t start = (uintptr_t) s;
    uintptr_t end = start + n;
    if (end < start || end > 0x2000000 || n >= 0x80000000) {
        void *ra2 = __builtin_return_address(1);
        g_blackbox[0] = start;
        g_blackbox[1] = (unsigned int) n;
        g_blackbox[2] = (unsigned int) __builtin_return_address(0);
        g_blackbox[3] = 0xDEADBE01;
        printf("MEMSET FAULT: s=%p n=%d caller=%p caller2=%p\n", s, (int) n,
               __builtin_return_address(0), ra2);
        n = 0;
    }
    unsigned char *p = (unsigned char *) s;
    volatile unsigned char *vp = (volatile unsigned char *) s;
    while (n--) *vp++ = (unsigned char) c;
    return s;
}

unsigned int ps2_memset_blackbox(unsigned int slot) {
    return (slot < 4) ? g_blackbox[slot] : 0;
}
#endif
