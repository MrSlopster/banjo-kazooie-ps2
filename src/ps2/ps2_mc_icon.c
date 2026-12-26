/* PS2 Memory Card Save Icon generator (icon.sys + banjo.icn).
 * Extracts Bottles's 32x32 CI8 portrait (ASSET_7F0_SPRITE_BOTTLES) directly
 * from the user's loaded ROM at runtime — zero copyrighted assets in git!
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <libmc.h>

#define ASSET_7F0_SPRITE_BOTTLES 0x7F0
#define ICN_TEX_W 128
#define ICN_TEX_H 128
#define ICN_NUM_VERTS 12 /* double-sided 2-tri billboard (front + back) */

extern void *assetcache_get(int asset_id);
extern void assetCache_free(void *ptr);
extern void ps2_sprite_convert_ptr(void *buf);

/* Minimal local view of converted BKSprite / BKSpriteFrame / BKSpriteTextureBlock */
typedef struct {
    int16_t frameCnt;
    int16_t type;
    int16_t unk4, unk6, unk8, unkA;
    int32_t unkC;
    int32_t offsets[];
} ps2_BKSprite;

typedef struct {
    int16_t unk0, unk2;
    int16_t w, h;
    int16_t chunkCnt;
    int16_t unkA, unkC, unkE, unk10, unk12;
} ps2_BKSpriteFrame;

typedef struct {
    int16_t x, y, w, h;
    uint8_t data[];
} ps2_BKChunk;

/* Standard PS2 .icn vertex (24 bytes for 1 shape; naturally aligned) */
typedef struct {
    int16_t x, y, z, w;
    int16_t nx, ny, nz, nw;
    int16_t u, v;
    uint8_t r, g, b, a;
} ps2_IcnVert;

/* Full uncompressed PS2 .icn file layout (33,112 bytes; naturally aligned) */
typedef struct {
    uint32_t magic;        /* 0x00010000 */
    uint32_t num_shapes;   /* 1 */
    uint32_t tex_type;     /* 0x07 (textured, uncompressed 16-bit) */
    uint32_t reserved;     /* 0x3F800000 (1.0f) */
    uint32_t num_verts;    /* 12 */
    ps2_IcnVert verts[ICN_NUM_VERTS];
    /* Animation header (20 bytes) + 1 frame with 1 key (16 bytes) */
    uint32_t anim_id;      /* 1 */
    uint32_t frame_len;    /* 1 */
    float    anim_speed;   /* 1.0f */
    uint32_t play_offset;  /* 0 */
    uint32_t num_frames;   /* 1 */
    uint32_t shape_id;     /* 0 */
    uint32_t num_keys;     /* 1 */
    float    key_time;     /* 0.0f */
    float    key_val;      /* 1.0f */
    uint16_t tex[ICN_TEX_W * ICN_TEX_H]; /* 128x128 A1B5G5R5 */
} ps2_IcnFile;

static ps2_IcnFile s_icn_buf __attribute__((aligned(64)));
static mcIcon      s_icon_sys __attribute__((aligned(64)));

/* Convert N64 big-endian RGBA5551 to PS2 little-endian A1B5G5R5.
 * Transparent pixels (alpha == 0) are filled with a deep Banjo navy card backdrop. */
static inline uint16_t n64_be_rgba5551_to_ps2_abgr1555(const uint8_t *be_px) {
    uint16_t v = ((uint16_t)be_px[0] << 8) | (uint16_t)be_px[1];
    if ((v & 1u) == 0u) {
        /* Deep navy backdrop: R=4, G=8, B=18, A=1 */
        return (uint16_t)(0x8000u | (18u << 10) | (8u << 5) | 4u);
    }
    uint16_t r = (v >> 11) & 0x1Fu;
    uint16_t g = (v >>  6) & 0x1Fu;
    uint16_t b = (v >>  1) & 0x1Fu;
    return (uint16_t)(0x8000u | (b << 10) | (g << 5) | r);
}

static int build_bottles_texture(uint16_t *dst_128x128) {
    ps2_BKSprite *spr = (ps2_BKSprite *)assetcache_get(ASSET_7F0_SPRITE_BOTTLES);
    if (!spr) return 0;
    ps2_sprite_convert_ptr(spr);

    if (spr->frameCnt <= 0 || spr->type != 0x0004) { /* SPRITE_TYPE_CI8 */
        assetCache_free(spr);
        return 0;
    }

    uint8_t *offs_end = (uint8_t *)&spr->offsets[spr->frameCnt];
    ps2_BKSpriteFrame *fr = (ps2_BKSpriteFrame *)(offs_end + spr->offsets[0]);
    if (fr->chunkCnt <= 0) {
        assetCache_free(spr);
        return 0;
    }

    uint8_t *p = (uint8_t *)fr + 20;
    while ((uintptr_t)p & 7u) p++;
    const uint8_t *pal_be = p; /* 256 x BE RGBA5551 (512 bytes) */
    uint16_t pal_ps2[256];
    for (int i = 0; i < 256; i++) {
        pal_ps2[i] = n64_be_rgba5551_to_ps2_abgr1555(pal_be + i * 2);
    }

    ps2_BKChunk *chunk = (ps2_BKChunk *)(p + 0x200);
    int cw = chunk->w;
    int ch = chunk->h;
    if (cw <= 0 || ch <= 0 || cw > 128 || ch > 128) {
        assetCache_free(spr);
        return 0;
    }

    uint8_t *idx = chunk->data;
    while ((uintptr_t)idx & 7u) idx++;

    /* Nearest-neighbor upscale (32x32 -> 128x128 = exact 4x4 crisp pixels) */
    for (int y = 0; y < ICN_TEX_H; y++) {
        int sy = (y * ch) / ICN_TEX_H;
        const uint8_t *row = idx + sy * cw;
        uint16_t *out = dst_128x128 + y * ICN_TEX_W;
        for (int x = 0; x < ICN_TEX_W; x++) {
            int sx = (x * cw) / ICN_TEX_W;
            out[x] = pal_ps2[row[sx]];
        }
    }

    assetCache_free(spr);
    return 1;
}

static void build_icon_geometry(ps2_IcnFile *icn) {
    icn->magic      = 0x00010000u;
    icn->num_shapes = 1u;
    icn->tex_type   = 0x07u;
    icn->reserved   = 0x3F800000u;
    icn->num_verts  = ICN_NUM_VERTS;

    /* Centered double-sided portrait plaque in PS2 OSDSYS space (1.0 = 4096) */
    const int16_t x0 = -7200, x1 = 7200;
    const int16_t y0 = -14400, y1 = 0; /* Y points down in OSDSYS; sits cleanly above pedestal */
    const int16_t zf =  256,  zb = -256;
    const int16_t u0 = 0,     u1 = 4096;
    const int16_t v0 = 0,     v1 = 4096;

    /* Front face (2 triangles, normal +Z) */
    const ps2_IcnVert v[ICN_NUM_VERTS] = {
        /* Front tri 0: TL, BL, TR */
        { x0, y0, zf, 4096,  0, 0,  4096, 0,  u0, v0,  128, 128, 128, 128 },
        { x0, y1, zf, 4096,  0, 0,  4096, 0,  u0, v1,  128, 128, 128, 128 },
        { x1, y0, zf, 4096,  0, 0,  4096, 0,  u1, v0,  128, 128, 128, 128 },
        /* Front tri 1: TR, BL, BR */
        { x1, y0, zf, 4096,  0, 0,  4096, 0,  u1, v0,  128, 128, 128, 128 },
        { x0, y1, zf, 4096,  0, 0,  4096, 0,  u0, v1,  128, 128, 128, 128 },
        { x1, y1, zf, 4096,  0, 0,  4096, 0,  u1, v1,  128, 128, 128, 128 },
        /* Back face (2 triangles, normal -Z, mirrored U so Bottles faces cleanly) */
        { x1, y0, zb, 4096,  0, 0, -4096, 0,  u0, v0,  128, 128, 128, 128 },
        { x1, y1, zb, 4096,  0, 0, -4096, 0,  u0, v1,  128, 128, 128, 128 },
        { x0, y0, zb, 4096,  0, 0, -4096, 0,  u1, v0,  128, 128, 128, 128 },
        { x0, y0, zb, 4096,  0, 0, -4096, 0,  u1, v0,  128, 128, 128, 128 },
        { x1, y1, zb, 4096,  0, 0, -4096, 0,  u0, v1,  128, 128, 128, 128 },
        { x0, y1, zb, 4096,  0, 0, -4096, 0,  u1, v1,  128, 128, 128, 128 },
    };
    memcpy(icn->verts, v, sizeof(v));

    icn->anim_id     = 1u;
    icn->frame_len   = 1u;
    icn->anim_speed  = 1.0f;
    icn->play_offset = 0u;
    icn->num_frames  = 1u;
    icn->shape_id    = 0u;
    icn->num_keys    = 1u;
    icn->key_time    = 0.0f;
    icn->key_val     = 1.0f;
}

static void build_icon_sys(mcIcon *sys) {
    /* Shift-JIS full-width "Banjo" (10B) + "Kazooie" (14B) */
    static const unsigned char sjis_title[] = {
        0x82, 0x61, /* B */ 0x82, 0x81, /* a */ 0x82, 0x8E, /* n */
        0x82, 0x8A, /* j */ 0x82, 0x8F, /* o */
        0x82, 0x6A, /* K */ 0x82, 0x81, /* a */ 0x82, 0x9A, /* z */
        0x82, 0x8F, /* o */ 0x82, 0x8F, /* o */ 0x82, 0x89, /* i */
        0x82, 0x85, /* e */
        0x00, 0x00
    };
    static const iconIVECTOR bg[4] = {
        { 0x20, 0x48, 0x80, 0x00 }, /* top-left: royal blue (0..0x80 range) */
        { 0x10, 0x28, 0x60, 0x00 }, /* top-right */
        { 0x80, 0x64, 0x10, 0x00 }, /* bottom-left: jiggy gold */
        { 0x40, 0x28, 0x08, 0x00 }, /* bottom-right */
    };
    static const iconFVECTOR light_dir[3] = {
        { 0.5f, 0.5f, 0.5f, 0.0f },
        { 0.0f, -0.4f, -0.1f, 0.0f },
        { -0.5f, -0.5f, 0.5f, 0.0f },
    };
    static const iconFVECTOR light_col[3] = {
        { 0.5f, 0.5f, 0.5f, 0.0f },
        { 0.4f, 0.4f, 0.4f, 0.0f },
        { 0.3f, 0.3f, 0.3f, 0.0f },
    };
    static const iconFVECTOR ambient = { 0.85f, 0.85f, 0.85f, 0.0f };

    memset(sys, 0, sizeof(*sys));
    memcpy(sys->head, "PS2D", 4);
    sys->nlOffset = 10; /* newline between "Banjo" and "Kazooie" */
    sys->trans = 0x60;
    memcpy(sys->bgCol, bg, sizeof(bg));
    memcpy(sys->lightDir, light_dir, sizeof(light_dir));
    memcpy(sys->lightCol, light_col, sizeof(light_col));
    memcpy(sys->lightAmbient, ambient, sizeof(ambient));
    memcpy(sys->title, sjis_title, sizeof(sjis_title));
    strcpy((char *)sys->view, "banjo.icn");
    strcpy((char *)sys->copy, "banjo.icn");
    strcpy((char *)sys->del,  "banjo.icn");
}

/* Populate icon.sys and banjo.icn buffers; returns 1 on success. */
int ps2_mc_build_bottles_icon(const void **out_sys, int *out_sys_sz,
                              const void **out_icn, int *out_icn_sz) {
    if (!build_bottles_texture(s_icn_buf.tex)) {
        return 0;
    }
    build_icon_geometry(&s_icn_buf);
    build_icon_sys(&s_icon_sys);
    *out_sys    = &s_icon_sys;
    *out_sys_sz = (int)sizeof(s_icon_sys);
    *out_icn    = &s_icn_buf;
    *out_icn_sz = (int)sizeof(s_icn_buf);
    return 1;
}
#endif
