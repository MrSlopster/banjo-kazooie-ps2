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

/* ==================================================================
 * Model bins (BKModelBin) — see include/core2/model.h
 *
 * Layout (all fields big-endian in the cart):
 *   header 0x38: magic(u32), geo(s32), tex(s16), geo_type(s16),
 *                gfx/vtx/unk14/anim/coll/camera/mesh/animv/animtex (s32),
 *                tri(u16), vtx_count(u16), unk34(f32)
 *   geo list:   stream of {u32 cmd; s32 next_offset; ...}, ends at
 *               next_offset == 0; walked by modelRender_executeGeoCmds
 *   gfx list:   {u32 cmd_count; u32 pad; Gfx cmds[cmd_count]}
 *   vtx list:   {12x s16 header; Vtx vertices[count]}  (Vtx = 6x s16 + 4x u8)
 *   tex list:   {s32 size; s16 count; u16 pad; BKTextureInfo[count]}
 *               BKTextureInfo = {s32 offset; s16 type; u8 pad[2]; u8 w; u8 h; u8 pad[6]}
 *   unk14 list: {s16 cnt0,cnt2,cnt4,cnt6; cnt0 x 18B; cnt2 x 16B; cnt4 x 12B}
 *   collision:  {11x s16; u8 pad[2]; geo[geo_count] (2x s16);
 *                tri[tri_count] (3x s16 + s16 + s32)}
 *   mesh list:  {s16 count; {s16 uid; s16 vtx_count; s16 vtx[]}[]}
 *   camera list:{u8 count; u8 pad; {6x s16; u8;u8}[]}
 *   anim list:  {f32 unk0; s16 count; {f32[3]; s16; s16}[]}
 *
 * Everything is converted with raw byte reversal (bswap*_at): alignment
 * safe (no 32-bit loads on 2-byte-aligned fields) and endian-agnostic.
 * Texel bytes are NOT touched (texture phase). Animation vertex lists and
 * animated-texture lists are variable-length and unused by the pixels
 * milestone; they stay big-endian (documented gap, no CPU reader yet).
 * ================================================================== */
#define PS2_MODEL_HDR_SIZE 0x38

static void bswap16_at(u8 *p) { u8 t = p[0]; p[0] = p[1]; p[1] = t; }
static void bswap32_at(u8 *p) { u8 t = p[0]; p[0] = p[3]; p[3] = t; t = p[1]; p[1] = p[2]; p[2] = t; }
static u32 ps2_rd_be32(const u8 *p) { return ((u32) p[0] << 24) | ((u32) p[1] << 16) | ((u32) p[2] << 8) | p[3]; }
static u16 ps2_rd_be16(const u8 *p) { return (u16) (((u16) p[0] << 8) | p[1]); }

/* geo command types (include/core2/model.h) */
#define GEO_CMD_UNK0        0x00
#define GEO_CMD_SORT        0x01
#define GEO_CMD_BONE        0x02
#define GEO_CMD_LOADDL      0x03
#define GEO_CMD_NOP         0x04
#define GEO_CMD_SKINNING    0x05
#define GEO_CMD_CALL        0x06
#define GEO_CMD_LOADDL2     0x07
#define GEO_CMD_LOD         0x08
#define GEO_CMD_NOP2        0x09
#define GEO_CMD_REFPOINT    0x0A
#define GEO_CMD_NOP3        0x0B
#define GEO_CMD_SELECTOR    0x0C
#define GEO_CMD_DRAWDIST    0x0D
#define GEO_CMD_UNKE        0x0E
#define GEO_CMD_CAMERA      0x0F
#define GEO_CMD_TEXWRAP     0x10

/* swap the payload of one geo command (cmd/next_offset are swapped by the
 * caller after this, so the walk can still read next_offset) */
static void ps2_convert_geo_cmd(u8 *p, u32 type, u32 span) {
    u8 *q = p + 8;
    switch (type) {
        case GEO_CMD_UNK0:
            bswap16_at(p + 8); bswap16_at(p + 10);            /* branch_offset, do_pitch_rotate */
            bswap32_at(p + 12); bswap32_at(p + 16); bswap32_at(p + 20); /* position f32[3] */
            break;
        case GEO_CMD_SORT:
            for (int i = 0; i < 6; i++) bswap32_at(p + 8 + i * 4); /* point_1[3], point_2[3] */
            bswap16_at(p + 32); bswap16_at(p + 34);            /* flags, branch_offset_1 */
            bswap32_at(p + 36);                                /* branch_offset_2 */
            break;
        case GEO_CMD_BONE:
        case GEO_CMD_NOP:
        case GEO_CMD_NOP2:
        case GEO_CMD_NOP3:
            break;                                             /* u8/s8 payload only */
        case GEO_CMD_LOADDL:
            bswap16_at(p + 8);                                 /* gfx_index */
            break;
        case GEO_CMD_SKINNING:
            /* s16 gfx_index[] terminated by 0 (modelRender_geoCmd_SKINNING) */
            for (q = p + 8; (u32) (q - p) + 2 <= span; q += 2) {
                u16 v = ps2_rd_be16(q);
                bswap16_at(q);
                if (v == 0) break;
            }
            break;
        case GEO_CMD_CALL:
            bswap32_at(p + 8);                                 /* branch_offset */
            break;
        case GEO_CMD_LOADDL2:
            bswap16_at(p + 8); bswap16_at(p + 10);             /* pad, gfx_index */
            break;
        case GEO_CMD_LOD:
            for (int i = 0; i < 5; i++) bswap32_at(p + 8 + i * 4); /* max,min,position[3] */
            bswap32_at(p + 28);                                /* branch_offset */
            break;
        case GEO_CMD_REFPOINT:
            bswap16_at(p + 8); bswap16_at(p + 10);             /* index, anim_mtx_id */
            bswap32_at(p + 12); bswap32_at(p + 16); bswap32_at(p + 20); /* point f32[3] */
            break;
        case GEO_CMD_SELECTOR: {
            u16 n = ps2_rd_be16(p + 8);
            bswap16_at(p + 8); bswap16_at(p + 10);             /* count, index */
            for (u16 i = 0; i < n && (u32) (12 + i * 4) + 4 <= span; i++) {
                bswap32_at(p + 12 + i * 4);                    /* branch_offsets[] */
            }
            break;
        }
        case GEO_CMD_DRAWDIST:
            for (int i = 0; i < 7; i++) bswap16_at(p + 8 + i * 2); /* min[3], max[3], branch_offset */
            break;
        case GEO_CMD_UNKE:
            for (int i = 0; i < 7; i++) bswap16_at(p + 8 + i * 2); /* position[3], distance, branch_offset, anim_mtx_id */
            break;
        case GEO_CMD_CAMERA:
            bswap16_at(p + 8);                                 /* branch_offset; count/flags/ids are u8 */
            break;
        case GEO_CMD_TEXWRAP:
            bswap32_at(p + 8);                                 /* mode */
            break;
        default:
            break;                                             /* unknown: leave payload, still walk */
    }
}

static void ps2_convert_geo_list(u8 *p, u32 avail) {
    u32 off = 0;
    int guard = 0;
    while (off + 8 <= avail && guard++ < 4096) {
        u8 *q = p + off;
        u32 type = ps2_rd_be32(q);
        s32 next = (s32) ps2_rd_be32(q + 4);
        u32 span = (next > 8) ? (u32) next : 8;

        if (span > avail - off) span = avail - off;
        ps2_convert_geo_cmd(q, type, span);
        bswap32_at(q);        /* cmd */
        bswap32_at(q + 4);    /* next_offset */
        if (next == 0) return;
        if (next < 8 || (u32) next > avail - off) return;  /* malformed */
        off += (u32) next;
    }
}

static void ps2_convert_vtx_list(u8 *p, u32 avail) {
    s16 count;
    if (avail < 24) return;
    count = (s16) ps2_rd_be16(p + 20);
    for (int i = 0; i < 12; i++) bswap16_at(p + i * 2);        /* 12x s16 header */
    if (count <= 0) return;
    if (24 + (u32) count * 16 > avail) count = (s16) ((avail - 24) / 16);
    for (int i = 0; i < count; i++) {
        u8 *v = p + 24 + i * 16;
        for (int f = 0; f < 6; f++) bswap16_at(v + f * 2);     /* x,y,z,flag,s,t */
        /* cn[4] colour bytes stay as-is */
    }
}

static void ps2_convert_gfx_list(u8 *p, u32 avail) {
    u32 cmd_count;
    if (avail < 8) return;
    cmd_count = ps2_rd_be32(p);
    bswap32_at(p); bswap32_at(p + 4);
    if (cmd_count > (avail - 8) / 8) cmd_count = (avail - 8) / 8;
    for (u32 i = 0; i < cmd_count * 2; i++) bswap32_at(p + 8 + i * 4); /* w0 and w1 of each Gfx */
}

static void ps2_convert_texture_list(u8 *p, u32 avail) {
    s16 count;
    if (avail < 8) return;
    count = (s16) ps2_rd_be16(p + 4);
    bswap32_at(p);                                            /* size */
    bswap16_at(p + 4); bswap16_at(p + 6);                     /* count, pad */
    if (count <= 0) return;
    if (8 + (u32) count * 16 > avail) count = (s16) ((avail - 8) / 16);
    for (int i = 0; i < count; i++) {
        u8 *e = p + 8 + i * 16;
        bswap32_at(e);                                        /* offset */
        bswap16_at(e + 4);                                    /* type */
        /* pad6, width, height, padA stay */
    }
}

static void ps2_convert_unk14_list(u8 *p, u32 avail) {
    s16 cnt0, cnt2, cnt4;
    u32 off;
    if (avail < 8) return;
    cnt0 = (s16) ps2_rd_be16(p + 0);
    cnt2 = (s16) ps2_rd_be16(p + 2);
    cnt4 = (s16) ps2_rd_be16(p + 4);
    for (int i = 0; i < 4; i++) bswap16_at(p + i * 2);        /* cnt0,cnt2,unk4,unk6 */
    off = 8;
    if (cnt0 > 0) {
        if (off + (u32) cnt0 * 18 > avail) cnt0 = (s16) ((avail - off) / 18);
        for (int i = 0; i < cnt0; i++) {
            u8 *e = p + off + i * 18;
            for (int f = 0; f < 9; f++) bswap16_at(e + f * 2); /* unk0[3],unk6[3],unkC[3] */
        }
        off += (u32) cnt0 * 18;
    }
    if (cnt2 > 0) {
        if (off + (u32) cnt2 * 16 > avail) cnt2 = (s16) ((avail - off) / 16);
        for (int i = 0; i < cnt2; i++) {
            u8 *e = p + off + i * 16;
            for (int f = 0; f < 5; f++) bswap16_at(e + f * 2); /* unk0,unk2,unk4[3] */
        }
        off += (u32) cnt2 * 16;
    }
    if (cnt4 > 0) {
        if (off + (u32) cnt4 * 12 > avail) cnt4 = (s16) ((avail - off) / 12);
        for (int i = 0; i < cnt4; i++) {
            u8 *e = p + off + i * 12;
            for (int f = 0; f < 4; f++) bswap16_at(e + f * 2); /* unk0,unk2[3] */
        }
    }
}

static void ps2_convert_collision_list(u8 *p, u32 avail) {
    s16 geo_count, tri_count;
    u32 off = 24;
    if (avail < 24) return;
    geo_count = (s16) ps2_rd_be16(p + 16);
    tri_count = (s16) ps2_rd_be16(p + 20);
    for (int i = 0; i < 11; i++) bswap16_at(p + i * 2);        /* min,max,strides,counts,scale */
    if (geo_count > 0) {
        if (off + (u32) geo_count * 4 > avail) geo_count = (s16) ((avail - off) / 4);
        for (int i = 0; i < geo_count; i++) bswap16_at(p + off + i * 4), bswap16_at(p + off + i * 4 + 2);
        off += (u32) geo_count * 4;
    }
    if (tri_count > 0) {
        if (off + (u32) tri_count * 12 > avail) tri_count = (s16) ((avail - off) / 12);
        for (int i = 0; i < tri_count; i++) {
            u8 *e = p + off + i * 12;
            bswap16_at(e); bswap16_at(e + 2); bswap16_at(e + 4); bswap16_at(e + 6);
            bswap32_at(e + 8);                                 /* flags */
        }
    }
}

static void ps2_convert_mesh_list(u8 *p, u32 avail) {
    s16 count;
    u32 off = 2;
    if (avail < 2) return;
    count = (s16) ps2_rd_be16(p);
    bswap16_at(p);
    for (int i = 0; i < count; i++) {
        s16 vtx_count;
        if (off + 4 > avail) return;
        vtx_count = (s16) ps2_rd_be16(p + off + 2);
        bswap16_at(p + off); bswap16_at(p + off + 2);
        off += 4;
        if (vtx_count < 0) return;
        if (off + (u32) vtx_count * 2 > avail) return;
        for (int k = 0; k < vtx_count; k++) bswap16_at(p + off + k * 2);
        off += (u32) vtx_count * 2;
    }
}

static void ps2_convert_camera_area_list(u8 *p, u32 avail) {
    u8 count = p[0];
    u32 need = 2 + (u32) count * 14;
    if (avail < need) return;
    for (int i = 0; i < count; i++) {
        u8 *e = p + 2 + i * 14;
        for (int f = 0; f < 6; f++) bswap16_at(e + f * 2);     /* min[3], max[3]; u8 pairs stay */
    }
}

static void ps2_convert_animation_list(u8 *p, u32 avail) {
    s16 count;
    if (avail < 6) return;
    count = (s16) ps2_rd_be16(p + 4);
    bswap32_at(p);                                            /* unk0 f32 */
    bswap16_at(p + 4);                                        /* count */
    if (count <= 0) return;
    if (6 + (u32) count * 16 > avail) count = (s16) ((avail - 6) / 16);
    for (int i = 0; i < count; i++) {
        u8 *e = p + 6 + i * 16;
        bswap32_at(e); bswap32_at(e + 4); bswap32_at(e + 8);  /* translation f32[3] */
        bswap16_at(e + 12); bswap16_at(e + 14);               /* bone_id, mtx_id */
    }
}

/* Detect + convert a model bin in place. Returns 1 if the buffer was a model. */
int ps2_model_convert(void *buf, u32 size) {
    u8 *b = (u8 *) buf;
    u32 magic;
    s32 off[11];   /* geo,tex,gfx,vtx,u14,anim,coll,cam,mesh,animv,animt */
    s16 vtx_count;
    int i;

    if (b == NULL || size < PS2_MODEL_HDR_SIZE) return 0;
    magic = ps2_rd_be32(b);
    if (magic != 0x0B && magic != 0x44) return 0;

    off[0] = (s32) ps2_rd_be32(b + 4);              /* geo */
    off[1] = (s32) (s16) ps2_rd_be16(b + 8);        /* tex */
    off[2] = (s32) ps2_rd_be32(b + 12);             /* gfx */
    off[3] = (s32) ps2_rd_be32(b + 16);             /* vtx */
    off[4] = (s32) ps2_rd_be32(b + 20);             /* unk14 */
    off[5] = (s32) ps2_rd_be32(b + 24);             /* anim */
    off[6] = (s32) ps2_rd_be32(b + 28);             /* coll */
    off[7] = (s32) ps2_rd_be32(b + 32);             /* camera */
    off[8] = (s32) ps2_rd_be32(b + 36);             /* mesh */
    off[9] = (s32) ps2_rd_be32(b + 40);             /* anim vtx */
    off[10] = (s32) ps2_rd_be32(b + 44);            /* anim tex */

    for (i = 0; i < 11; i++) {
        if (off[i] < 0 || (u32) off[i] >= size) return 0;
    }
    if (off[0] == 0 || off[3] == 0) return 0;       /* must have geo + vertex lists */
    vtx_count = (s16) ps2_rd_be16(b + off[3] + 20);
    if (vtx_count <= 0 || off[3] + 24 + (u32) vtx_count * 16 > size) return 0;

    /* header: swap every multi-byte field */
    bswap32_at(b + 0);                              /* magic */
    bswap32_at(b + 4);                              /* geo offset */
    bswap16_at(b + 8); bswap16_at(b + 10);          /* tex offset, geo_type */
    for (i = 0; i < 9; i++) bswap32_at(b + 12 + i * 4); /* gfx..animtex offsets */
    bswap16_at(b + 48); bswap16_at(b + 50);         /* tri_count, vertex_count */
    bswap32_at(b + 52);                             /* unk34 */

    if (off[0]) ps2_convert_geo_list(b + off[0], size - (u32) off[0]);
    if (off[1]) ps2_convert_texture_list(b + off[1], size - (u32) off[1]);
    if (off[2]) ps2_convert_gfx_list(b + off[2], size - (u32) off[2]);
    if (off[3]) ps2_convert_vtx_list(b + off[3], size - (u32) off[3]);
    if (off[4]) ps2_convert_unk14_list(b + off[4], size - (u32) off[4]);
    if (off[5]) ps2_convert_animation_list(b + off[5], size - (u32) off[5]);
    if (off[6]) ps2_convert_collision_list(b + off[6], size - (u32) off[6]);
    if (off[7]) ps2_convert_camera_area_list(b + off[7], size - (u32) off[7]);
    if (off[8]) ps2_convert_mesh_list(b + off[8], size - (u32) off[8]);

    {   /* fail-visible summary: first models only (print flood discipline) */
        static int shown;
        if (shown < 6) {
            shown++;
            osSyncPrintf("[modelconv] magic=%u size=%u geo=%d tex=%d gfx=%d vtx=%d(%d) u14=%d coll=%d\n",
                         (unsigned) magic, (unsigned) size, (int) off[0], (int) off[1], (int) off[2],
                         (int) off[3], (int) vtx_count, (int) off[4], (int) off[6]);
        }
    }
    return 1;
}


/* ==================================================================
 * Music sequences (ALCMidiHdr, libaudio.h)
 *
 *   struct { u32 trackOffset[16]; u32 division; }   // 68 bytes, big-endian
 *
 * n_alCSeqNew() reads trackOffset[i] directly and turns it into a pointer
 * (`ptr + tmpOff`), so on the LE EE every track pointer is garbage and the
 * sequencer walks off the end of the asset — the n_alCSeqNextEvent TLB misses
 * (41 per boot). Convert ONCE per sequence pointer; the same buffer may be
 * reused for several music slots, so a small registry keeps it idempotent.
 * ================================================================== */
#define PS2_SEQ_MAX 64
static void *ps2_seq_done[PS2_SEQ_MAX];
static int ps2_seq_done_count;

void ps2_seq_convert(void *ptr) {
    u8 *p = (u8 *) ptr;
    int i;

    if (p == NULL) return;
    for (i = 0; i < ps2_seq_done_count; i++) {
        if (ps2_seq_done[i] == ptr) return;
    }
    for (i = 0; i < 17; i++) {          /* 16 track offsets + division */
        bswap32_at(p + i * 4);
    }
    if (ps2_seq_done_count < PS2_SEQ_MAX) {
        ps2_seq_done[ps2_seq_done_count++] = ptr;
    } else {
        osSyncPrintf("[seq] FATAL: registry full (%d)\n", PS2_SEQ_MAX);
    }
}

#endif
