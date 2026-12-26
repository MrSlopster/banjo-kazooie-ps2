#ifndef ASSETS_H
#define ASSETS_H

#include <ultra64.h>
#include "structs.h"

typedef struct asset_rom_table_head_s{
    u32 count;
    u32 unk4;
} AssetROMHead;

typedef struct asset_file_meta_s{
    u32 offset;
    s16 compFlag;
    s16 unk6;
} AssetFileMeta;


#ifdef TARGET_PS2
/* [port] PS2: ROM symbols are u32 objects holding ROM file offsets */
extern u32 assets_ROM_START; //rom file asset bin;
#else
extern u8 assets_ROM_START[]; //rom file asset bin;
#endif

#endif
