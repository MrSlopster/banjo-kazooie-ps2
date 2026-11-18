#include <ultra64.h>
#include "boot/overlaytable.h"
#include "core1/core1.h"
#include "checksums.h"

extern u8 gHeapBase[];

void overlay_load(s32 id, u8 *ram_start, u8 *ram_end, u32 rom_start, u32 rom_end, u8 *code_start, u8 *code_end, u8 *data_start, u8 *data_end, u8 *bss_start, u8 *bss_end) {
#ifdef TARGET_PS2
    /* [port] PS2: overlay code is statically compiled — never write to
     * ram_start. Run the real raw-DMA + rarezip path into scratch so the
     * game's CRC bookkeeping is exercised, then store the CRCs into the
     * overlay's own static checksums struct. */
    {
        extern u8 *ps2_overlay_scratch_in(void);
        extern u8 *ps2_overlay_scratch_out(void);
        extern void *ps2_overlay_checksums(int id);
        u8 *in = ps2_overlay_scratch_in();
        u8 *out = ps2_overlay_scratch_out();
        void *compressed_buffer = in;
        struct overlay_checksums_s *checksums = (struct overlay_checksums_s *) ps2_overlay_checksums(id);
        u32 crc1, crc2;

        if (id != 0) { // ID 0 is core2
            core1_15B30_sendMesg3ToRenderThread();
        }
        /* single source of truth for the ROM bounds: gOverlayTable (same as
         * the native path — REVIEW.md A2) */
        rom_start = gOverlayTable[id].start;
        rom_end = gOverlayTable[id].end;
        if ((u32) (rom_end - rom_start) > (u32) 512 * 1024) {
            osSyncPrintf("[overlay] FATAL: compressed overlay %d too large for scratch (%u)\n",
                         id, rom_end - rom_start);
            for (;;) { /* halt visibly */ }
        }
        parallel_readDMA(in, rom_start, rom_end - rom_start);
        {   /* [triage] verify the DMA'd stream against the embedded image */
            extern unsigned char bk_rom_data[];
            extern unsigned char *ps2_overlay_scratch_in(void);
            u32 n = rom_end - rom_start;
            int mismatches = 0;
            unsigned int i, crc = 0;
            for (i = 0; i < n; i++) {
                crc = crc * 3 + in[i];
                if (in[i] != bk_rom_data[rom_start + i] && mismatches < 4) {
                    osSyncPrintf("[overlay] mismatch at +%u: got %02X want %02X\n",
                                 i, in[i], bk_rom_data[rom_start + i]);
                    mismatches++;
                }
            }
            osSyncPrintf("[overlay] dma crc=%08X n=%u mismatches=%d\n", crc, n, mismatches);
        }
        osSyncPrintf("[overlay] dma done, decompressing\n");
        rarezip_uncompress(&compressed_buffer, &out);
        osSyncPrintf("[overlay] text done\n");
        crc1 = D_8027BF2C;
        crc2 = D_8027BF30;
        rarezip_uncompress(&compressed_buffer, &out);
        osSyncPrintf("[overlay] data done\n");
        if (checksums) {
            checksums->text_checksum1 = crc1;
            checksums->text_checksum2 = crc2;
            checksums->data_checksum1 = D_8027BF2C;
            checksums->data_checksum2 = D_8027BF30;
        }
        osSyncPrintf("[overlay] id=%d decompressed, crcs %08X/%08X %08X/%08X\n",
                     id, crc1, crc2, D_8027BF2C, D_8027BF30);
        return;
    }
#endif
    void *compressed_buffer;
    u32 crc2, crc1;
    struct overlay_checksums_s *checksums;

    osWritebackDCacheAll();
    osInvalDCache(ram_start, ram_end - ram_start);
    osInvalICache(ram_start, ram_end - ram_start);

    if (bss_start) {
        osInvalDCache(bss_start, bss_end - bss_start);
    }

    rom_start = gOverlayTable[id].start;
    rom_end = gOverlayTable[id].end;

    if (id != 0) { // ID 0 is core2
        core1_15B30_sendMesg3ToRenderThread();
        compressed_buffer = &D_8000E800;
    } else {
        compressed_buffer = gHeapBase;
    }

    parallel_readDMA(compressed_buffer, rom_start, rom_end - rom_start); /* [port] PS2: raw byte-order DMA (see pimanager.c) */
    rarezip_uncompress(&compressed_buffer, &ram_start);
    crc1 = D_8027BF2C;
    crc2 = D_8027BF30;
    rarezip_uncompress(&compressed_buffer, &ram_start);

    if (bss_start) {
        bzero(bss_start, bss_end - bss_start);
        osWritebackDCacheAll();

        checksums = (struct overlay_checksums_s *) bss_start;
        checksums->text_checksum1 = crc1;
        checksums->text_checksum2 = crc2;
        checksums->data_checksum1 = D_8027BF2C;
        checksums->data_checksum2 = D_8027BF30;
    }
}
