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
#include "prop.h"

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
    /* Validate before mutating: an already-converted LE sprite (e.g. reused
     * buffer after map unload) will have BE frameCnt >= 256 or huge offsets. */
    if (frameCnt <= 0 || frameCnt > 255) return;
    u32 *offsets = (u32 *) (base + 16); /* offsets[] at 0x10 */
    for (s32 i = 0; i < frameCnt; i++) {
        u32 o = ps2_swap32(offsets[i]);
        if (o > 0x200000u) return;
    }

    *(s16 *) (base + 0) = frameCnt;
    *(s16 *) (base + 2) = ps2_swap16(*(s16 *) (base + 2));  /* type */
    *(s16 *) (base + 4) = ps2_swap16(*(s16 *) (base + 4));  /* unk4 */
    *(s16 *) (base + 6) = ps2_swap16(*(s16 *) (base + 6));  /* unk6 */
    *(s16 *) (base + 8) = ps2_swap16(*(s16 *) (base + 8));  /* unk8 */
    *(s16 *) (base + 10) = ps2_swap16(*(s16 *) (base + 10));/* unkA */
    *(u32 *) (base + 12) = ps2_swap32(*(u32 *) (base + 12));/* unkC */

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
    } else if (type & 0x080) {  /* SPRITE_TYPE_IA4 */
        texel_step = -1;
    } else if (type & 0x400) {  /* SPRITE_TYPE_RGBA16 */
        texel_step = 2;
    } else if (type & 0x800) {  /* SPRITE_TYPE_RGBA32 */
        texel_step = 4;
    } else {
        texel_step = 1;         /* I8/IA4/IA8 and unknown: 1 byte (IA4 is 1/2 — extend if hit) */
    }

    u32 palette_bytes = (type & 0x001) ? 0x20u : ((type & 0x004) ? 0x200u : 0u);

    for (s32 i = 0; i < frameCnt; i++) {
        u8 *frame = offs_end + offsets[i];
        if (((u32) frame & 1u) != 0) return;
        s16 *fp = (s16 *) frame;
        for (int k = 0; k < 10; k++) {
            fp[k] = ps2_swap16(fp[k]); /* unk0..unk12 (sizeof=20) */
        }
        s32 chunkCnt = fp[4];
        if (chunkCnt < 0 || chunkCnt > 4096) return;

        /* [port] fix: BKSpriteFrame is TEN s16 fields (unk0..unk12) = 20
         * bytes. CI4 frames carry a 16-entry RGBA16 palette (0x20 B) and CI8
         * frames carry a 256-entry RGBA16 palette (0x200 B) at ALIGN8(frame+20)
         * before the chunk list. */
        u8 *chunk = frame + 20;
        if (palette_bytes) {
            while ((u32) chunk % 8) chunk++;
            chunk += palette_bytes;
        }
        for (s32 c = 0; c < chunkCnt; c++) {
            if (((u32) chunk & 1u) != 0) return;
            s16 *cp = (s16 *) chunk;
            cp[0] = ps2_swap16(cp[0]); /* x */
            cp[1] = ps2_swap16(cp[1]); /* y */
            cp[2] = ps2_swap16(cp[2]); /* w */
            cp[3] = ps2_swap16(cp[3]); /* h */
            s32 chunk_size = cp[2] * cp[3];
            if (chunk_size < 0 || chunk_size > 0x100000) return;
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
void ps2_sprite_convert_ptr(void *buf) {
    if (buf == NULL) return;
    /* Stateless BE->LE conversion: ps2_convert_sprite_fields validates that
     * BE frameCnt is in 1..255 (an already-converted LE sprite has BE
     * frameCnt >= 256 or < 0 and returns immediately), so reused heap
     * buffers across map transitions are always converted cleanly. */
    ps2_convert_sprite_fields((u8 *) buf);
}

void ps2_sprite_convert_id(s32 asset_id, void *buf) {
    (void) asset_id;
    ps2_sprite_convert_ptr(buf);
}

/* [port] Stateless BE->LE conversion for BKSpriteMask:
 *   struct sprite_mask_list_s { s16 texture_type; s16 count; s32 offset[]; };
 *   followed by BKSpriteTextureBlock { s16 x, y, w, h; u8 data[]; } chunks.
 * Uses BE count in 1..255 (once swapped to LE, BE read is >= 256) so it is
 * idempotent and safe across reused heap buffers. */
void ps2_spritemask_convert_ptr(void *buf) {
    if (buf == NULL) return;
    u8 *b = (u8 *) buf;
    if (((u32) b & 3u) != 0) return;

    s16 *hdr = (s16 *) b;
    s16 be_type = ps2_swap16(hdr[0]);
    s16 be_cnt  = ps2_swap16(hdr[1]);
    if (be_cnt <= 0 || be_cnt > 255) return;
    if (be_type <= 0 || be_type > 0x0400) return;

    s32 *offsets = (s32 *) (b + 4);
    for (s32 i = 0; i < be_cnt; i++) {
        s32 off = ps2_swap32(offsets[i]);
        if (off != -1 && (off < 0 || off > 0x400000)) return;
    }

    hdr[0] = be_type;
    hdr[1] = be_cnt;
    u8 *base = (u8 *) &offsets[be_cnt];
    for (s32 i = 0; i < be_cnt; i++) {
        offsets[i] = ps2_swap32(offsets[i]);
    }
    for (s32 i = 0; i < be_cnt; i++) {
        s32 off = offsets[i];
        if (off == -1) continue;
        /* Skip duplicate offset entries so shared chunks are not double-swapped */
        int dup = 0;
        for (s32 j = 0; j < i; j++) {
            if (offsets[j] == off) { dup = 1; break; }
        }
        if (dup) continue;
        u8 *chunk = base + off;
        if (((u32) chunk & 1u) != 0) continue;
        s16 *cp = (s16 *) chunk;
        cp[0] = ps2_swap16(cp[0]); /* x */
        cp[1] = ps2_swap16(cp[1]); /* y */
        cp[2] = ps2_swap16(cp[2]); /* w */
        cp[3] = ps2_swap16(cp[3]); /* h */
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

/* Visited bitmap for recursive geo-list traversal (4-byte aligned offsets).
 * 16384 bytes = 131072 bits -> covers up to 512 KiB of geo_list. */
#define PS2_GEO_VIS_BYTES 16384
static u8 s_geo_vis[PS2_GEO_VIS_BYTES];

static void ps2_convert_geo_walk(u8 *base, u32 avail, u32 start_off, int depth) {
    u32 off = start_off;
    int guard = 0;

    if (depth > 64) return;

    while (off + 8 <= avail && guard++ < 4096) {
        u32 bit = off >> 2;
        if ((bit >> 3) < PS2_GEO_VIS_BYTES) {
            if (s_geo_vis[bit >> 3] & (1u << (bit & 7))) return;
            s_geo_vis[bit >> 3] |= (u8) (1u << (bit & 7));
        }

        u8 *q = base + off;
        u32 type = ps2_rd_be32(q);
        s32 next = (s32) ps2_rd_be32(q + 4);
        /* When next == 0 (end of sublist), allow payload up to avail - off. */
        u32 span = (next > 8) ? (u32) next : (avail - off);
        if (span > avail - off) span = avail - off;

        /* Save branch targets BEFORE swapping, or read after swapping */
        s32 br1 = 0, br2 = 0;
        u16 sel_n = 0;
        u8 *sel_arr = NULL;

        switch (type) {
            case GEO_CMD_UNK0:
                if (span >= 24) {
                    br1 = (s16) ps2_rd_be16(q + 8);
                    bswap16_at(q + 8); bswap16_at(q + 10);
                    bswap32_at(q + 12); bswap32_at(q + 16); bswap32_at(q + 20);
                }
                break;
            case GEO_CMD_SORT:
                if (span >= 40) {
                    br1 = (s16) ps2_rd_be16(q + 34);
                    br2 = (s32) ps2_rd_be32(q + 36);
                    for (int i = 0; i < 6; i++) bswap32_at(q + 8 + i * 4);
                    bswap16_at(q + 32); bswap16_at(q + 34);
                    bswap32_at(q + 36);
                }
                break;
            case GEO_CMD_BONE:
                if (span >= 10) {
                    br1 = (s32) q[8]; /* u8 branch_offset */
                }
                break;
            case GEO_CMD_NOP:
            case GEO_CMD_NOP2:
            case GEO_CMD_NOP3:
                break;
            case GEO_CMD_LOADDL:
                if (span >= 10) bswap16_at(q + 8);
                break;
            case GEO_CMD_SKINNING:
                /* modelRender_geoCmd_SKINNING always runs gfx_index[0] (which
                 * can legitimately be 0!) and only stops on 0 for i >= 1. */
                for (u8 *s = q + 8; (u32) (s - q) + 2 <= span; s += 2) {
                    u16 v = ps2_rd_be16(s);
                    bswap16_at(s);
                    if (s > q + 8 && v == 0) break;
                }
                break;
            case GEO_CMD_CALL:
                if (span >= 12) {
                    br1 = (s32) ps2_rd_be32(q + 8);
                    bswap32_at(q + 8);
                }
                break;
            case GEO_CMD_LOADDL2:
                if (span >= 12) { bswap16_at(q + 8); bswap16_at(q + 10); }
                break;
            case GEO_CMD_LOD:
                if (span >= 32) {
                    br1 = (s32) ps2_rd_be32(q + 28);
                    for (int i = 0; i < 5; i++) bswap32_at(q + 8 + i * 4);
                    bswap32_at(q + 28);
                }
                break;
            case GEO_CMD_REFPOINT:
                if (span >= 24) {
                    bswap16_at(q + 8); bswap16_at(q + 10);
                    bswap32_at(q + 12); bswap32_at(q + 16); bswap32_at(q + 20);
                }
                break;
            case GEO_CMD_SELECTOR:
                if (span >= 12) {
                    sel_n = ps2_rd_be16(q + 8);
                    bswap16_at(q + 8); bswap16_at(q + 10);
                    sel_arr = q + 12;
                    for (u16 i = 0; i < sel_n && (u32) (12 + i * 4) + 4 <= span; i++) {
                        bswap32_at(q + 12 + i * 4);
                    }
                }
                break;
            case GEO_CMD_DRAWDIST:
                if (span >= 22) {
                    br1 = (s16) ps2_rd_be16(q + 20);
                    for (int i = 0; i < 7; i++) bswap16_at(q + 8 + i * 2);
                }
                break;
            case GEO_CMD_UNKE:
                /* struct geo_cmd_E_s is 20 bytes: hdr(8) + pos[3](6) + dist(2) + branch_offset(2) + anim_mtx_id(2). */
                if (span >= 20) {
                    br1 = (s16) ps2_rd_be16(q + 16);
                    for (int i = 0; i < 6; i++) bswap16_at(q + 8 + i * 2);
                }
                break;
            case GEO_CMD_CAMERA:
                if (span >= 10) {
                    br1 = (s16) ps2_rd_be16(q + 8);
                    bswap16_at(q + 8);
                }
                break;
            case GEO_CMD_TEXWRAP:
                if (span >= 12) bswap32_at(q + 8);
                break;
            default:
                break;
        }

        bswap32_at(q);        /* cmd */
        bswap32_at(q + 4);    /* next_offset */

        /* Recurse into any branched sub-lists */
        if (br1 != 0) {
            s32 dst = (s32) off + br1;
            if (dst >= 0 && (u32) dst < avail) {
                ps2_convert_geo_walk(base, avail, (u32) dst, depth + 1);
            }
        }
        if (br2 != 0) {
            s32 dst = (s32) off + br2;
            if (dst >= 0 && (u32) dst < avail) {
                ps2_convert_geo_walk(base, avail, (u32) dst, depth + 1);
            }
        }
        if (sel_arr != NULL) {
            for (u16 i = 0; i < sel_n && (u32) (12 + i * 4) + 4 <= span; i++) {
                s32 boff;
                bk_memcpy(&boff, sel_arr + i * 4, 4);
                if (boff != 0) {
                    s32 dst = (s32) off + boff;
                    if (dst >= 0 && (u32) dst < avail) {
                        ps2_convert_geo_walk(base, avail, (u32) dst, depth + 1);
                    }
                }
            }
        }

        if (next == 0) return;
        if (next < 8 || (u32) next > avail - off) return;
        off += (u32) next;
    }
}

static void ps2_convert_geo_list(u8 *p, u32 avail) {
    u32 vis_len = (avail + 31) >> 5;
    if (vis_len > PS2_GEO_VIS_BYTES) vis_len = PS2_GEO_VIS_BYTES;
    for (u32 i = 0; i < vis_len; i++) s_geo_vis[i] = 0;
    ps2_convert_geo_walk(p, avail, 0, 0);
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
        /* sizeof(BKModelUnk14_0) == 0x18 (24 bytes): 9x s16 + 6x u8/s8. */
        if (off + (u32) cnt0 * 24 > avail) cnt0 = (s16) ((avail - off) / 24);
        for (int i = 0; i < cnt0; i++) {
            u8 *e = p + off + i * 24;
            for (int f = 0; f < 9; f++) bswap16_at(e + f * 2); /* unk0[3],unk6[3],unkC[3] */
        }
        off += (u32) cnt0 * 24;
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
    if (avail < 8) return;
    count = (s16) ps2_rd_be16(p + 4);
    bswap32_at(p);                                            /* unk0 f32 */
    bswap16_at(p + 4);                                        /* count */
    if (count <= 0) return;
    /* BKAnimationList has 2 bytes of struct padding before animations[] (f32 aligned at +8). */
    if (8 + (u32) count * 16 > avail) count = (s16) ((avail - 8) / 16);
    for (int i = 0; i < count; i++) {
        u8 *e = p + 8 + i * 16;
        bswap32_at(e); bswap32_at(e + 4); bswap32_at(e + 8);  /* translation f32[3] */
        bswap16_at(e + 12); bswap16_at(e + 14);               /* bone_id, mtx_id */
    }
}

static void ps2_convert_anim_vtx_list(u8 *p, u32 avail) {
    s16 count;
    u32 off = 4;
    if (avail < 4) return;
    count = (s16) ps2_rd_be16(p);
    bswap16_at(p); bswap16_at(p + 2);                         /* count, pad */
    for (int i = 0; i < count; i++) {
        u8 vtx_count;
        if (off + 8 > avail) return;
        bswap16_at(p + off + 0); bswap16_at(p + off + 2); bswap16_at(p + off + 4); /* coord[3] */
        /* p[off+6] = anim_index (s8), p[off+7] = vtx_count (u8) */
        vtx_count = p[off + 7];
        off += 8;
        if (off + (u32) vtx_count * 2 > avail) return;
        for (int j = 0; j < vtx_count; j++) {
            bswap16_at(p + off + j * 2);                      /* vtx_list[j] */
        }
        off += (u32) vtx_count * 2;
    }
}

static void ps2_convert_anim_tex_list(u8 *p, u32 avail) {
    if (avail < 32) return;
    for (int i = 0; i < 4; i++) {
        u8 *e = p + i * 8;
        bswap16_at(e + 0);                                    /* frame_size */
        bswap16_at(e + 2);                                    /* frame_cnt */
        bswap32_at(e + 4);                                    /* frame_rate */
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
    /* Every BKModelBin in the ROM (all 823 models) has magic 0x0B.
     * 0x44 is ALCMidiHdr.trackOffset[0] in compact MIDI files — accepting 0x44
     * here caused MIDI tracks (e.g. Mumbo's Mountain) to be shredded as models! */
    if (magic != 0x0B) return 0;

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
    if (size < 24 || (u32) off[3] > size - 24) return 0;
    vtx_count = (s16) ps2_rd_be16(b + off[3] + 20);
    if (vtx_count < 0 || (u32) vtx_count > (size - (u32) off[3] - 24) / 16) return 0;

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
    if (off[9]) ps2_convert_anim_vtx_list(b + off[9], size - (u32) off[9]);
    if (off[10]) ps2_convert_anim_tex_list(b + off[10], size - (u32) off[10]);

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
 * Level cube props (NodeProp / Prop / OtherNode, include/prop.h)
 *
 * code7AF80_initCubeFromFile reads the prop lists with file_getNBytes
 * (RAW block copy — file.c's swap-on-read never sees them), so every
 * NodeProp/Prop stays big-endian in RAM: cube_spawnActors then fed
 * byte-swapped actorIds (0x9300-style garbage) and garbage positions,
 * and every spawn MISSED the spawnable list — the intro cutscene's
 * actors never appeared. Convert ONCE at read time, in place.
 *
 * NodeProp (20 B): s16 pos[3]@0, u16 selector/category/bit0@6,
 *                  u16 actorId@8, u8 markerId/pad@10, u32@12, u32@16
 * Prop (12 B):     type-tag word@0 (actorProp marker ptr / spriteId /
 *                  modelId), s16 pos[3]@4, u16 flags@10
 *                  flags bit12 = isModelProp, bit13 = isActorProp
 * OtherNode (12 B, replaces NodeProp): u32 bitfields@4 and @8
 * ================================================================== */
void ps2_convert_cube_props(void *arr, s32 cnt, int is_node) {
    u8 *p = (u8 *) arr;
    s32 i;

    if (p == NULL || cnt < 0) return;

    if (is_node) {
        for (i = 0; i < cnt; i++, p += sizeof(NodeProp)) {
            u16 w6 = ((u16) p[6] << 8) | p[7];
            if (w6 & 1u) {
                /* Union_glspline event node (bit0 == 1):
                 * w0=f32 unk0, w1=unk4 (kept as two LE u16 halves so NodeProp.bit0
                 * at p+6 bit0 stays 1; reassembled in code_B9770.c), w2=unk8,
                 * w3=unkC, w4=unk10 (also matches NodeProp.unk10_31/unk10_19). */
                bswap32_at(p + 0);
                bswap16_at(p + 4);
                bswap16_at(p + 6);
                bswap32_at(p + 8);
                bswap32_at(p + 12);
                bswap32_at(p + 16);
            } else {
                /* Normal NodeProp (bit0 == 0): bitfields in include/prop.h are
                 * LSB-first under TARGET_PS2, so straight word swaps suffice. */
                bswap16_at(p + 0); bswap16_at(p + 2); bswap16_at(p + 4); /* pos */
                bswap16_at(p + 6);                                        /* selector/category/bit0 */
                bswap16_at(p + 8);                                        /* actorId */
                bswap32_at(p + 12);                                       /* yaw/scale */
                bswap32_at(p + 16);                                       /* unk10_* */
            }
        }
        return;
    }

    for (i = 0; i < cnt; i++, p += sizeof(Prop)) {
        Prop *pr = (Prop *) p;
        u16 w10 = ((u16) p[10] << 8) | p[11];
        int is_actor = (w10 & 1u) != 0;
        int is_model = (w10 & 2u) != 0;

        bswap16_at(p + 4); bswap16_at(p + 6); bswap16_at(p + 8);     /* pos */

        if (is_model) {
            u16 w0 = ((u16) p[0] << 8) | p[1];
            u8 b11 = p[11];
            pr->modelProp.modelId             = (w0 >> 4) & 0xFFFu;
            pr->modelProp.pad0_19             =  w0       & 0xFu;
            /* p[2]=yaw, p[3]=roll, p[10]=scale are single bytes */
            pr->modelProp.padB_7              = (b11 >> 6) & 3u;
            pr->modelProp.unkB_5              = (b11 >> 5) & 1u;
            pr->modelProp.unkB_4              = (b11 >> 4) & 1u;
            pr->modelProp.unk8_3              = (b11 >> 3) & 1u;
            pr->modelProp.isCollisionResolved = (b11 >> 2) & 1u;
            pr->modelProp.isModelProp         = (b11 >> 1) & 1u;
            pr->modelProp.isActorProp         =  b11       & 1u;
        } else if (!is_actor) {
            u32 w0 = ((u32) p[0] << 24) | ((u32) p[1] << 16) | ((u32) p[2] << 8) | p[3];
            pr->spriteProp.spriteId              = (w0 >> 20) & 0xFFFu;
            pr->spriteProp.unk0_19               = (w0 >> 19) & 1u;
            pr->spriteProp.rgb_remove_red        = (w0 >> 16) & 7u;
            pr->spriteProp.rgb_remove_green      = (w0 >> 13) & 7u;
            pr->spriteProp.rgb_remove_blue       = (w0 >> 10) & 7u;
            pr->spriteProp.scale                 = (w0 >> 2)  & 0xFFu;
            pr->spriteProp.isMirrored            = (w0 >> 1)  & 1u;
            pr->spriteProp.pad0_0                =  w0        & 1u;

            pr->spriteProp.frame                 = (w10 >> 11) & 0x1Fu;
            pr->spriteProp.unk8_10               = (w10 >> 6)  & 0x1Fu;
            pr->spriteProp.unk8_5                = (w10 >> 5)  & 1u;
            pr->spriteProp.isNotFeatherEggOrNote = (w10 >> 4)  & 1u;
            pr->spriteProp.unk8_3                = (w10 >> 3)  & 1u;
            pr->spriteProp.isCollisionResolved   = (w10 >> 2)  & 1u;
            pr->spriteProp.isModelProp           = (w10 >> 1)  & 1u;
            pr->spriteProp.isActorProp           =  w10        & 1u;
        } else {
            /* ActorProp: +0 is a runtime marker pointer — leave it */
            pr->actorProp.frame                 = (w10 >> 11) & 0x1Fu;
            pr->actorProp.unk8_10               = (w10 >> 6)  & 0x1Fu;
            pr->actorProp.isMirrored            = (w10 >> 5)  & 1u;
            pr->actorProp.isNotFeatherEggOrNote = (w10 >> 4)  & 1u;
            pr->actorProp.unk8_3                = (w10 >> 3)  & 1u;
            pr->actorProp.isCollisionResolved   = (w10 >> 2)  & 1u;
            pr->actorProp.isModelProp           = (w10 >> 1)  & 1u;
            pr->actorProp.isActorProp           =  w10        & 1u;
        }
    }
}

void ps2_convert_other_nodes(void *arr, s32 cnt) {
    u8 *p = (u8 *) arr;
    s32 i;

    if (p == NULL || cnt < 0) return;
    /* OtherNode is a 20-byte view of NodeProp. Apply the OtherNode bit-clear
     * in big-endian space first, then convert the whole array as NodeProp[]. */
    for (i = 0; i < cnt; i++, p += sizeof(OtherNode)) {
        u32 w4  = ((u32) p[4]  << 24) | ((u32) p[5]  << 16) | ((u32) p[6]  << 8) | p[7];
        u32 w12 = ((u32) p[12] << 24) | ((u32) p[13] << 16) | ((u32) p[14] << 8) | p[15];
        u32 w16 = ((u32) p[16] << 24) | ((u32) p[17] << 16) | ((u32) p[18] << 8) | p[19];
        if ((w4 & 1u) && !(w12 & 1u)) {
            w4  &= ~(3u << 16);   /* unk4_17 = 0 */
            w16 &= ~(0xFu << 1);  /* unk10_4 = 0 */
            p[4]  = (u8) (w4 >> 24);  p[5]  = (u8) (w4 >> 16);
            p[6]  = (u8) (w4 >> 8);   p[7]  = (u8)  w4;
            p[16] = (u8) (w16 >> 24); p[17] = (u8) (w16 >> 16);
            p[18] = (u8) (w16 >> 8);  p[19] = (u8)  w16;
        }
    }
    ps2_convert_cube_props(arr, cnt, 1);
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
void ps2_seq_convert(void *ptr) {
    u8 *p = (u8 *) ptr;
    int i;

    if (p == NULL) return;
    /* Idempotent whole-header BE->LE conversion keyed on division (offset 64):
     * valid LE division is always < 65536 (0x180 in all 173 BK MIDIs), whereas
     * raw BE division is >= 0x00010000. Swapping all 16 trackOffset[] words
     * together also handles BE offsets in 0x0100..0x0F00 (e.g. 157B.midi.bin). */
    if (*(u32 *) (p + 64) >= 0x00010000u) {
        for (i = 0; i < 16; i++) {
            bswap32_at(p + i * 4);
        }
        bswap32_at(p + 64);
    }
}

/* ==================================================================
 * Animation bins (BKAnimationFileBin, include/core2/animationfile.h)
 *
 * Layout (all 16-bit big-endian fields):
 *   header (8 B): s16 unk0, s16 unk2, s16 element_count, u16 pad
 *   element_count x BKAnimationFileElement:
 *     u16 {bone_id:12, unk0_3:4}, s16 data_count,
 *     data_count x { u16 {unk0_15:1, unk0_14:1, unk0_13:14}, s16 unk2 }
 * Bitfields in animationfile.h are LSB-first under TARGET_PS2, so swapping
 * each 16-bit word in place converts the entire animation file cleanly.
 * ================================================================== */
void ps2_anim_convert(void *buf, u32 size) {
    u8 *base = (u8 *) buf;
    s16 element_count;
    u32 off;
    s32 i, j;

    if (base == NULL || size < 8) return;
    bswap16_at(base + 0);
    bswap16_at(base + 2);
    bswap16_at(base + 4);
    bswap16_at(base + 6);

    element_count = *(s16 *) (base + 4);
    if (element_count < 0) return;

    off = 8;
    for (i = 0; i < element_count; i++) {
        s16 data_count;
        if (off + 4 > size) break;
        bswap16_at(base + off + 0);
        bswap16_at(base + off + 2);
        data_count = *(s16 *) (base + off + 2);
        off += 4;
        if (data_count < 0 || off + (u32) data_count * 4 > size) break;
        for (j = 0; j < data_count; j++) {
            bswap16_at(base + off + 0);
            bswap16_at(base + off + 2);
            off += 4;
        }
    }
}

#endif
