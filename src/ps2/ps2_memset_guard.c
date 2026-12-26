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

typedef unsigned int ps2_u128 __attribute__((mode(TI)));

__attribute__((optimize("O2", "no-tree-loop-distribute-patterns")))
void *memset(void *s, int c, size_t n) {
    uintptr_t start = (uintptr_t) s;
    uintptr_t end = start + n;
    uintptr_t seg = start & 0xF0000000u;
    uintptr_t off = start & 0x0FFFFFFFu;
    int in_ram = ((seg == 0x00000000u || seg == 0x20000000u || seg == 0x30000000u) &&
                  end >= start && (off + n) >= off && (off + n) <= 0x02000000u);
    int in_spr = (start >= 0x70000000u && end >= start && end <= 0x70004000u);
    if ((!in_ram && !in_spr) || n >= 0x80000000u) {
        void *ra2 = __builtin_return_address(1);
        g_blackbox[0] = start;
        g_blackbox[1] = (unsigned int) n;
        g_blackbox[2] = (unsigned int) __builtin_return_address(0);
        g_blackbox[3] = 0xDEADBE01;
        printf("MEMSET FAULT: s=%p n=%d caller=%p caller2=%p\n", s, (int) n,
               __builtin_return_address(0), ra2);
        return s;
    }
    unsigned char b = (unsigned char) c;
    unsigned char *p = (unsigned char *) s;
    if (n >= 64) {
        uint32_t w = (uint32_t)b | ((uint32_t)b << 8) | ((uint32_t)b << 16) | ((uint32_t)b << 24);
        while (((uintptr_t)p & 15u) != 0) {
            *p++ = b;
            n--;
        }
        union { uint32_t u32[4]; ps2_u128 u128; } u;
        u.u32[0] = w; u.u32[1] = w; u.u32[2] = w; u.u32[3] = w;
        ps2_u128 q = u.u128;
        ps2_u128 *pq = (ps2_u128 *)p;
        while (n >= 64) {
            pq[0] = q; pq[1] = q; pq[2] = q; pq[3] = q;
            pq += 4;
            n -= 64;
        }
        p = (unsigned char *)pq;
        while (n >= 4) {
            *(uint32_t *)p = w;
            p += 4;
            n -= 4;
        }
    }
    while (n--) *p++ = b;
    return s;
}

unsigned int ps2_memset_blackbox(unsigned int slot) {
    return (slot < 4) ? g_blackbox[slot] : 0;
}
#endif
