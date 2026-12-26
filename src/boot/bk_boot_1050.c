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
    /* [port] PS2: core1 is statically compiled into the ELF and trimmed from
     * the embedded ROM (0xF19250). Populate gChecksumsCore1 directly from the
     * ROM's stored CRC table at crc_ROM_START (0x5E70) and enter core1_main. */
    osInitialize();
    rarezip_init();
    {
        unsigned int rom_crc[6];
        for (int i = 0; i < 6; i++) osPiReadIo((u32) crc_ROM_START + i * 4, (u32 *) &rom_crc[i]);
        gChecksumsCore1.text_checksum1 = (s32) rom_crc[2];
        gChecksumsCore1.text_checksum2 = (s32) rom_crc[3];
        gChecksumsCore1.data_checksum1 = (s32) rom_crc[4];
        gChecksumsCore1.data_checksum2 = (s32) rom_crc[5];
    }
    overlaytable_init();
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
