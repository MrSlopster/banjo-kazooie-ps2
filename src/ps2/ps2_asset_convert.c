/* PS2 port: asset byte-order conversion (pixels plan Task 9).
 *
 * Runtime display lists are PS2-native LE (never converted). Model/sprite
 * assets decompress from the cart as raw big-endian structures; CPU code on
 * the LE EE reads their scalar fields directly, so each converted asset type
 * gets its fields swapped ONCE, at first load into the asset cache. Texel
 * bytes stay big-endian (deferred to the texture phase).
 *
 * Sprite walk (mirrors sprite_getFramePtr + func_802E4D8C/func_802E4E54):
 *   BKSprite header: frameCnt(s16), type(s16), unk4..unkA (4x s16),
 *                    unkC bitfield (u32), offsets[] (frameCnt x BE u32,
 *                    relative to the end of the offsets array)
 *   each frame: 8x s16 (unk0,unk2,w,h,chunkCnt,unkA,unkC,unkE)
 *   then chunkCnt texture blocks: {x,y,w,h s16} + w*h texel bytes,
 *   block data 8-byte aligned
 * The font parser (code_5DBC0.c) reads frame->chunkCnt, chunk->w/h/x/y and
 * alphaMask->type; everything it touches is swapped here. Texels untouched.
 */
#include <ultra64.h>
#include "structs.h"

#ifdef TARGET_PS2

#define PS2_CONV_MAX_IDS 64
static s32 ps2_converted_ids[PS2_CONV_MAX_IDS];
static s32 ps2_converted_count = 0;

/* [port] bug fix: swap in UNSIGNED math — the earlier s16 version used an
 * arithmetic >> that sign-extended negative values with 0xFF (every sprite
 * field with high byte >= 0x80 — x-offsets, most chunk fields — came out
 * as 0xFFxx garbage; this was the entire font-parse fault class). */
static s16 ps2_swap16(s16 v) {
    return (s16) ((((unsigned short) v >> 8) | ((unsigned short) v << 8)) & 0xFFFF);
}
static u32 ps2_swap32(u32 v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }

static int ps2_id_converted(s32 id) {
    for (int i = 0; i < ps2_converted_count; i++) {
        if (ps2_converted_ids[i] == id) return 1;
    }
    return 0;
}

s32 ps2_converted_count_get(void) { return ps2_converted_count; } /* [triage] */

static void ps2_mark_converted(s32 id) {
    if (ps2_converted_count < PS2_CONV_MAX_IDS) {
        ps2_converted_ids[ps2_converted_count++] = id;
    }
}

/* convert one BKSprite asset in place (BE -> LE structure fields) */
static void ps2_convert_sprite_fields(u8 *base) {
    s16 frameCnt = ps2_swap16(*(s16 *) (base + 0));
    *(s16 *) (base + 0) = frameCnt;
    *(s16 *) (base + 2) = ps2_swap16(*(s16 *) (base + 2));  /* type */
    *(s16 *) (base + 4) = ps2_swap16(*(s16 *) (base + 4));  /* unk4 */
    *(s16 *) (base + 6) = ps2_swap16(*(s16 *) (base + 6));  /* unk6 */
    *(s16 *) (base + 8) = ps2_swap16(*(s16 *) (base + 8));  /* unk8 */
    *(s16 *) (base + 10) = ps2_swap16(*(s16 *) (base + 10));/* unkA */
    *(u32 *) (base + 12) = ps2_swap32(*(u32 *) (base + 12));/* unkC */

    if (frameCnt < 0) return;

    u32 *offsets = (u32 *) (base + 16); /* offsets[] at 0x10 */
    for (s32 i = 0; i < frameCnt; i++) {
        offsets[i] = ps2_swap32(offsets[i]);
    }

    u8 *offs_end = base + 16 + frameCnt * 4;
    s16 type = *(s16 *) (base + 2);

    /* texel byte-size multiplier per SPRITE_TYPE_* (print.c / code_AEDA0.c
     * strides): CI4 = 1/2 byte, I4 = 1/2, RGBA32 = 4, everything else = 1 */
    s32 texel_step;
    if (type & 0x004) {         /* SPRITE_TYPE_CI8: palette 0x200 before chunks */
        texel_step = 1;
    } else if (type & 0x001) {  /* SPRITE_TYPE_CI4 */
        texel_step = -1;        /* 1/2 byte */
    } else if (type & 0x020) {  /* SPRITE_TYPE_I4 */
        texel_step = -1;
    } else if (type & 0x400) {  /* SPRITE_TYPE_RGBA16 */
        texel_step = 2;
    } else if (type & 0x800) {  /* SPRITE_TYPE_RGBA32 */
        texel_step = 4;
    } else {
        texel_step = 1;         /* I8/IA4/IA8 and unknown: 1 byte (IA4 is 1/2 — extend if hit) */
    }

    u8 *offs_end_pad = offs_end;
    u32 has_palette = (type & 0x004) ? 1 : 0;

    for (s32 i = 0; i < frameCnt; i++) {
        u8 *frame = offs_end + offsets[i];
        s16 *fp = (s16 *) frame;
        for (int k = 0; k < 10; k++) {
            fp[k] = ps2_swap16(fp[k]); /* unk0..unk12 (sizeof=20) */
        }
        s32 chunkCnt = fp[4];
        if (chunkCnt < 0 || chunkCnt > 4096) return;

        /* [port] fix: BKSpriteFrame is TEN s16 fields (unk0..unk12) = 20
         * bytes — the earlier 8-field/16-byte assumption left the last two
         * frame fields unconverted and started chunks 4 bytes early,
         * misaligning every chunk header. Chunk list starts at
         * frame + sizeof(BKSpriteFrame) = frame+20. CI8 frames carry a
         * 256-entry RGBA16 palette (0x200) at ALIGN8(frame+20) first — GPU
         * data, left BE (deferred). */
        /* NOTE: unk10/unk12 (fp[8],fp[9]) were already swapped by the
         * k=0..9 header loop above — do NOT swap them a second time (a
         * double swap leaves them big-endian; byte-diff caught exactly
         * base+0x28..0x2b). */
        u8 *chunk = frame + 20;
        if (has_palette) {
            while ((u32) chunk % 8) chunk++;
            chunk += 0x200;
        }
        for (s32 c = 0; c < chunkCnt; c++) {
            s16 *cp = (s16 *) chunk;
            cp[0] = ps2_swap16(cp[0]); /* x */
            cp[1] = ps2_swap16(cp[1]); /* y */
            cp[2] = ps2_swap16(cp[2]); /* w */
            cp[3] = ps2_swap16(cp[3]); /* h */
            s32 chunk_size = cp[2] * cp[3];
            if (chunk_size < 0) return;
            s32 texels = (texel_step < 0) ? (chunk_size + 1) / 2 : chunk_size * texel_step;
            u32 nxt = (u32) (chunk + 8);
            while (nxt % 8) nxt++;
            chunk = (u8 *) (nxt + texels);
        }
    }
}

/* [port] N-3.3 follow-up: convert-on-render — every BKSprite consumer
 * funnels through spriteRender_drawWithSegment; sprites arriving via any
 * load path (asset cache, print's font textures, level sprites) convert
 * here on first sight. Pointer-keyed registry: asset-cache sprites are
 * long-lived and the defrag is disabled, so pointers are stable. */
#define PS2_CONV_PTRS 1024
static void *ps2_converted_ptrs[PS2_CONV_PTRS];
static s32 ps2_converted_ptr_count = 0;
static u8 ps2_conv_ptr_full_warned = 0;

void ps2_sprite_convert_ptr(void *buf) {
    if (buf == NULL) return;
    for (int i = 0; i < ps2_converted_ptr_count; i++) {
        if (ps2_converted_ptrs[i] == buf) return;
    }
    ps2_convert_sprite_fields((u8 *) buf);
    if (ps2_converted_ptr_count < PS2_CONV_PTRS) {
        ps2_converted_ptrs[ps2_converted_ptr_count++] = buf;
    } else if (!ps2_conv_ptr_full_warned) {
        /* fail-visible: an unregistered pointer would be converted again on
         * every frame, flipping its fields back to BE. Never silent. */
        ps2_conv_ptr_full_warned = 1;
        osSyncPrintf("[conv] FATAL: pointer registry full (%d)\n", PS2_CONV_PTRS);
    }
}

/* convert-if-needed, keyed by the cache asset id (first load only — cache
 * hits return the same pointer, and a repeat conversion would flip the
 * already-converted data back). Routes through convert_ptr so the pointer
 * registry also learns this buffer: a later render of the same sprite must
 * not convert it a second time. */
void ps2_sprite_convert_id(s32 asset_id, void *buf) {
    if (buf == NULL || ps2_id_converted(asset_id)) return;
    ps2_sprite_convert_ptr(buf);

    ps2_mark_converted(asset_id);
    if (ps2_converted_count <= 4) { /* [triage] N-3.3: post-conversion dump */
        u8 *b = (u8 *) buf;
        printf("[convpost] id=%d:", asset_id);
        for (int k = 16; k < 272; k++) printf(" %02x", b[k]);
        printf("\n");
    }
    if (ps2_converted_count <= 6) {
        s16 frameCnt = *(s16 *) buf;
        u32 off0 = *(u32 *) ((u8 *) buf + 16);
        u8 *frame = (u8 *) buf + 16 + frameCnt * 4 + off0;
        s16 cc = *(s16 *) (frame + 8);
        s16 x = *(s16 *) frame; s16 y = *(s16 *) (frame + 2);
        s16 w = *(s16 *) (frame + 4); s16 h = *(s16 *) (frame + 6);
        osSyncPrintf("[spriteconv] id=%d base=%p frameCnt=%d off0=%u frame=%p chunkCnt=%d f0={%d,%d,%d,%d}\n",
                     asset_id, buf, frameCnt, off0, frame, cc, x, y, w, h);
    }
}
#endif
