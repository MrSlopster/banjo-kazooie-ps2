#include <stddef.h>
#include <stdint.h>

/* N64 cart ROM is big-endian; the EE is little-endian. PI DMA word-swaps. */
void wordswap32(void *buf, size_t len) {
    uint32_t *w = (uint32_t *) buf;
    size_t i;

    for (i = 0; i < len / 4; i++) {
        w[i] = __builtin_bswap32(w[i]);
    }
}
