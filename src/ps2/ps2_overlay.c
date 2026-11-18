/* PS2 port: overlay loader support.
 *
 * Overlays are statically compiled, so the N64 decompress-into-VRAM path
 * must not touch ram_start. The [port] overlay_load instead:
 *   1. DMAs the compressed stream into scratch (verbatim, raw DMA),
 *   2. runs the real rarezip twice (text, data) for the game's CRC values,
 *   3. stores the CRCs in the overlay's own static checksums struct
 *      (on N64 they were written to the overlay bss head).
 */
#ifdef TARGET_PS2
#include <stdint.h>

#define OVERLAY_IN_SIZE  (512 * 1024)  /* largest compressed overlay: core2 rzip = 0x6C040 */
#define OVERLAY_OUT_SIZE (1600 * 1024) /* core2 uncompressed = 0x18EC00 per N64 map */

static unsigned char g_overlay_in[OVERLAY_IN_SIZE] __attribute__((aligned(16)));
static unsigned char g_overlay_out[OVERLAY_OUT_SIZE] __attribute__((aligned(16)));

unsigned char *ps2_overlay_scratch_in(void)  { return g_overlay_in; }
unsigned char *ps2_overlay_scratch_out(void) { return g_overlay_out; }

/* bound check helper for the [port] overlay path */
unsigned int ps2_overlay_out_size(void) { return OVERLAY_OUT_SIZE; }

struct overlay_checksums_s; /* opaque here; defined by checksums.h in users */

unsigned char *ps2_overlay_scratch_in();
unsigned char *ps2_overlay_scratch_out();

void *ps2_overlay_checksums(int id) {
    extern struct overlay_checksums_s
        gChecksumsCore2, gChecksumsEmptyLvl, gChecksumsCC, gChecksumsMMM,
        gChecksumsGV, gChecksumsTTC, gChecksumsMM, gChecksumsBGS,
        gChecksumsRBB, gChecksumsFP, gChecksumsCCW, gChecksumsSM,
        gChecksumsCutscenes, gChecksumsLair, gChecksumsFight;
    switch (id) {
        case 0:  return &gChecksumsCore2;
        case 1:  return &gChecksumsEmptyLvl;
        case 2:  return &gChecksumsCC;
        case 3:  return &gChecksumsMMM;
        case 4:  return &gChecksumsGV;
        case 5:  return &gChecksumsTTC;
        case 6:  return &gChecksumsMM;
        case 7:  return &gChecksumsBGS;
        case 8:  return &gChecksumsRBB;
        case 9:  return &gChecksumsFP;
        case 10: return &gChecksumsCCW;
        case 11: return &gChecksumsSM;
        case 12: return &gChecksumsCutscenes;
        case 13: return &gChecksumsLair;
        case 14: return &gChecksumsFight;
        default: return 0;
    }
}
#endif
