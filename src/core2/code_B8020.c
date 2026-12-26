#include <ultra64.h>
#include "structs.h"

BKSpriteTextureBlock *sNullSpriteTextureBlock;

BKSpriteTextureBlock *spritemask_getChunk(BKSpriteMask *list, s32 index) {
#ifdef TARGET_PS2
    extern void ps2_spritemask_convert_ptr(void *buf);
    ps2_spritemask_convert_ptr(list);
#endif
    s32 *offset_ptr = &list->offset[index];
    BKSpriteTextureBlock *chunk;

    if (*offset_ptr == -1) {
        return sNullSpriteTextureBlock;
    }

    chunk = (BKSpriteTextureBlock *) (*offset_ptr + (u8 *) &((*list).offset[list->count]));
    return chunk;
}
