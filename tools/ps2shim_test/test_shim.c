/* Host-side unit tests for endianness-neutral shim logic.
   Build: cc -I../../src/ps2 test_shim.c ../../src/ps2/wordswap.c -o t && ./t */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
void wordswap32(void *buf, size_t len);
int main(void) {
    /* PI DMA copies big-endian cart words into little-endian RDRAM: each
       32-bit word byte-swaps. Full-word boundaries, partial buffers rejected. */
    uint8_t buf[8] = {0x12,0x34,0x56,0x78, 0xAB,0xCD,0xEF,0x01};
    wordswap32(buf, 8);
    const uint8_t expect[8] = {0x78,0x56,0x34,0x12, 0x01,0xEF,0xCD,0xAB};
    for (int i = 0; i < 8; i++) assert(buf[i] == expect[i]);
    puts("wordswap ok");
    return 0;
}
