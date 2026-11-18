#include <ultra64.h>
#include <PRinternal/piint.h>
#include <PRinternal/macros.h>
#include "boot/overlaytable.h"
#include "boot/rarezip.h"
#include "core1/main.h"
#include "checksums.h"

STACK(gEntryStack, 0x2000);

extern u8 gHeapBase[];
extern u8 core1_VRAM[];

/// @brief Entry point of the game
/// @param arg0 unused/unknown parameter
void func_80000450(void *arg) {
#ifdef TARGET_PS2
    /* [port] PS2: core1 is statically compiled into the ELF, so the original
     * decompress-over-VRAM path would overwrite our code. Instead run the
     * real PI-DMA + rarezip path into scratch memory so the game's CRC
     * bookkeeping (gChecksumsCore1) stays intact, then enter core1_main.
     * Verify: CRC values must match the native build's (PORTLOG.md). */
    u8 *in = gHeapBase;
    extern u8 *ps2_boot_scratch(void);
    u8 *out = ps2_boot_scratch();
    osInitialize();

    osPiRawStartDma(OS_READ, (u32) core1_rzip_ROM_START, in, core1_rzip_ROM_END - core1_rzip_ROM_START);
    while (osPiGetStatus() & PI_STATUS_DMA_BUSY);

    rarezip_init();

    /* [port] PS2: boot uses the core1 rarezip copies (one link copy; the boot
     * duplicates are excluded). CRCs land in D_8027BF2C/D_8027BF30. */
    {
        extern u32 D_8027BF2C, D_8027BF30;
        rarezip_uncompress(&in, &out);
        gChecksumsCore1.text_checksum1 = D_8027BF2C;
        gChecksumsCore1.text_checksum2 = D_8027BF30;
        rarezip_uncompress(&in, &out);
        gChecksumsCore1.data_checksum1 = D_8027BF2C;
        gChecksumsCore1.data_checksum2 = D_8027BF30;
    }

    overlaytable_init();

    osSyncPrintf("[port] core1 CRCs: text %08X/%08X data %08X/%08X\n",
           gChecksumsCore1.text_checksum1, gChecksumsCore1.text_checksum2,
           gChecksumsCore1.data_checksum1, gChecksumsCore1.data_checksum2);
    {
        /* [port] PS2: verify against the CRCs Rare stored in the ROM at
         * crc_ROM_START (boot=+0, core1 text=+8, data=+16; see checksums.h).
         * Mismatch = wrong/truncated baserom — halt cleanly, do not proceed. */
        unsigned int rom_crc[6];
        for (int i = 0; i < 6; i++) osPiReadIo((u32) crc_ROM_START + i * 4, (u32 *) &rom_crc[i]);
        osSyncPrintf("[port] ROM CRCs : text %08X/%08X data %08X/%08X (boot %08X/%08X)\n",
               rom_crc[2], rom_crc[3], rom_crc[4], rom_crc[5], rom_crc[0], rom_crc[1]);
        if (gChecksumsCore1.text_checksum1 != (s32) rom_crc[2]
            || gChecksumsCore1.text_checksum2 != (s32) rom_crc[3]
            || gChecksumsCore1.data_checksum1 != (s32) rom_crc[4]
            || gChecksumsCore1.data_checksum2 != (s32) rom_crc[5]) {
            osSyncPrintf("[port] FATAL: computed core1 CRCs do not match the ROM's stored checksums —\n");
            osSyncPrintf("[port]        baserom is wrong or truncated. Halting.\n");
            for (;;) { /* halt visibly, keep the console alive */ }
        }
    }

    (&core1_main)(arg);
#else
    u8 *in = gHeapBase;
    u8 *out = core1_VRAM;

    osInitialize();

    osPiRawStartDma(OS_READ, (u32) core1_rzip_ROM_START, in, core1_rzip_ROM_END - core1_rzip_ROM_START);
    while (osPiGetStatus() & PI_STATUS_DMA_BUSY);

    rarezip_init();

    rarezip_uncompress_file_and_update_pointers(&in, &out);
    gChecksumsCore1.text_checksum1 = inflate_crc1;
    gChecksumsCore1.text_checksum2 = inflate_crc2;

    rarezip_uncompress_file_and_update_pointers(&in, &out);
    gChecksumsCore1.data_checksum1 = inflate_crc1;
    gChecksumsCore1.data_checksum2 = inflate_crc2;

    overlaytable_init();

    (&core1_main)(arg);
#endif
}
