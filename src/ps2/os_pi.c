/* PS2 shim: PI (cartridge bus) emulation over an in-RAM ROM image.
 *
 * The retail ROM (rarezip-compressed overlays, big-endian) is embedded in the
 * ELF (bk_rom_data, via .incbin) and word-swapped once into RAM at boot.
 * Every ROM "address" the game passes is a raw ROM file offset (symbols are
 * u32 objects carrying offsets — see rom_offsets.gen.c).
 *
 * DMA is synchronous (CPU memcpy + word-swap); the game's busy-wait loop on
 * osPiGetStatus() & DMA_BUSY falls through immediately.
 */
#ifdef TARGET_PS2
#include <kernel.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "os_shim_layout.h"

extern const unsigned char bk_rom_data[];
extern const unsigned char bk_rom_data_end[];

static unsigned char *g_rom_swapped = 0;
static unsigned int g_rom_size;

void osInitialize(void) {
    /* N64 osInitialize reads the ROM header + hardware state; on PS2 it sets
     * the system config the game expects (NTSC) and brings up the screen. */
    extern int osTvType; /* defined tentatively by core1/code_1D00.c */
    osTvType = 1; /* OS_TV_NTSC */
    {
        extern void ps2_gfx_init(void);
        ps2_gfx_init();
    }
}

void wordswap32(void *buf, size_t len);
/* FlushCache declared by <kernel.h> */

int ps2_rom_init(void) {
    g_rom_size = (unsigned int) (bk_rom_data_end - bk_rom_data);
    /* The image stays RAW BIG-ENDIAN (cart byte order):
     *  - osPiReadIo parses BE words manually,
     *  - osPiRawStartDma word-swaps into RDRAM (emulator convention), so
     *    word-typed consumers read correct host values,
     *  - byte-stream consumers (inflate) use the PS2_INFLATE_BYTE transform
     *    in src/boot/inflate.c to walk the cart's byte order.
     * A swap-in-place here would double-swap the DMA path. */
    g_rom_swapped = (unsigned char *) bk_rom_data;
    printf("ps2rom: %u bytes (raw BE image) at %p\n", g_rom_size, g_rom_swapped);
    if (g_rom_size != 16777216u) {
        printf("ps2rom: WARNING — retail us.v10 ROM is 16777216 bytes; image is %u (wrong dump or truncation)\n", g_rom_size);
    }
    return 0;
}

static const unsigned char *rom_ptr(unsigned int off) {
    if (g_rom_swapped == 0 || off >= g_rom_size) {
        printf("ps2pi: ROM access out of range: off=0x%X size=0x%X\n", off, g_rom_size);
        return bk_rom_data; /* fail-visible: reads raw image rather than crash */
    }
    return g_rom_swapped + off;
}

/* devaddr = ROM file offset. OS_READ only (the game never writes to cart). */
void osPiRawStartDma(int dir, unsigned int devaddr, void *dram_addr, unsigned int size) {
    if (dir != 0 /* OS_READ */) {
        printf("ps2pi: OS_WRITE DMA ignored (devaddr=0x%X size=%u)\n", devaddr, size);
        return;
    }
    if (g_rom_swapped == 0) {
        printf("ps2pi: DMA before ps2_rom_init! devaddr=0x%X\n", devaddr);
        return;
    }
    if ((unsigned long) devaddr + size > g_rom_size) {
        printf("ps2pi: DMA out of range devaddr=0x%X size=%u\n", devaddr, size);
        return;
    }
    /* osPiRawStartDma (boot/rarezip path): VERBATIM copy — the compressed
     * stream is consumed byte-wise (inflate) and must keep cart byte order.
     * Word-typed asset DMA goes through osPiStartDma, which word-swaps. */
    memcpy(dram_addr, rom_ptr(devaddr), size);
}

unsigned int osPiGetStatus(void) { return 0; } /* never busy (sync DMA) */

/* Reads one 32-bit word at devaddr. The image stays raw big-endian, so this
 * parses the BE word manually and returns the host-endian value. */
int osPiReadIo(unsigned int devaddr, unsigned int *data) {
    const unsigned char *p = rom_ptr(devaddr);
    *data = ((unsigned int) p[0] << 24) | ((unsigned int) p[1] << 16)
          | ((unsigned int) p[2] << 8) | (unsigned int) p[3];
    return 0;
}

/* s32 osPiStartDma(OSIoMesg *mq, s32 pri, s32 dir, u32 devaddr, void *dram,
                    u32 size, OSMesgQueue *retmq) — ultralib os_pi.h */
int osPiStartDma(void *mq, int pri, int dir, unsigned int devaddr,
                 void *dram_addr, unsigned int size, void *retmq) {
    (void) mq; (void) pri;
    osPiRawStartDma(dir, devaddr, dram_addr, size);
    /* word-typed consumers (audio tables, asset structs) read host order —
     * emulator convention; byte-stream paths use osPiStartDmaRaw instead. */
    wordswap32(dram_addr, size);
    if (retmq != 0) {
        extern int osSendMesg(struct OSMesgQueue_s * q, void *m, int flags);
        /* real libultra posts the caller's OSIoMesg back to retmq on completion */
        osSendMesg((struct OSMesgQueue_s *) retmq, (void *) mq, 1 /* NOBLOCK */);
    }
    return 0;
}

/* [port] PS2: raw (verbatim) variant for BYTE-STREAM consumers — same call
 * shape as osPiStartDma but no word-swap (rarezip-compressed streams). */
int osPiStartDmaRaw(void *mq, int pri, int dir, unsigned int devaddr,
                    void *dram_addr, unsigned int size, void *retmq) {
    (void) mq; (void) pri;
    osPiRawStartDma(dir, devaddr, dram_addr, size);
    if (retmq != 0) {
        extern int osSendMesg(struct OSMesgQueue_s * q, void *m, int flags);
        osSendMesg((struct OSMesgQueue_s *) retmq, (void *) mq, 1 /* NOBLOCK */);
    }
    return 0;
}

/* void osCreatePiManager(OSPri pri, OSMesgQueue *cmdq, OSMesg *msgbuf, s32 count) */
void osCreatePiManager(int pri, void *cmdq, void *msgbuf, int count) {
    (void) pri; (void) cmdq; (void) msgbuf; (void) count;
}
#endif
