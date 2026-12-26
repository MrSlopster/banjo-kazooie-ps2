/* PS2 shim: PI (cartridge bus) emulation over an in-RAM ROM image.
 *
 * The retail ROM (rarezip-compressed overlays, big-endian) is embedded in the
 * ELF (bk_rom_data, via .incbin). Every ROM "address" the game passes is a
 * raw ROM file offset (symbols are u32 objects carrying offsets — see
 * rom_offsets.gen.c).
 *
 * Byte order (REVIEW.md A3): ALL DMA copies the cart's bytes VERBATIM — the
 * data stays big-endian in RAM, exactly as N64 RDRAM holds it. Byte-wise
 * consumers (rarezip inflate) work as-is; word-typed consumers must convert
 * fields at the read site. See docs/superpowers/notes/byte-order.md.
 *
 * DMA is synchronous (CPU memcpy); the game's busy-wait loop on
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
    /* [port] PS2: screen bring-up is the gfx pipeline's job (gfx_ps2_wapi,
     * gfx_init in main) — spec Task 8 single-owner GS. */
}

void wordswap32(void *buf, size_t len);
/* FlushCache declared by <kernel.h> */

int ps2_rom_init(void) {
    g_rom_size = (unsigned int) (bk_rom_data_end - bk_rom_data);
    g_rom_swapped = (unsigned char *) bk_rom_data; /* raw BE image (see header) */
    printf("ps2rom: %u bytes (raw BE image) at %p\n", g_rom_size, g_rom_swapped);
    if (g_rom_size != 0xF19250u && g_rom_size != 16777216u) {
        printf("ps2rom: WARNING — expected trimmed (0xF19250) or full (16 MiB) us.v10 ROM; got %u\n", g_rom_size);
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

/* Normalize KSEG1 cart-window artifacts: PHYS_TO_K1(PI_DOM1_ADDR2|off)
 * produces 0xB0xxxxxx; the real offset is the low 28 bits. */
static unsigned int cart_normalize(unsigned int devaddr) {
    if ((devaddr & 0xF0000000) == 0xA0000000 || (devaddr & 0xF0000000) == 0xB0000000)
        return devaddr & 0x0FFFFFFF;
    if ((devaddr & 0xF0000000) == 0x80000000 || (devaddr & 0xF0000000) == 0xC0000000)
        return devaddr & 0x0FFFFFFF;
    return devaddr;
}

/* devaddr = ROM file offset. OS_READ only (the game never writes to cart). */
void osPiRawStartDma(int dir, unsigned int devaddr, void *dram_addr, unsigned int size) {
    devaddr = cart_normalize(devaddr);
    if (dir != 0 /* OS_READ */) {
        printf("ps2pi: OS_WRITE DMA ignored (devaddr=0x%X size=%u)\n", devaddr, size);
        return;
    }
    if ((unsigned long) devaddr + size > g_rom_size) {
        printf("ps2pi: DMA out of range devaddr=0x%X size=%u\n", devaddr, size);
        return;
    }
    memcpy(dram_addr, rom_ptr(devaddr), size); /* verbatim: cart byte order */
}

unsigned int osPiGetStatus(void) { return 0; } /* never busy (sync DMA) */

/* Reads one 32-bit word at devaddr. The image stays raw big-endian, so this
 * parses the BE word manually and returns the host-endian value. */
int osPiReadIo(unsigned int devaddr, unsigned int *data) {
    devaddr = cart_normalize(devaddr);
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
    /* [port] PS2, REVIEW.md A3: ALL PI DMA copies the cart's bytes verbatim
     * (big-endian); word-typed consumers convert fields at the read site.
     * See docs/superpowers/notes/byte-order.md. */
    if (retmq != 0) {
        extern int osSendMesg(struct OSMesgQueue_s * q, void *m, int flags);
        /* real libultra posts the caller's OSIoMesg back to retmq on completion */
        osSendMesg((struct OSMesgQueue_s *) retmq, (void *) mq, 1 /* NOBLOCK */);
    }
    return 0;
}

/* void osCreatePiManager(OSPri pri, OSMesgQueue *cmdq, OSMesg *msgbuf, s32 count) */
void osCreatePiManager(int pri, void *cmdq, void *msgbuf, int count) {
    (void) pri; (void) cmdq; (void) msgbuf; (void) count;
}
#endif
