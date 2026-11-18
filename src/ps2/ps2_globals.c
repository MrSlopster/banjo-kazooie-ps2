/* PS2 port: definitions for the N64 linker-placed globals.
 *
 * On N64 these live at fixed RDRAM addresses assigned by the splat-generated
 * link script (gHeapBase = 0x8002D500 etc.). On PS2 they are ordinary ELF
 * objects; sizes come from the N64 map's address gaps. Types deliberately
 * avoid <ultra64.h> (shim TU rule — see os_time.c): game code's extern decls
 * bind by symbol name only.
 *
 * Sizes (from banjo.us.v10.map, us.v10):
 *   D_8000E800..gHeapBase   = 0x1ED00   (overlay staging + depth buffer)
 *   gHeapBase               = 0x210520  (game heap, memory.c HEAP_SIZE)
 *   gGlobalHuffTable        = 0x4000    (rarezip huffman workspace)
 *   gFramebuffers           = 2 * 292*216 * 2 bytes (core1.h)
 *   D_8023DA00              = heap end sentinel (one block)
 *   core1_VRAM              = referenced only by boot ([port] unused)
 */
#ifdef TARGET_PS2
#include <stdint.h>

#define PS2_FB_W 292
#define PS2_FB_H 216

unsigned char D_8000E800[0x1ED00] __attribute__((aligned(16)));
/* gHeapBase + D_8023DA00 live in src/ps2/ps2_heap.s (aliased adjacency) */
unsigned char gGlobalHuffTable[0x4000] __attribute__((aligned(16)));
unsigned char gChecksumsCore1[16];       /* struct overlay_checksums_s = 4x s32 */
unsigned int  gOverlayTable[32];         /* struct Overlay[15] = 15*2 u32 + slack */
unsigned short gFramebuffers[2][PS2_FB_W * PS2_FB_H] __attribute__((aligned(64)));
unsigned char core1_VRAM[4];

/* SNS base payloads: on N64 these lived at fixed RDRAM addresses
 * (0x803FFF00 / 0x803A5C00, near gOverlayTable/gFramebuffers). On PS2 they
 * get real 0x100-byte scratch — snspayload_init_new_payload writes
 * magic + checksum into them. */
static unsigned char ps2_sns_payload3[0x100] __attribute__((aligned(16)));
static unsigned char ps2_sns_payload4[0x100] __attribute__((aligned(16)));

unsigned char *ps2_sns_base_payload(int idx) {
    return (idx == 3) ? ps2_sns_payload3 : ps2_sns_payload4;
}

/* libultra system-config globals (set by osInitialize; core1 also declares
 * tentative definitions, which merge with these under -fcommon) */
int osTvType = 1;  /* OS_TV_NTSC */
int osRomBase = 0;
int osMemSize = 0x800000; /* 8 MiB, matches the retail cart */

/* Boot scratch: the [port] boot path decompresses core1 here (code is
 * statically linked). core1 uncompressed size is 0x3C710 per the N64 map;
 * 512 KiB is ample. */
static unsigned char ps2_boot_scratch_buf[512 * 1024] __attribute__((aligned(16)));

unsigned char *ps2_boot_scratch(void) {
    return ps2_boot_scratch_buf;
}
#endif
