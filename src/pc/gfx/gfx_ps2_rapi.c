#ifdef TARGET_PS2

#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <string.h>
#include <kernel.h>
#include <stdio.h>
#include <malloc.h>

#include <gsKit.h>
#include <gsInline.h>
#include <dmaKit.h>

/* [port] PS2: ultralib's <PR/gbi.h> pulls <PR/ultratypes.h> whose u32/s32
 * typedefs (long) conflict with ps2sdk's tamtypes.h (int). The rapi only
 * needs these GBI format constants — define them locally. */
#define G_IM_FMT_RGBA 0
#define G_IM_FMT_CI   2
#define G_IM_FMT_IA   3
#define G_IM_SIZ_4b   0
#define G_IM_SIZ_8b   1
#define G_IM_SIZ_16b  2
#define G_IM_SIZ_32b  3
#define G_TX_CLAMP    2
#define G_TX_MIRROR   (1 << 1)

#include "gfx_rendering_api.h"
#include "gfx_cc.h"
#include "../../ps2/ps2_prof.h"
#include "../../ps2/ps2_save_icon_img.h"

#define ALIGN(VAL_, ALIGNMENT_) (((VAL_) + ((ALIGNMENT_) - 1)) & ~((ALIGNMENT_) - 1))

#define MAX_TEXTURES 2048
#define TEXCACHE_SIZE (5 * 1024 * 1024)

// GS_SETREG_ALPHA(A, B, C, D, FIX)
// A = 0 = Cs
// B = 1 = Cd
// C = 0 = As
// D = 1 = Cd
// FIX =  128 (const alpha, unused)
// RGB = (A - B) * C + D = (Cs - Cd) * As + Cd -> normal blending, alpha 0-128
#define BMODE_BLEND GS_SETREG_ALPHA(0, 1, 0, 1, 128)

// A = 0 = Cs
// B = 2 = 0
// C = 1 = Ad
// D = 1 = Cd
// FIX =  128 (unused)
// RGB = (A - B) * C + D = Cs * Ad + Cd -> additive-ish blending
#define BMODE_ADD   GS_SETREG_ALPHA(0, 2, 1, 1, 128)

#define GS_SETREG_FOGCOL(R,G,B) \
    (u64)((R) & 0x000000FF) <<  0 | (u64)((G) & 0x000000FF) <<  8 | \
    (u64)((B) & 0x000000FF) << 16

extern GSGLOBAL *gs_global;

enum TexMode {
    TEXMODE_MODULATE,
    TEXMODE_DECAL,
    TEXMODE_REPLACE,
};

enum DrawFunc {
    DRAW_COL0,
    DRAW_COL0_FOG,
    DRAW_TEX0,
    DRAW_TEX0_FOG,
    DRAW_TEX0_COL0,
    DRAW_TEX0_COL0_FOG,
    DRAW_TEX0_COL0_DECAL,
    DRAW_TEX0_COL0_TEXA,
    DRAW_TEX0_ALPHA0,
    DRAW_TEX0_COL0_COL1,
    DRAW_TEX0_TEX1_COL0,
};

typedef union TexCoord { 
    struct {
        float s, t;
    };
    u64 word;
} __attribute__((packed, aligned(8))) TexCoord;

typedef union ColorQ {
    struct {
        u8 r, g, b, a;
        float q;
    };
    u32 rgba;
    u64 word;
} __attribute__((packed, aligned(8))) ColorQ;

struct ShaderProgram {
    uint32_t shader_id;
    uint8_t num_inputs;
    bool used_textures[2];
    bool use_alpha;
    bool use_fog;
    bool alpha_test;
    enum TexMode tex_mode;
    enum DrawFunc draw_fn;
};

struct Texture {
    GSTEXTURE tex;
    uint32_t clamp_s;
    uint32_t clamp_t;
    uint32_t vram_gen;
    uint8_t vram_bank;
};

struct Viewport {
    float x, cy;
    float y, cx;
    float w, hw;
    float h, hh;
};

struct Clip {
    int x0;
    int y0;
    int x1;
    int y1;
};

#define MAX_SHADER_PROGRAMS 256
static struct ShaderProgram shader_program_pool[MAX_SHADER_PROGRAMS];
static uint16_t shader_program_pool_size;
static struct ShaderProgram *cur_shader;

static uint8_t *tex_cache;
static uint8_t *tex_cache_ptr;
static uint8_t *tex_cache_end;

static struct Texture tex_pool[MAX_TEXTURES];
static uint32_t tex_pool_size;

static struct Texture *cur_tex[2];
static struct Texture *last_tex;

static struct Clip r_clip;
static struct Viewport r_view;

static bool z_test = false;
static bool z_mask = true;
static bool z_decal = false;
static float z_offset = 0.f;

static bool a_test = false;
static bool do_blend = false;
static bool s_gskit_dirty = false;

static const uint64_t c_white = GS_SETREG_RGBAQ(0x80, 0x80, 0x80, 0x80, 0x00);
static const uint64_t c_black = GS_SETREG_RGBAQ(0x00, 0x00, 0x00, 0x80, 0x00);

static inline float fclamp(const float v, const float min, const float max) {
    return (v < min) ? min : (v > max) ? max : v;
}

static bool gfx_ps2_z_is_from_0_to_1(void) {
    return true;
}

static void gfx_ps2_unload_shader(struct ShaderProgram *old_prg) {

}

static void gfx_ps2_load_shader(struct ShaderProgram *new_prg) {
    cur_shader = new_prg;
    a_test = cur_shader->alpha_test; // remember this for next clear
}

static struct ShaderProgram *gfx_ps2_create_and_load_new_shader(uint32_t shader_id) {
    struct CCFeatures ccf;
    gfx_cc_get_features(shader_id, &ccf);
#ifdef TARGET_PS2
    {   /* [port] PS2 flat-shading milestone mirror (see ps2_gfx_flat_shading in
         * gfx_pc.c): no textures, at least one colour input, so the vertex
         * layout and the draw path agree with gfx_pc's flat path. */
        extern int ps2_gfx_flat_shading;
        if (ps2_gfx_flat_shading) {
            ccf.used_textures[0] = false;
            ccf.used_textures[1] = false;
            if (ccf.num_inputs < 1) ccf.num_inputs = 1;
        }
    }
#endif

    if (shader_program_pool_size >= MAX_SHADER_PROGRAMS) {
        shader_program_pool_size = MAX_SHADER_PROGRAMS - 1;
    }
    struct ShaderProgram *prg = &shader_program_pool[shader_program_pool_size++];
    prg->shader_id = shader_id;
    prg->num_inputs = ccf.num_inputs;
    prg->used_textures[0] = ccf.used_textures[0];
    prg->used_textures[1] = ccf.used_textures[1];
    prg->use_alpha = ccf.opt_alpha;
    prg->use_fog = ccf.opt_fog;
    prg->alpha_test = ccf.opt_texture_edge;

    if (shader_id == 0x01200A00 || shader_id == 0x0000038D || shader_id == 0x0120038D)
        prg->tex_mode = TEXMODE_DECAL;
    else if (shader_id == 0x01A00045)
        prg->tex_mode = TEXMODE_REPLACE;
    else
        prg->tex_mode = TEXMODE_MODULATE;

    if (prg->used_textures[0]) {
        if (prg->num_inputs) {
            bool rgb_uses_input = false;
            for (int ci = 0; ci < 4; ci++) {
                if (ccf.c[0][ci] >= SHADER_INPUT_1 && ccf.c[0][ci] <= SHADER_INPUT_4) {
                    rgb_uses_input = true;
                    break;
                }
            }
            if (prg->used_textures[1])
                prg->draw_fn = DRAW_TEX0_TEX1_COL0;
            else if (prg->tex_mode == TEXMODE_REPLACE)
                prg->draw_fn = DRAW_TEX0_COL0_TEXA;
            else if (prg->tex_mode == TEXMODE_DECAL)
                prg->draw_fn = DRAW_TEX0_COL0_DECAL;
            else if (!rgb_uses_input && prg->num_inputs == 1 && !prg->use_fog)
                prg->draw_fn = DRAW_TEX0_ALPHA0;
            else if (prg->num_inputs > 1)
                prg->draw_fn = DRAW_TEX0_COL0_COL1;
            else
                prg->draw_fn = prg->use_fog ? DRAW_TEX0_COL0_FOG : DRAW_TEX0_COL0;
        } else {
            prg->draw_fn = prg->use_fog ? DRAW_TEX0_FOG : DRAW_TEX0;
        }
    } else if (prg->num_inputs) {
        prg->draw_fn = prg->use_fog ? DRAW_COL0_FOG : DRAW_COL0;
    }

    gfx_ps2_load_shader(prg);

    return prg;
}

static struct ShaderProgram *gfx_ps2_lookup_shader(uint32_t shader_id) {
    for (size_t i = 0; i < shader_program_pool_size; i++) {
        if (shader_program_pool[i].shader_id == shader_id) {
            return &shader_program_pool[i];
        }
    }
    return NULL;
}

static void gfx_ps2_shader_get_info(struct ShaderProgram *prg, uint8_t *num_inputs, bool used_textures[2]) {
    *num_inputs = prg->num_inputs;
    used_textures[0] = prg->used_textures[0];
    used_textures[1] = prg->used_textures[1];
}


static uint32_t gfx_ps2_new_texture(void) {
    const uint32_t tid = tex_pool_size++;

    struct Texture *tex = tex_pool + tid;

    if (cur_tex[0] == tex) cur_tex[0] = NULL;
    if (cur_tex[1] == tex) cur_tex[1] = NULL;
    if (last_tex == tex) last_tex = NULL;

    tex->tex.Mem = NULL;
    tex->tex.Clut = NULL;
    tex->tex.Vram = 0;
    tex->tex.VramClut = 0;
    tex->tex.ClutPSM = 0;
    tex->vram_gen = 0;
    tex->vram_bank = 0;

    return tid;
}

static void gfx_ps2_select_texture(int tile, uint32_t texture_id) {
    cur_tex[tile] = last_tex = tex_pool + texture_id;
}

static void gfx_ps2_upload_texture_ext(const uint8_t *buf, int width, int height, int fmt, int bpp, const uint8_t *pal) {
    ps2_prof_note_tex_upload();

    last_tex->tex.Width = width;
    last_tex->tex.Height = height;
    last_tex->tex.Filter = GS_FILTER_NEAREST;
    last_tex->tex.Clut = NULL;
    last_tex->tex.Vram = 0;
    last_tex->tex.VramClut = 0;
    last_tex->tex.ClutPSM = 0;
    last_tex->tex.ClutStorageMode = GS_CLUT_STORAGE_CSM1;
    last_tex->vram_gen = 0;
    last_tex->vram_bank = 0;

    uint32_t clut_size = 0;
    if (fmt == G_IM_FMT_RGBA && bpp == G_IM_SIZ_16b) {
        last_tex->tex.PSM = GS_PSM_CT16; // RGBA5551
    } else if (fmt == G_IM_FMT_RGBA && bpp == G_IM_SIZ_32b) {
        last_tex->tex.PSM = GS_PSM_CT32; // RGBA8888
    } else if (fmt == G_IM_FMT_CI && bpp == G_IM_SIZ_4b && pal != NULL) {
        last_tex->tex.PSM = GS_PSM_T4;
        last_tex->tex.ClutPSM = GS_PSM_CT16;
        clut_size = 16 * 2; // 32 bytes
    } else if (fmt == G_IM_FMT_CI && bpp == G_IM_SIZ_8b && pal != NULL) {
        last_tex->tex.PSM = GS_PSM_T8;
        last_tex->tex.ClutPSM = GS_PSM_CT16;
        clut_size = 256 * 2; // 512 bytes
    } else {
        last_tex->tex.PSM = GS_PSM_CT32;
    }

    const uint32_t in_size = gsKit_texture_size_ee(width, height, last_tex->tex.PSM);
    // DMA has to copy from a 128-aligned address; cache base is 128-aligned, so we just align size to 128
    const uint32_t aligned_size = ALIGN(in_size, 128);
    const uint32_t aligned_clut = clut_size ? ALIGN(clut_size, 128) : 0;

    if (tex_cache_ptr + aligned_size + aligned_clut > tex_cache_end) {
        printf("gfx_ps2_upload_texture_ext(%p, %d, %d, %d, %d, %p): out of cache space!\n", buf, width, height, fmt, bpp, pal);
        tex_cache_ptr = tex_cache; // whatever, just continue from start
    }

    last_tex->tex.Mem = (void *)tex_cache_ptr;
    tex_cache_ptr += aligned_size;
    memcpy(last_tex->tex.Mem, buf, in_size);
    SyncDCache(last_tex->tex.Mem, (u8 *)last_tex->tex.Mem + aligned_size);

    if (clut_size) {
        last_tex->tex.Clut = (void *)tex_cache_ptr;
        tex_cache_ptr += aligned_clut;
        memcpy(last_tex->tex.Clut, pal, clut_size);
        SyncDCache(last_tex->tex.Clut, (u8 *)last_tex->tex.Clut + aligned_clut);
    }
}

static void gfx_ps2_upload_texture(const uint8_t *rgba32_buf, int width, int height) {
    gfx_ps2_upload_texture_ext(rgba32_buf, width, height, G_IM_FMT_RGBA, G_IM_SIZ_32b, NULL);
}

bool gfx_ps2_tex_cache_near_full(void) {
    return (tex_cache_ptr + (128u * 1024u) >= tex_cache_end);
}

static void vu1_invalidate_gs_cache(void);
/* 2-bank ping-pong VRAM texture allocator:
 * Splitting the ~2.36 MiB texture region into two ~1.18 MiB banks keeps half
 * of resident textures hot across wraps instead of evicting 100% at once. */
static u32 s_vram_bank_base[2] = { 0, 0 };
static u32 s_vram_bank_end[2]  = { 0, 0 };
static u32 s_vram_bank_cur[2]  = { 0, 0 };
static u32 s_vram_bank_gen[2]  = { 1, 1 };
static u32 s_vram_active_bank  = 0;
static const u32 s_vram_end = 4u * 1024u * 1024u;

void gfx_ps2_stream_flush(void);

static void gfx_ps2_flush_textures(void) {
    gfx_ps2_stream_flush();
    ps2_prof_note_tex_flush();
    /* Flush any in-flight VU1/PATH1 and queued PATH3 GS draws before
     * resetting the texture pool and EE texture cache. */
    while (*(volatile u32 *)0x10009000u & 0x100u) { }
    gsKit_queue_exec(gs_global);
    gsKit_queue_reset(gs_global->Os_Queue);
    dmaKit_wait(DMA_CHANNEL_GIF, 0);
    s_gskit_dirty = false;
    vu1_invalidate_gs_cache();
    cur_tex[0] = cur_tex[1] = NULL;
    last_tex = NULL;
    for (uint32_t i = 0; i < tex_pool_size; i++) {
        tex_pool[i].tex.Mem = NULL;
        tex_pool[i].tex.Clut = NULL;
        tex_pool[i].tex.Vram = 0;
        tex_pool[i].tex.VramClut = 0;
        tex_pool[i].vram_gen = 0;
        tex_pool[i].vram_bank = 0;
    }
    for (int b = 0; b < 2; b++) {
        s_vram_bank_gen[b]++;
        if (s_vram_bank_gen[b] == 0) s_vram_bank_gen[b] = 1;
        s_vram_bank_cur[b] = s_vram_bank_base[b];
    }
    s_vram_active_bank = 0;
    tex_pool_size = 0; // return to start of pool, new_texture will handle the rest
    tex_cache_ptr = tex_cache; // reset texture cache as well
}

static inline uint32_t cm_to_ps2(const uint32_t val) {
    return (val & G_TX_CLAMP) ? GS_CMODE_CLAMP : GS_CMODE_REPEAT;
}

static void gfx_ps2_set_sampler_parameters(int tile, bool linear_filter, uint32_t cms, uint32_t cmt) {
    if (!cur_tex[tile]) return;
    cur_tex[tile]->tex.Filter = linear_filter ? GS_FILTER_LINEAR : GS_FILTER_NEAREST;
    cur_tex[tile]->clamp_s = cm_to_ps2(cms);
    cur_tex[tile]->clamp_t = cm_to_ps2(cmt);
}

static inline void draw_apply_zmask(const bool mask) {
    u64 *p_data = gsKit_heap_alloc(gs_global, 1, 16, GIF_AD);

    *p_data++ = GIF_TAG_AD(1);
    *p_data++ = GIF_AD;

    *p_data++ = GS_SETREG_ZBUF_1(gs_global->ZBuffer / 8192, gs_global->PSMZ, mask);
    *p_data++ = GS_ZBUF_1 + gs_global->PrimContext;
    s_gskit_dirty = true;
}

static void gfx_ps2_set_depth_test(bool depth_test) {
    z_test = depth_test;
}

static void gfx_ps2_set_depth_mask(bool z_upd) {
    z_mask = !z_upd;
}

#define PS2_Z_MAX 65530.0f

static void gfx_ps2_set_zmode_decal(bool zmode_decal) {
    z_decal = zmode_decal;
    z_offset = z_decal ? 4.f : 0.f;
}

static void gfx_ps2_set_viewport(int x, int y, int width, int height) {
    r_view.x = x;
    r_view.y = y;
    r_view.w = width;
    r_view.h = height;
    r_view.hw = r_view.w * 0.5f;
    r_view.hh = r_view.h * 0.5f;
    r_view.cx = r_view.x + r_view.hw;
    r_view.cy = r_view.y + r_view.hh;
}

static int s_last_sc_x0 = -1, s_last_sc_y0 = -1, s_last_sc_x1 = -1, s_last_sc_y1 = -1;
static u32 s_last_fog_rgb = 0xFFFFFFFFu;

static inline void draw_set_scissor(const int x0, const int y0, const int x1, const int y1) {
    if (x0 == s_last_sc_x0 && y0 == s_last_sc_y0 && x1 == s_last_sc_x1 && y1 == s_last_sc_y1) {
        return;
    }
    s_last_sc_x0 = x0; s_last_sc_y0 = y0; s_last_sc_x1 = x1; s_last_sc_y1 = y1;
    u64 *p_data = gsKit_heap_alloc(gs_global, 1, 16, GIF_AD);

    *p_data++ = GIF_TAG_AD(1);
    *p_data++ = GIF_AD;

    *p_data++ = GS_SETREG_SCISSOR_1(x0, x1, y0, y1);
    *p_data++ = GS_SCISSOR_1 + gs_global->PrimContext;
    s_gskit_dirty = true;
}

static u64 s_vu1_scissor_reg = 0;
static u64 s_vu1_fogcol_reg = 0;

static void gfx_ps2_set_scissor(int x, int y, int width, int height) {
    r_clip.x0 = x;
    r_clip.y0 = gs_global->Height - y - height;
    r_clip.x1 = r_clip.x0 + width - 1;
    r_clip.y1 = r_clip.y0 + height - 1;
    s_vu1_scissor_reg = GS_SETREG_SCISSOR_1(r_clip.x0, r_clip.x1, r_clip.y0, r_clip.y1);
}

static inline void draw_set_blendmode(const u64 blend) {
    gs_global->PrimAlphaEnable = !!blend;
    gs_global->PrimAlpha = blend;
    gs_global->PABE = 0;

    u64 *p_data = gsKit_heap_alloc(gs_global, 1, 16, GIF_AD);

    *p_data++ = GIF_TAG_AD(1);
    *p_data++ = GIF_AD;

    *p_data++ = gs_global->PrimAlpha;
    *p_data++ = GS_ALPHA_1 + gs_global->PrimContext;
    s_gskit_dirty = true;
}

static void gfx_ps2_set_use_alpha(bool use_alpha) {
    do_blend = use_alpha;
    gs_global->PrimAlphaEnable = do_blend;
    gs_global->PrimAlpha = do_blend ? BMODE_BLEND : 0;
    gs_global->PABE = 0;
}

static void gfx_ps2_set_fog_color(const uint8_t r, const uint8_t g, const uint8_t b) {
    s_vu1_fogcol_reg = GS_SETREG_FOGCOL(r, g, b);
}

static inline void viewport_transform(float *v) {
    v[0] = v[0] *  r_view.hw + r_view.cx;
    v[1] = v[1] * -r_view.hh + r_view.cy;
    v[2] = fclamp((1.0f - v[2]) * PS2_Z_MAX + z_offset, 0.f, PS2_Z_MAX);
}

// these are exactly the same as their regular varieties, but the mapping type is set to ST (UV / w)

#define GIF_TAG_TRIANGLE_GORAUD_TEXTURED_ST_REGS(ctx) \
    ((u64)(GS_TEX0_1 + ctx) << 0 ) | \
    ((u64)(GS_PRIM)         << 4 ) | \
    ((u64)(GS_RGBAQ)        << 8 ) | \
    ((u64)(GS_ST)           << 12) | \
    ((u64)(GS_XYZ2)         << 16) | \
    ((u64)(GS_RGBAQ)        << 20) | \
    ((u64)(GS_ST)           << 24) | \
    ((u64)(GS_XYZ2)         << 28) | \
    ((u64)(GS_RGBAQ)        << 32) | \
    ((u64)(GS_ST)           << 36) | \
    ((u64)(GS_XYZ2)         << 40) | \
    ((u64)(GIF_NOP)         << 44)


#define GIF_TAG_TRIANGLE_GORAUD_TEXTURED_ST_FOG_REGS(ctx) \
    ((u64)(GS_TEX0_1 + ctx) << 0 ) | \
    ((u64)(GS_PRIM)         << 4 ) | \
    ((u64)(GS_RGBAQ)        << 8 ) | \
    ((u64)(GS_ST)           << 12) | \
    ((u64)(GS_XYZF2)        << 16) | \
    ((u64)(GS_RGBAQ)        << 20) | \
    ((u64)(GS_ST)           << 24) | \
    ((u64)(GS_XYZF2)        << 28) | \
    ((u64)(GS_RGBAQ)        << 32) | \
    ((u64)(GS_ST)           << 36) | \
    ((u64)(GS_XYZF2)        << 40) | \
    ((u64)(GIF_NOP)         << 44)

// this is the same as the TRIANGLE_GORAUD primitive, but with XYZF

#define GIF_TAG_TRIANGLE_GOURAUD_FOG_REGS \
    ((u64)(GS_PRIM)  << 0)  | \
    ((u64)(GS_RGBAQ) << 4)  | \
    ((u64)(GS_XYZF2) << 8)  | \
    ((u64)(GS_RGBAQ) << 12) | \
    ((u64)(GS_XYZF2) << 16) | \
    ((u64)(GS_RGBAQ) << 20) | \
    ((u64)(GS_XYZF2) << 24) | \
    ((u64)(GIF_NOP)  << 28)

static inline u32 lzw(u32 val) {
    u32 res;
    __asm__ __volatile__ ("   plzcw   %0, %1    " : "=r" (res) : "r" (val));
    return(res);
}

static inline void gsKit_set_tw_th(const GSTEXTURE *Texture, int *tw, int *th) {
    *tw = 31 - (lzw(Texture->Width) + 1);
    if(Texture->Width > (1<<*tw))
        (*tw)++;

    *th = 31 - (lzw(Texture->Height) + 1);
    if(Texture->Height > (1<<*th))
        (*th)++;
}


static void gsKit_prim_triangle_goraud_texture_3d_st(
    GSGLOBAL *gsGlobal, GSTEXTURE *Texture,
    float x1, float y1, int iz1, float u1, float v1,
    float x2, float y2, int iz2, float u2, float v2,
    float x3, float y3, int iz3, float u3, float v3,
    u64 color1, u64 color2, u64 color3
) {
    gsKit_set_texfilter(gsGlobal, Texture->Filter);
    u64* p_store;
    u64* p_data;
    const int qsize = 6;
    const int bsize = 96;

    int tw, th;
    gsKit_set_tw_th(Texture, &tw, &th);

    int ix1 = gsKit_float_to_int_x(gsGlobal, x1);
    int ix2 = gsKit_float_to_int_x(gsGlobal, x2);
    int ix3 = gsKit_float_to_int_x(gsGlobal, x3);
    int iy1 = gsKit_float_to_int_y(gsGlobal, y1);
    int iy2 = gsKit_float_to_int_y(gsGlobal, y2);
    int iy3 = gsKit_float_to_int_y(gsGlobal, y3);

    TexCoord st1 = (TexCoord) { { u1, v1 } };
    TexCoord st2 = (TexCoord) { { u2, v2 } };
    TexCoord st3 = (TexCoord) { { u3, v3 } };

    p_store = p_data = gsKit_heap_alloc(gsGlobal, qsize, bsize, GSKIT_GIF_PRIM_TRIANGLE_TEXTURED);

    *p_data++ = GIF_TAG_TRIANGLE_GORAUD_TEXTURED(0);
    *p_data++ = GIF_TAG_TRIANGLE_GORAUD_TEXTURED_ST_REGS(gsGlobal->PrimContext);

    const int replace = 0; // cur_shader->tex_mode == TEXMODE_REPLACE;
    const int alpha = 1; /* Always use GS_TCC_RGBA so alpha-test and alpha-blend both read texture alpha */

    if (Texture->VramClut == 0) {
        *p_data++ = GS_SETREG_TEX0(Texture->Vram/256, Texture->TBW, Texture->PSM,
            tw, th, alpha, replace,
            0, 0, 0, 0, GS_CLUT_STOREMODE_NOLOAD);
    } else {
        *p_data++ = GS_SETREG_TEX0(Texture->Vram/256, Texture->TBW, Texture->PSM,
            tw, th, alpha, replace,
            Texture->VramClut/256, Texture->ClutPSM, 0, 0, GS_CLUT_STOREMODE_LOAD);
    }

    *p_data++ = GS_SETREG_PRIM( GS_PRIM_PRIM_TRIANGLE, 1, 1, gsGlobal->PrimFogEnable,
                gsGlobal->PrimAlphaEnable, gsGlobal->PrimAAEnable,
                0, gsGlobal->PrimContext, 0);


    *p_data++ = color1;
    *p_data++ = st1.word;
    *p_data++ = GS_SETREG_XYZ2( ix1, iy1, iz1 );

    *p_data++ = color2;
    *p_data++ = st2.word;
    *p_data++ = GS_SETREG_XYZ2( ix2, iy2, iz2 );

    *p_data++ = color3;
    *p_data++ = st3.word;
    *p_data++ = GS_SETREG_XYZ2( ix3, iy3, iz3 );
}

static void gsKit_prim_triangle_gouraud_3d_fog(
    GSGLOBAL *gsGlobal, float x1, float y1, int iz1,
    float x2, float y2, int iz2,
    float x3, float y3, int iz3,
    u64 color1, u64 color2, u64 color3,
    u8 fog1, u8 fog2, u8 fog3
) {
    u64* p_store;
    u64* p_data;
    const int qsize = 4;
    const int bsize = 64;

    int ix1 = gsKit_float_to_int_x(gsGlobal, x1);
    int iy1 = gsKit_float_to_int_y(gsGlobal, y1);

    int ix2 = gsKit_float_to_int_x(gsGlobal, x2);
    int iy2 = gsKit_float_to_int_y(gsGlobal, y2);

    int ix3 = gsKit_float_to_int_x(gsGlobal, x3);
    int iy3 = gsKit_float_to_int_y(gsGlobal, y3);

    p_store = p_data = gsKit_heap_alloc(gsGlobal, qsize, bsize, GSKIT_GIF_PRIM_TRIANGLE_GOURAUD);

    if (p_store == gsGlobal->CurQueue->last_tag) {
        *p_data++ = GIF_TAG_TRIANGLE_GOURAUD(0);
        *p_data++ = GIF_TAG_TRIANGLE_GOURAUD_FOG_REGS;
    }

    *p_data++ = GS_SETREG_PRIM( GS_PRIM_PRIM_TRIANGLE, 1, 0, gsGlobal->PrimFogEnable,
                gsGlobal->PrimAlphaEnable, gsGlobal->PrimAAEnable,
                0, gsGlobal->PrimContext, 0) ;

    *p_data++ = color1;
    *p_data++ = GS_SETREG_XYZF2(ix1, iy1, iz1, fog1);

    *p_data++ = color2;
    *p_data++ = GS_SETREG_XYZF2(ix2, iy2, iz2, fog2);

    *p_data++ = color3;
    *p_data++ = GS_SETREG_XYZF2(ix3, iy3, iz3, fog3);
}

static void gsKit_prim_triangle_goraud_texture_3d_st_fog(
    GSGLOBAL *gsGlobal, GSTEXTURE *Texture,
    float x1, float y1, int iz1, float u1, float v1,
    float x2, float y2, int iz2, float u2, float v2,
    float x3, float y3, int iz3, float u3, float v3,
    u64 color1, u64 color2, u64 color3,
    u8 fog1, u8 fog2, u8 fog3
) {
    gsKit_set_texfilter(gsGlobal, Texture->Filter);
    u64* p_store;
    u64* p_data;
    int qsize = 6;
    int bsize = 96;

    int tw, th;
    gsKit_set_tw_th(Texture, &tw, &th);

    int ix1 = gsKit_float_to_int_x(gsGlobal, x1);
    int ix2 = gsKit_float_to_int_x(gsGlobal, x2);
    int ix3 = gsKit_float_to_int_x(gsGlobal, x3);
    int iy1 = gsKit_float_to_int_y(gsGlobal, y1);
    int iy2 = gsKit_float_to_int_y(gsGlobal, y2);
    int iy3 = gsKit_float_to_int_y(gsGlobal, y3);

    TexCoord st1 = (TexCoord) { { u1, v1 } };
    TexCoord st2 = (TexCoord) { { u2, v2 } };
    TexCoord st3 = (TexCoord) { { u3, v3 } };

    p_store = p_data = gsKit_heap_alloc(gsGlobal, qsize, bsize, GSKIT_GIF_PRIM_TRIANGLE_TEXTURED);

    *p_data++ = GIF_TAG_TRIANGLE_GORAUD_TEXTURED(0);
    *p_data++ = GIF_TAG_TRIANGLE_GORAUD_TEXTURED_ST_FOG_REGS(gsGlobal->PrimContext);

    const int replace = 0; // cur_shader->tex_mode == TEXMODE_REPLACE;
    const int alpha = 1; /* Always use GS_TCC_RGBA so alpha-test and alpha-blend both read texture alpha */

    if (Texture->VramClut == 0) {
        *p_data++ = GS_SETREG_TEX0(Texture->Vram/256, Texture->TBW, Texture->PSM,
            tw, th, alpha, replace,
            0, 0, 0, 0, GS_CLUT_STOREMODE_NOLOAD);
    } else {
        *p_data++ = GS_SETREG_TEX0(Texture->Vram/256, Texture->TBW, Texture->PSM,
            tw, th, alpha, replace,
            Texture->VramClut/256, Texture->ClutPSM, 0, 0, GS_CLUT_STOREMODE_LOAD);
    }

    *p_data++ = GS_SETREG_PRIM( GS_PRIM_PRIM_TRIANGLE, 1, 1, gsGlobal->PrimFogEnable,
                gsGlobal->PrimAlphaEnable, gsGlobal->PrimAAEnable,
                0, gsGlobal->PrimContext, 0);


    *p_data++ = color1;
    *p_data++ = st1.word;
    *p_data++ = GS_SETREG_XYZF2( ix1, iy1, iz1, fog1 );

    *p_data++ = color2;
    *p_data++ = st2.word;
    *p_data++ = GS_SETREG_XYZF2( ix2, iy2, iz2, fog2 );

    *p_data++ = color3;
    *p_data++ = st3.word;
    *p_data++ = GS_SETREG_XYZF2( ix3, iy3, iz3, fog3 );
}

static inline void draw_update_env(const bool atest, const int ztest, const bool fog) {
    if (atest) {
        gs_global->Test->ATE = 1;
        gs_global->Test->ATST = 6; // ATEST_METHOD_GREATER
        gs_global->Test->AREF = 0x40;
    } else if (do_blend) {
        /* Discard alpha == 0 pixels during blended draws so invisible objects
         * (ENV_A = 0) and transparent texture edges never write to Z and punch
         * holes in geometry behind them. */
        gs_global->Test->ATE = 1;
        gs_global->Test->ATST = 6; // ATEST_METHOD_GREATER
        gs_global->Test->AREF = 0x00;
    } else {
        gs_global->Test->ATE = 0;
        gs_global->Test->ATST = 1; // ATEST_METHOD_ALLPASS
    }

    gs_global->Test->ZTST = ztest; // 1 is ALLPASS, 2 is GREATER
    gs_global->PrimFogEnable = fog;

    u64 *p_data = gsKit_heap_alloc(gs_global, 1, 16, GIF_AD);

    *p_data++ = GIF_TAG_AD(1);
    *p_data++ = GIF_AD;

    *p_data++ = GS_SETREG_TEST(
        gs_global->Test->ATE,  gs_global->Test->ATST,
        gs_global->Test->AREF, gs_global->Test->AFAIL,
        gs_global->Test->DATE, gs_global->Test->DATM,
        gs_global->Test->ZTE,  gs_global->Test->ZTST
    );
    *p_data++ = GS_TEST_1 + gs_global->PrimContext;
}

static inline void vu1_dma_wait(void);

static void draw_clear(const u64 color) {
    /* Ensure any prior frame's async VU1 DMA finished before PATH3 clear */
    vu1_dma_wait();
    const bool eff_zmask = z_mask || !z_test;
    const bool old_tests = z_test || a_test;

    if (eff_zmask) draw_apply_zmask(false); // write Z=0 on clear
    if (old_tests) draw_update_env(0, 1, false); // no alpha test, zpass=ALWAYS, no fog
    if (r_clip.x0 || r_clip.y0) draw_set_scissor(0, 0, gs_global->Width - 1, gs_global->Height - 1); // clear whole screen

    u8 strips = gs_global->Width >> 6;
    const u8 remain = gs_global->Width & 63;

    u32 pos = 0;

    strips++;
    while (strips--) {
        gsKit_prim_sprite(gs_global, pos, 0, pos + 64, gs_global->Height, 0, color);
        pos += 64;
    }

    if (remain)
        gsKit_prim_sprite(gs_global, pos, 0, remain + pos, gs_global->Height, 0, color);

    if (eff_zmask) draw_apply_zmask(true); // restore Z mask
    if (old_tests) draw_update_env(a_test, z_test + (z_test && z_decal) + 1, false); // restore old tests
    if (r_clip.x0 || r_clip.y0) draw_set_scissor(r_clip.x0, r_clip.y0, r_clip.x1, r_clip.y1); // restore clip
}

static void draw_set_clamp(const struct Texture *t) {
    const int w = t->tex.Width;
    const int h = t->tex.Height;
    const int npot_w = (w > 0) && ((w & (w - 1)) != 0);
    const int npot_h = (h > 0) && ((h & (h - 1)) != 0);

    gs_global->Clamp->WMS  = npot_w ? GS_CMODE_REGION_CLAMP : t->clamp_s;
    gs_global->Clamp->MINU = 0;
    gs_global->Clamp->MAXU = npot_w ? (u32)(w - 1) : 0;

    gs_global->Clamp->WMT  = npot_h ? GS_CMODE_REGION_CLAMP : t->clamp_t;
    gs_global->Clamp->MINV = 0;
    gs_global->Clamp->MAXV = npot_h ? (u32)(h - 1) : 0;

    u64 *p_data = gsKit_heap_alloc(gs_global, 1, 16, GIF_AD);

    *p_data++ = GIF_TAG_AD(1);
    *p_data++ = GIF_AD;

    *p_data++ = GS_SETREG_CLAMP(
        gs_global->Clamp->WMS, gs_global->Clamp->WMT,
        gs_global->Clamp->MINU, gs_global->Clamp->MAXU,
        gs_global->Clamp->MINV, gs_global->Clamp->MAXV
    );

    *p_data++ = GS_CLAMP_1 + gs_global->PrimContext;
}

static inline void draw_triangles_tex_col(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    const int cofs = 6;
    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.rgba = ((u32 *)v0)[cofs]; c0.q = v0[3];
        c1.rgba = ((u32 *)v1)[cofs]; c1.q = v1[3];
        c2.rgba = ((u32 *)v2)[cofs]; c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word
        );
    }
}

static inline void draw_triangles_tex_col_fog(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    const int cofs = 7;
    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.rgba = ((u32 *)v0)[cofs]; c0.q = v0[3];
        c1.rgba = ((u32 *)v1)[cofs]; c1.q = v1[3];
        c2.rgba = ((u32 *)v2)[cofs]; c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st_fog(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word,
            v0[6], v1[6], v2[6]
        );
    }
}

static inline void draw_triangles_tex_col_texalpha(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    ColorQ c0 = (ColorQ) { { 0x00, 0x00, 0x00, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x00, 0x00, 0x00, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x00, 0x00, 0x00, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    const int cofs = 6;
    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.rgba = ((u32 *)v0)[cofs]; c0.a = 0x80; c0.q = v0[3];
        c1.rgba = ((u32 *)v1)[cofs]; c1.a = 0x80; c1.q = v1[3];
        c2.rgba = ((u32 *)v2)[cofs]; c2.a = 0x80; c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word
        );
    }
}

static inline void draw_triangles_col(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride, const size_t rgba_add) {
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    const int cofs = 4 + rgba_add;
    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.rgba = ((u32 *)v0)[cofs]; c0.q = v0[3];
        c1.rgba = ((u32 *)v1)[cofs]; c1.q = v1[3];
        c2.rgba = ((u32 *)v2)[cofs]; c2.q = v2[3];
        {   /* [port] PS2 flat milestone: keep the computed RGB but force an
             * opaque alpha. BK's alpha normally comes from the texture
             * combiner (which does not exist yet), so the shade's own alpha is
             * 0 and every prim would blend to nothing. */
            extern int ps2_gfx_flat_shading;
            if (ps2_gfx_flat_shading) {
                u32 r0 = c0.rgba & 0x00FFFFFFu, r1 = c1.rgba & 0x00FFFFFFu, r2 = c2.rgba & 0x00FFFFFFu;
                c0.rgba = r0 | 0x80000000u;
                c1.rgba = r1 | 0x80000000u;
                c2.rgba = r2 | 0x80000000u;
            }
        }
        gsKit_prim_triangle_gouraud_3d(
            gs_global,
            v0[0], v0[1], v0[2],
            v1[0], v1[1], v1[2],
            v2[0], v2[1], v2[2],
            c0.word, c1.word, c2.word
        );
    }
}

static inline void draw_triangles_col_fog(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride, const size_t rgba_add) {
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    const int cofs = 5 + rgba_add;
    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.rgba = ((u32 *)v0)[cofs]; c0.q = v0[3];
        c1.rgba = ((u32 *)v1)[cofs]; c1.q = v1[3];
        c2.rgba = ((u32 *)v2)[cofs]; c2.q = v2[3];
        gsKit_prim_triangle_gouraud_3d_fog(
            gs_global,
            v0[0], v0[1], v0[2],
            v1[0], v1[1], v1[2],
            v2[0], v2[1], v2[2],
            c0.word, c1.word, c2.word,
            v0[4], v1[4], v2[4]
        );
    }
}

static void draw_triangles_tex(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.q = v0[3];
        c1.q = v1[3];
        c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word
        );
    }
}

static void draw_triangles_tex_fog(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        c0.q = v0[3];
        c1.q = v1[3];
        c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st_fog(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word,
            v0[6], v1[6], v2[6]
        );
    }
}

static void draw_triangles_tex_col_decal(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    // draw color base, color offset is 2 because we skip UVs
    draw_triangles_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 2);

    // alpha test on, blending on, ztest to GEQUAL
    const bool old_blend = do_blend;
    if (!old_blend) gfx_ps2_set_use_alpha(true);
    draw_update_env(a_test, 2, cur_shader->use_fog);

    // draw texture with blending on top, don't need to transform this time

    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;
        v1 = v0 + vtx_stride;
        v2 = v1 + vtx_stride;
        c0.q = v0[3];
        c1.q = v1[3];
        c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word
        );
    }

    // restore old state
    if (!old_blend) gfx_ps2_set_use_alpha(false);
    draw_update_env(a_test, z_test + (z_test && z_decal) + 1, cur_shader->use_fog);
}

static void draw_triangles_tex_col_col(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    /* [port] PS2: BK's 2-input textured combiners (e.g. (TEXEL0 - PRIM)*ENV + PRIM
     * with PRIM=0, ENV=white) map INPUT_1=v0[6] (PRIM) and INPUT_2=v0[7] (ENV).
     * The upstream SM64 2-pass path drew v0[7] (white!) as an opaque base and
     * added TEXEL0 on top, turning every textured mesh solid white. Modulate
     * TEXEL0 by INPUT_2 (v0[7]) directly with normal blending. */
    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;           viewport_transform(v0);
        v1 = v0 + vtx_stride; viewport_transform(v1);
        v2 = v1 + vtx_stride; viewport_transform(v2);
        /* gfx_pc leaves num_inputs>=2 colors unhalved (0..255), but GS
         * TFX=MODULATE treats 0x80 as 1.0 (0xFF = 2x overexposure). Halve RGB. */
        u32 raw0 = ((u32 *)v0)[7];
        u32 raw1 = ((u32 *)v1)[7];
        u32 raw2 = ((u32 *)v2)[7];
        c0.rgba = (raw0 & 0xFF000000u) | ((raw0 >> 1) & 0x007F7F7Fu); c0.q = v0[3];
        c1.rgba = (raw1 & 0xFF000000u) | ((raw1 >> 1) & 0x007F7F7Fu); c1.q = v1[3];
        c2.rgba = (raw2 & 0xFF000000u) | ((raw2 >> 1) & 0x007F7F7Fu); c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st(
            gs_global, &cur_tex[0]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word
        );
    }
}

static void draw_triangles_tex_tex_col(float buf_vbo[], const size_t buf_vbo_num_tris, const size_t vtx_stride, const size_t tri_stride) {
    // draw base textire with plain white color
    draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride);

    if (!cur_tex[1] || !cur_tex[1]->tex.Mem) return;

    // alpha test off, blending on, ztest to GEQUAL
    if (!do_blend) draw_set_blendmode(BMODE_BLEND);
    draw_update_env(0, 2, cur_shader->use_fog);

    // draw second texture with blending on top, don't need to transform this time
    // however use color as alpha, since alpha is fixed at 1 in that shader

    draw_set_clamp(cur_tex[1]);
    /* PATH3 fallback only reached if VU1 is disabled */

    ColorQ c0 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c1 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };
    ColorQ c2 = (ColorQ) { { 0x80, 0x80, 0x80, 0x80, 1.f } };

    register float *v0, *v1, *v2;
    register float *p = buf_vbo;
    register size_t i;

    for (i = 0; i < buf_vbo_num_tris; ++i, p += tri_stride) {
        v0 = p + 0;
        v1 = v0 + vtx_stride;
        v2 = v1 + vtx_stride;
        c0.a = ((u32 *)v0)[6] & 0xFF; c0.q = v0[3];
        c1.a = ((u32 *)v1)[6] & 0xFF; c1.q = v1[3];
        c2.a = ((u32 *)v2)[6] & 0xFF; c2.q = v2[3];
        gsKit_prim_triangle_goraud_texture_3d_st(
            gs_global, &cur_tex[1]->tex,
            v0[0], v0[1], v0[2], v0[4], v0[5],
            v1[0], v1[1], v1[2], v1[4], v1[5],
            v2[0], v2[1], v2[2], v2[4], v2[5],
            c0.word, c1.word, c2.word
        );
    }

    // restore old state
    if (!do_blend) gfx_ps2_set_use_alpha(false);
    draw_update_env(a_test, z_test + (z_test && z_decal) + 1, cur_shader->use_fog);
}

static void gfx_ps2_draw_triangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris);

/* ==================================================================
 * VU1 hardware T&L / GIF PATH1 XGKICK (src/ps2/vu1_draw.vsm)
 * ================================================================== */
extern u32 vu1_draw_start[];
extern u32 vu1_draw_end[];
extern u32 vu1_draw_tex[];
extern u32 vu1_draw_col[];
extern u32 vu1_draw_tex_fog[];
extern u32 vu1_draw_col_fog[];
extern u32 vu1_draw_tex_uv[];
extern u32 vu1_draw_tex_fog_uv[];

#define VIF_NOP          0x00000000u
#define VIF_STCYCL(c, w) (0x01000000u | (((u32)(w) & 0xFFu) << 8) | ((u32)(c) & 0xFFu))
#define VIF_OFFSET(o)    (0x02000000u | ((u32)(o) & 0x3FFu))
#define VIF_BASE(b)      (0x03000000u | ((u32)(b) & 0x3FFu))
#define VIF_ITOP(n)      (0x04000000u | ((u32)(n) & 0x3FFu))
#define VIF_FLUSHE       0x10000000u
#define VIF_FLUSH        0x11000000u
#define VIF_MSCAL(a)     (0x14000000u | ((u32)(a) & 0xFFFFu))
#define VIF_MSCALF(a)    (0x15000000u | ((u32)(a) & 0xFFFFu))
#define VIF_MPG(n, a)    (0x4A000000u | (((u32)(n) & 0xFFu) << 16) | ((u32)(a) & 0xFFFFu))
#define VIF_DIRECT(n)    (0x50000000u | ((u32)(n) & 0xFFFFu))
#define VIF_UNPACK_V4_32(n, a, flg) \
    (0x6C000000u | (((u32)(n) & 0xFFu) << 16) | ((flg) ? (1u << 15) : 0u) | ((u32)(a) & 0x3FFu))
#define VIF_UNPACK_V4_8_USN(n, a, flg) \
    (0x6E000000u | (((u32)(n) & 0xFFu) << 16) | ((flg) ? (1u << 15) : 0u) | (1u << 14) | ((u32)(a) & 0x3FFu))

#define VU1_MAX_TRIS_PER_KICK 48 /* <= 349 qwords (5.6 KiB) < 8 KiB SPR half */

/* Double-buffered VIF1 packet assembly in 16 KiB EE Scratchpad RAM (SPR):
 *   half 0: 0x70000000 .. 0x70001FFF (8 KiB)
 *   half 1: 0x70002000 .. 0x70003FFF (8 KiB)
 * Zero-wait-state EE writes + direct SPR->VIF1 DMA (D1_MADR bit 31 = 1),
 * overlapping next packet build with the in-flight VIF1 kick. */
#define VU1_SPR_BUF(idx) ((u32 *)(0x70000000u + ((u32)(idx) << 13)))

static int s_vif1_idx = 0;
static u32 s_vu1_entry_tex = 0;
static u32 s_vu1_entry_col = 0;
static u32 s_vu1_entry_tex_fog = 0;
static u32 s_vu1_entry_col_fog = 0;
static u32 s_vu1_entry_tex_uv = 0;
static u32 s_vu1_entry_tex_fog_uv = 0;
static int s_vu1_ready = 0;

static inline void vu1_dma_wait(void) {
    while (*(volatile u32 *)0x10009000u & 0x100u) { }
}

void gfx_ps2_dma_wait(void) {
    vu1_dma_wait();
}

static inline void vu1_dma_send(void *data, u32 qwc) {
    uintptr_t a = (uintptr_t)data;
    u32 madr = (a >= 0x70000000u && a < 0x70004000u)
             ? (0x80000000u | (u32)(a & 0x3FF0u))
             : (u32)(a & 0x0FFFFFFFu);
    __asm__ __volatile__("sync.l");
    *(volatile u32 *)0x10009010u = madr;  /* D1_MADR (SPR or physical RAM) */
    *(volatile u32 *)0x10009020u = qwc;   /* D1_QWC  */
    __asm__ __volatile__("sync.l");
    *(volatile u32 *)0x10009000u = 0x101u;/* D1_CHCR: DIR=1, Normal, STR=1 */
}

static void vu1_upload_microprogram(void) {
    u32 byte_len = (u32)((uintptr_t)vu1_draw_end - (uintptr_t)vu1_draw_start);
    u32 insn_cnt = byte_len / 8; /* 64-bit VU1 instructions */
    if (insn_cnt == 0 || insn_cnt > 2048) {
        printf("[vu1] invalid microprogram size: %u bytes\n", byte_len);
        return;
    }

    dmaKit_chan_init(DMA_CHANNEL_VIF1);

    /* Upload in <= 256-instruction VIF_MPG chunks (2 KiB each < 8 KiB SPR half) */
    const u8 *src = (const u8 *)vu1_draw_start;
    u32 uploaded = 0;
    while (uploaded < insn_cnt) {
        u32 chunk = insn_cnt - uploaded;
        if (chunk > 256u) chunk = 256u;
        u32 chunk_bytes = chunk * 8u;

        u32 *base = VU1_SPR_BUF(0);
        u32 *p = base;
        if (uploaded == 0) {
            *p++ = VIF_FLUSHE;
            *p++ = VIF_BASE(0);
            *p++ = VIF_OFFSET(512);
        } else {
            *p++ = VIF_NOP;
            *p++ = VIF_NOP;
            *p++ = VIF_NOP;
        }
        *p++ = VIF_MPG(chunk & 0xFFu, uploaded);
        memcpy(p, src + uploaded * 8u, chunk_bytes);
        p += chunk_bytes / 4u;
        while (((uintptr_t)p & 15u) != 0) *p++ = VIF_NOP;
        if (uploaded + chunk >= insn_cnt) {
            *p++ = VIF_STCYCL(4, 4);
            *p++ = VIF_NOP;
            *p++ = VIF_NOP;
            *p++ = VIF_NOP;
        }

        u32 qwc = (u32)(p - base) / 4u;
        vu1_dma_send(base, qwc);
        vu1_dma_wait();
        uploaded += chunk;
    }

    s_vu1_entry_tex = (u32)(((uintptr_t)vu1_draw_tex - (uintptr_t)vu1_draw_start) / 8);
    s_vu1_entry_col = (u32)(((uintptr_t)vu1_draw_col - (uintptr_t)vu1_draw_start) / 8);
    s_vu1_entry_tex_fog = (u32)(((uintptr_t)vu1_draw_tex_fog - (uintptr_t)vu1_draw_start) / 8);
    s_vu1_entry_col_fog = (u32)(((uintptr_t)vu1_draw_col_fog - (uintptr_t)vu1_draw_start) / 8);
    s_vu1_entry_tex_uv = (u32)(((uintptr_t)vu1_draw_tex_uv - (uintptr_t)vu1_draw_start) / 8);
    s_vu1_entry_tex_fog_uv = (u32)(((uintptr_t)vu1_draw_tex_fog_uv - (uintptr_t)vu1_draw_start) / 8);
    s_vu1_ready = 1;
    printf("[vu1] microprogram uploaded (%u insns, tex=%u col=%u texf=%u colf=%u texuv=%u texfuv=%u)\n",
           insn_cnt, s_vu1_entry_tex, s_vu1_entry_col, s_vu1_entry_tex_fog, s_vu1_entry_col_fog,
           s_vu1_entry_tex_uv, s_vu1_entry_tex_fog_uv);
}

static bool s_vu1_gs_valid = false;
static bool s_vu1_tex_valid = false;
static int  s_vu1_last_ctx = -1;
static u64  s_vu1_last_zbuf = 0;
static u64  s_vu1_last_alpha = 0;
static u64  s_vu1_last_test = 0;
static u64  s_vu1_last_scissor = 0;
static u64  s_vu1_last_fogcol = 0;
static u64  s_vu1_last_clamp = 0;
static u64  s_vu1_last_tex1 = 0;
static u64  s_vu1_last_tex0 = 0;

static void vu1_invalidate_gs_cache(void) {
    s_vu1_gs_valid = false;
    s_vu1_tex_valid = false;
}

static inline void vu1_flush_gskit_if_pending(void) {
    /* Only stall PATH1/PATH3 when gsKit actually has queued PATH3 commands
     * (e.g. VRAM texture uploads, clear, SCISSOR, FOGCOL, or non-VU1 fallback). */
    if (s_gskit_dirty) {
        vu1_dma_wait();
        gsKit_queue_exec(gs_global);
        gsKit_queue_reset(gs_global->Os_Queue);
        dmaKit_wait(DMA_CHANNEL_GIF, 0);
        s_gskit_dirty = false;
        vu1_invalidate_gs_cache();
    }
}

static inline u64 vu1_make_test_reg(const bool atest, const int ztest) {
    u64 ate, atst, aref;
    if (atest) {
        ate = 1; atst = 6; aref = 0x40;
    } else if (do_blend) {
        ate = 1; atst = 6; aref = 0x00;
    } else {
        ate = 0; atst = 1; aref = 0x00;
    }
    return GS_SETREG_TEST(ate, atst, aref, gs_global->Test->AFAIL,
                          gs_global->Test->DATE, gs_global->Test->DATM,
                          gs_global->Test->ZTE, (u64)ztest);
}

static inline void vu1_emit_u64(u32 **pp, u64 v) {
    *(*pp)++ = (u32)(v & 0xFFFFFFFFu);
    *(*pp)++ = (u32)(v >> 32);
}

static inline void vu1_emit_gs_state_direct(u32 **pp, const struct Texture *t, int ztest) {
    const int ctx = gs_global->PrimContext;
    const u64 test_reg = vu1_make_test_reg(a_test, ztest);
    /* [port] PS2 GS: ZTST=ALWAYS still writes Z unless ZMSK=1; match
     * OpenGL/N64 semantics where disabled depth test never updates Z. */
    const u64 zbuf_reg = GS_SETREG_ZBUF_1(gs_global->ZBuffer / 8192, gs_global->PSMZ, z_mask || !z_test);
    const u64 alpha_reg = gs_global->PrimAlpha;

    u64 reg_val[8];
    u64 reg_adr[8];
    u32 nregs = 0;

    if (!s_vu1_gs_valid || s_vu1_last_ctx != ctx) {
        s_vu1_gs_valid = true;
        s_vu1_tex_valid = false;
        s_vu1_last_ctx = ctx;
        s_vu1_last_zbuf = zbuf_reg;             reg_val[nregs] = zbuf_reg;          reg_adr[nregs++] = GS_ZBUF_1    + ctx;
        s_vu1_last_alpha = alpha_reg;           reg_val[nregs] = alpha_reg;         reg_adr[nregs++] = GS_ALPHA_1   + ctx;
        s_vu1_last_test = test_reg;             reg_val[nregs] = test_reg;          reg_adr[nregs++] = GS_TEST_1    + ctx;
        s_vu1_last_scissor = s_vu1_scissor_reg; reg_val[nregs] = s_vu1_scissor_reg; reg_adr[nregs++] = GS_SCISSOR_1 + ctx;
        s_vu1_last_fogcol = s_vu1_fogcol_reg;   reg_val[nregs] = s_vu1_fogcol_reg;  reg_adr[nregs++] = GS_FOGCOL;
    } else {
        if (zbuf_reg != s_vu1_last_zbuf) {
            s_vu1_last_zbuf = zbuf_reg;   reg_val[nregs] = zbuf_reg;  reg_adr[nregs++] = GS_ZBUF_1  + ctx;
        }
        if (alpha_reg != s_vu1_last_alpha) {
            s_vu1_last_alpha = alpha_reg; reg_val[nregs] = alpha_reg; reg_adr[nregs++] = GS_ALPHA_1 + ctx;
        }
        if (test_reg != s_vu1_last_test) {
            s_vu1_last_test = test_reg;   reg_val[nregs] = test_reg;  reg_adr[nregs++] = GS_TEST_1  + ctx;
        }
        if (s_vu1_scissor_reg != s_vu1_last_scissor) {
            s_vu1_last_scissor = s_vu1_scissor_reg; reg_val[nregs] = s_vu1_scissor_reg; reg_adr[nregs++] = GS_SCISSOR_1 + ctx;
        }
        if (s_vu1_fogcol_reg != s_vu1_last_fogcol) {
            s_vu1_last_fogcol = s_vu1_fogcol_reg; reg_val[nregs] = s_vu1_fogcol_reg; reg_adr[nregs++] = GS_FOGCOL;
        }
    }

    if (t != NULL) {
        const GSTEXTURE *tex = &t->tex;
        int tw, th;
        gsKit_set_tw_th(tex, &tw, &th);
        const int w = tex->Width;
        const int h = tex->Height;
        const int npot_w = (w > 0) && ((w & (w - 1)) != 0);
        const int npot_h = (h > 0) && ((h & (h - 1)) != 0);
        const u64 clamp_reg = GS_SETREG_CLAMP(
            npot_w ? GS_CMODE_REGION_CLAMP : t->clamp_s,
            npot_h ? GS_CMODE_REGION_CLAMP : t->clamp_t,
            0, npot_w ? (u32)(w - 1) : 0,
            0, npot_h ? (u32)(h - 1) : 0);
        const u64 tex1_reg = GS_SETREG_TEX1(0, 0, tex->Filter, tex->Filter, 0, 0, 0);
        const u64 tex0_reg = (tex->VramClut == 0)
            ? GS_SETREG_TEX0(tex->Vram / 256, tex->TBW, tex->PSM, tw, th, 1, 0,
                             0, 0, 0, 0, GS_CLUT_STOREMODE_NOLOAD)
            : GS_SETREG_TEX0(tex->Vram / 256, tex->TBW, tex->PSM, tw, th, 1, 0,
                             tex->VramClut / 256, tex->ClutPSM, 0, 0, GS_CLUT_STOREMODE_LOAD);

        if (!s_vu1_tex_valid) {
            s_vu1_tex_valid = true;
            s_vu1_last_clamp = clamp_reg; reg_val[nregs] = clamp_reg; reg_adr[nregs++] = GS_CLAMP_1 + ctx;
            s_vu1_last_tex1 = tex1_reg;   reg_val[nregs] = tex1_reg;  reg_adr[nregs++] = GS_TEX1_1  + ctx;
            s_vu1_last_tex0 = tex0_reg;   reg_val[nregs] = tex0_reg;  reg_adr[nregs++] = GS_TEX0_1  + ctx;
        } else {
            if (clamp_reg != s_vu1_last_clamp) {
                s_vu1_last_clamp = clamp_reg; reg_val[nregs] = clamp_reg; reg_adr[nregs++] = GS_CLAMP_1 + ctx;
            }
            if (tex1_reg != s_vu1_last_tex1) {
                s_vu1_last_tex1 = tex1_reg;   reg_val[nregs] = tex1_reg;  reg_adr[nregs++] = GS_TEX1_1  + ctx;
            }
            if (tex0_reg != s_vu1_last_tex0) {
                s_vu1_last_tex0 = tex0_reg;   reg_val[nregs] = tex0_reg;  reg_adr[nregs++] = GS_TEX0_1  + ctx;
            }
        }
    }

    if (nregs > 0) {
        const u64 gif_ad = GIF_TAG_AD(nregs);
        *(*pp)++ = VIF_FLUSH;
        *(*pp)++ = VIF_NOP;
        *(*pp)++ = VIF_NOP;
        *(*pp)++ = VIF_DIRECT(1 + nregs); /* 1 GIFTAG + nregs A+D qwords */
        vu1_emit_u64(pp, gif_ad);
        vu1_emit_u64(pp, GIF_AD);
        for (u32 i = 0; i < nregs; i++) {
            vu1_emit_u64(pp, reg_val[i]);
            vu1_emit_u64(pp, reg_adr[i]);
        }
    }
}

static inline void vu1_emit_f32(u32 **pp, float f) {
    union { float f; u32 u; } cvt;
    cvt.f = f;
    *(*pp)++ = cvt.u;
}

/* Upload a texture (or CLUT) image from 128-byte-aligned EE RAM to GS VRAM
 * via VIF1 Chain DMA + GIF PATH2 DIRECT. Stays strictly in-order with VU1
 * PATH1 draws on the same VIF1 channel with zero PATH3/GIF sync stalls. */
static void vu1_upload_image_path2(void *mem, u32 vram, u32 tbw, u32 psm, u32 w, u32 h) {
    u32 img_bytes = gsKit_texture_size_ee((int)w, (int)h, (int)psm);
    u32 img_qwc = (img_bytes + 15u) >> 4;
    if (img_qwc == 0) return;

    u32 *base = VU1_SPR_BUF(s_vif1_idx);
    s_vif1_idx ^= 1;
    u32 *p = base;

    /* Tag 0: CNT (7 qwords: VIF header + 6 GIF setup/IMAGE qwords) */
    *p++ = (1u << 28) | 7u;
    *p++ = 0u;
    *p++ = 0u;
    *p++ = 0u;

    /* VIF1: wait for prior VU1 XGKICK, then stream (6 + img_qwc) qwords to GIF PATH2 */
    *p++ = VIF_FLUSH;
    *p++ = VIF_NOP;
    *p++ = VIF_NOP;
    *p++ = VIF_DIRECT(6u + img_qwc);

    /* GIFTAG A+D (NLOOP=4, EOP=0, FLG=PACKED, NREG=1: A+D) */
    vu1_emit_u64(&p, 4ULL | (1ULL << 60));
    vu1_emit_u64(&p, 0x0EULL);
    vu1_emit_u64(&p, GS_SETREG_BITBLTBUF(0, 0, 0, vram / 256u, tbw, psm));
    vu1_emit_u64(&p, GS_BITBLTBUF);
    vu1_emit_u64(&p, GS_SETREG_TRXPOS(0, 0, 0, 0, 0));
    vu1_emit_u64(&p, GS_TRXPOS);
    vu1_emit_u64(&p, GS_SETREG_TRXREG(w, h));
    vu1_emit_u64(&p, GS_TRXREG);
    vu1_emit_u64(&p, GS_SETREG_TRXDIR(0));
    vu1_emit_u64(&p, GS_TRXDIR);

    /* GIFTAG IMAGE (NLOOP=img_qwc, EOP=1, FLG=IMAGE(2)) */
    vu1_emit_u64(&p, ((u64)img_qwc) | (1ULL << 15) | (2ULL << 58));
    vu1_emit_u64(&p, 0ULL);

    /* Tag 1: REF to 128-byte-aligned texture pixels in EE RAM */
    *p++ = (3u << 28) | img_qwc;
    *p++ = (u32)((uintptr_t)mem & 0x0FFFFFFFu);
    *p++ = 0u;
    *p++ = 0u;

    /* Tag 2: END (3 qwords: VIF_DIRECT(2) -> GIFTAG A+D(1) -> TEXFLUSH) */
    *p++ = (7u << 28) | 3u;
    *p++ = 0u;
    *p++ = 0u;
    *p++ = 0u;

    *p++ = VIF_NOP;
    *p++ = VIF_NOP;
    *p++ = VIF_NOP;
    *p++ = VIF_DIRECT(2u);

    vu1_emit_u64(&p, 1ULL | (1ULL << 15) | (1ULL << 60));
    vu1_emit_u64(&p, 0x0EULL);
    vu1_emit_u64(&p, 0ULL);
    vu1_emit_u64(&p, GS_TEXFLUSH);

    vu1_dma_wait();
    u32 tadr = 0x80000000u | (u32)((uintptr_t)base & 0x3FF0u);
    __asm__ __volatile__("sync.l");
    *(volatile u32 *)0x10009020u = 0u;      /* D1_QWC = 0 */
    *(volatile u32 *)0x10009030u = tadr;    /* D1_TADR (SPR) */
    __asm__ __volatile__("sync.l");
    *(volatile u32 *)0x10009000u = 0x105u;  /* DIR=1, MOD=Chain, STR=1 */
}

static void vu1_bind_texture_path2(struct Texture *t) {
    if (t->tex.Vram != 0 && t->vram_gen == s_vram_bank_gen[t->vram_bank & 1u]) {
        return; /* Already resident in GS VRAM */
    }
    vu1_flush_gskit_if_pending();

    u32 vram_sz = ALIGN((u32)gsKit_texture_size(t->tex.Width, t->tex.Height, t->tex.PSM), 256u);
    u32 clut_vram_sz = t->tex.Clut ? ((t->tex.PSM == GS_PSM_T4) ? 256u : 2048u) : 0u;
    u32 total_sz = vram_sz + clut_vram_sz;
    u32 b = s_vram_active_bank;
    if (s_vram_bank_cur[b] + total_sz > s_vram_bank_end[b]) {
        b ^= 1u;
        s_vram_active_bank = b;
        s_vram_bank_gen[b]++;
        if (s_vram_bank_gen[b] == 0) s_vram_bank_gen[b] = 1;
        s_vram_bank_cur[b] = s_vram_bank_base[b];
        s_vu1_tex_valid = false;
    }
    if (s_vram_bank_cur[b] + total_sz > s_vram_bank_end[b]) {
        /* Oversized texture exceeds a single bank: avoid overflowing into
         * the sibling bank or past the 4 MiB GS VRAM boundary. */
        return;
    }

    t->tex.Vram = s_vram_bank_cur[b];
    s_vram_bank_cur[b] += vram_sz;
    t->tex.TBW = (t->tex.Width + 63) / 64;
    if (t->tex.TBW == 0) t->tex.TBW = 1;

    vu1_upload_image_path2(t->tex.Mem, t->tex.Vram, t->tex.TBW, t->tex.PSM,
                           (u32)t->tex.Width, (u32)t->tex.Height);

    if (t->tex.Clut) {
        t->tex.VramClut = s_vram_bank_cur[b];
        s_vram_bank_cur[b] += clut_vram_sz;
        u32 cw = (t->tex.PSM == GS_PSM_T4) ? 8u : 16u;
        u32 ch = (t->tex.PSM == GS_PSM_T4) ? 2u : 16u;
        vu1_upload_image_path2(t->tex.Clut, t->tex.VramClut, 1u, t->tex.ClutPSM, cw, ch);
    }

    t->vram_bank = (uint8_t)b;
    t->vram_gen = s_vram_bank_gen[b];
    s_vu1_tex_valid = false;
}

static void vu1_draw_triangles_tex_ex(float buf_vbo[], size_t num_tris, size_t vtx_stride, size_t tri_stride,
                                      const struct Texture *tex, int cofs, int force_white, int force_alpha_80,
                                      int halve_rgb, int ztest, int fog_ofs) {
    vu1_flush_gskit_if_pending();

    const float off_x = (float)gs_global->OffsetX * (1.0f / 16.0f);
    const float off_y = (float)gs_global->OffsetY * (1.0f / 16.0f);
    const u64 prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRIANGLE, 1, 1, (fog_ofs >= 0) ? 1 : 0,
        gs_global->PrimAlphaEnable, gs_global->PrimAAEnable, 0, gs_global->PrimContext, 0);

    size_t done = 0;
    while (done < num_tris) {
        size_t chunk_tris = num_tris - done;
        if (chunk_tris > VU1_MAX_TRIS_PER_KICK) chunk_tris = VU1_MAX_TRIS_PER_KICK;
        u32 nverts = (u32)(chunk_tris * 3);

        u32 *base = VU1_SPR_BUF(s_vif1_idx);
        s_vif1_idx ^= 1;
        u32 *p = base;

        /* Emit GS ZBUF/ALPHA/TEST/CLAMP/TEX1/TEX0 via VIF1 PATH2 DIRECT on first chunk */
        if (done == 0) {
            vu1_emit_gs_state_direct(&p, tex, ztest);
        }

        /* Header + GIFTAG (4 qwords at XTOP + 0..3) */
        *p++ = VIF_STCYCL(4, 4);
        *p++ = VIF_NOP;
        *p++ = VIF_NOP;
        *p++ = VIF_UNPACK_V4_32(4, 0, 1);

        /* XTOP+0: viewport scale (absorbs z_ndc = 0.5*(z*inv_w) + 0.5) */
        vu1_emit_f32(&p, r_view.hw);
        vu1_emit_f32(&p, -r_view.hh);
        vu1_emit_f32(&p, -0.5f * PS2_Z_MAX);
        vu1_emit_f32(&p, 0.0f);
        /* XTOP+1: viewport offset + GS XYOFFSET */
        vu1_emit_f32(&p, r_view.cx + off_x);
        vu1_emit_f32(&p, r_view.cy + off_y);
        vu1_emit_f32(&p, 0.5f * PS2_Z_MAX + z_offset);
        vu1_emit_f32(&p, 0.0f);
        /* XTOP+2: clamp maxima (X, Y <= 4095, Z <= PS2_Z_MAX, F <= 255) */
        vu1_emit_f32(&p, 4095.0f);
        vu1_emit_f32(&p, 4095.0f);
        vu1_emit_f32(&p, PS2_Z_MAX);
        vu1_emit_f32(&p, 255.0f);
        /* XTOP+3: GIFTAG (PACKED, NLOOP=nverts, EOP=1, PRE=1, NREG=3: ST, RGBAQ, XYZ2/XYZF2) */
        u64 gif_lo = ((u64)nverts) | (1ULL << 15) | (1ULL << 46) | (prim << 47) | (3ULL << 60);
        u64 gif_hi = (0x02ULL << 0) | (0x01ULL << 4) | (((fog_ofs >= 0) ? 0x04ULL : 0x05ULL) << 8);
        *p++ = (u32)(gif_lo & 0xFFFFFFFFu);
        *p++ = (u32)(gif_lo >> 32);
        *p++ = (u32)(gif_hi & 0xFFFFFFFFu);
        *p++ = (u32)(gif_hi >> 32);

        /* Interleaved VIF1 UNPACK via STCYCL(CL=3, WL=1):
         *   vu_addr+0: ST   (V4_32)
         *   vu_addr+1: RGBA (V4_8 unsigned — 4x less DMA, HW zero-extend!)
         *   vu_addr+2: XYZ  (V4_32)
         * Eliminates gvi/3, gvi%3 divides and 4x EE RGBA word-unpacking. */
        const float *v_base = buf_vbo + done * tri_stride;
        *p++ = VIF_STCYCL(3, 1);

        /* Stream 1: ST (S, T, Q, 0) -> XTOP + 4, +7, +10, ... */
        *p++ = VIF_UNPACK_V4_32(nverts, 4, 1);
        {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                vu1_emit_f32(&p, v[4]);
                vu1_emit_f32(&p, v[5]);
                vu1_emit_f32(&p, v[3]);
                vu1_emit_f32(&p, 0.0f);
            }
        }

        /* Stream 2: RGBA (1x u32/vert, VIF1 V4_8_USN expands to 4x u32) -> XTOP + 5, +8, +11, ... */
        *p++ = VIF_UNPACK_V4_8_USN(nverts, 5, 1);
        if (force_white == 1) {
            for (u32 vi = 0; vi < nverts; vi++) {
                *p++ = 0x80808080u;
            }
        } else if (force_white == 2) {
            /* RGB = TEXEL0 (1.0 = 0x80), Alpha = TEXEL0 * INPUT0.a */
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                *p++ = (((const u32 *)v)[cofs] & 0xFF000000u) | 0x00808080u;
            }
        } else if (force_white == 3) {
            /* 2-texture pass 2: RGB = 0x808080, Alpha = INPUT0.r (low byte) */
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                *p++ = ((((const u32 *)v)[cofs] & 0xFFu) << 24) | 0x00808080u;
            }
        } else if (halve_rgb) {
            const float *v = v_base;
            if (force_alpha_80) {
                for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                    u32 rgba = ((const u32 *)v)[cofs];
                    *p++ = ((rgba & 0x00FEFEFEu) >> 1) | 0x80000000u;
                }
            } else {
                for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                    u32 rgba = ((const u32 *)v)[cofs];
                    *p++ = ((rgba & 0x00FEFEFEu) >> 1) | (rgba & 0xFF000000u);
                }
            }
        } else if (force_alpha_80) {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                *p++ = (((const u32 *)v)[cofs] & 0x00FFFFFFu) | 0x80000000u;
            }
        } else {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                *p++ = ((const u32 *)v)[cofs];
            }
        }

        /* Stream 3: NDC XYZ (+ fog in .w when fog_ofs >= 0) -> XTOP + 6, +9, +12, ... */
        *p++ = VIF_UNPACK_V4_32(nverts, 6, 1);
        if (fog_ofs >= 0) {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                vu1_emit_f32(&p, v[0]);
                vu1_emit_f32(&p, v[1]);
                vu1_emit_f32(&p, v[2]);
                vu1_emit_f32(&p, v[fog_ofs]);
            }
        } else {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                vu1_emit_f32(&p, v[0]);
                vu1_emit_f32(&p, v[1]);
                vu1_emit_f32(&p, v[2]);
                vu1_emit_f32(&p, 0.0f);
            }
        }

        *p++ = VIF_ITOP(nverts);
        *p++ = VIF_MSCALF((fog_ofs >= 0) ? s_vu1_entry_tex_fog : s_vu1_entry_tex);
        while (((uintptr_t)p & 15u) != 0) *p++ = VIF_NOP;

        u32 qwc = (u32)(p - base) / 4;
        /* Overlap EE packet construction with prior VU1/DMA kick; wait only
         * right before starting the next DMA transfer. */
        vu1_dma_wait();
        vu1_dma_send(base, qwc);
        done += chunk_tris;
    }
}

static void vu1_draw_triangles_tex(float buf_vbo[], size_t num_tris, size_t vtx_stride, size_t tri_stride,
                                   int cofs, int force_white, int force_alpha_80, int halve_rgb, int ztest, int fog_ofs) {
    vu1_draw_triangles_tex_ex(buf_vbo, num_tris, vtx_stride, tri_stride, cur_tex[0],
                              cofs, force_white, force_alpha_80, halve_rgb, ztest, fog_ofs);
}

static void vu1_draw_triangles_col(float buf_vbo[], size_t num_tris, size_t vtx_stride, size_t tri_stride, int cofs, int ztest, int fog_ofs) {
    vu1_flush_gskit_if_pending();

    const float off_x = (float)gs_global->OffsetX * (1.0f / 16.0f);
    const float off_y = (float)gs_global->OffsetY * (1.0f / 16.0f);
    const u64 prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRIANGLE, 1, 0, (fog_ofs >= 0) ? 1 : 0,
        gs_global->PrimAlphaEnable, gs_global->PrimAAEnable, 0, gs_global->PrimContext, 0);

    size_t done = 0;
    while (done < num_tris) {
        size_t chunk_tris = num_tris - done;
        if (chunk_tris > VU1_MAX_TRIS_PER_KICK) chunk_tris = VU1_MAX_TRIS_PER_KICK;
        u32 nverts = (u32)(chunk_tris * 3);

        u32 *base = VU1_SPR_BUF(s_vif1_idx);
        s_vif1_idx ^= 1;
        u32 *p = base;

        if (done == 0) {
            vu1_emit_gs_state_direct(&p, NULL, ztest);
        }

        *p++ = VIF_STCYCL(4, 4);
        *p++ = VIF_NOP;
        *p++ = VIF_NOP;
        *p++ = VIF_UNPACK_V4_32(4, 0, 1);

        vu1_emit_f32(&p, r_view.hw);
        vu1_emit_f32(&p, -r_view.hh);
        vu1_emit_f32(&p, -0.5f * PS2_Z_MAX);
        vu1_emit_f32(&p, 0.0f);
        vu1_emit_f32(&p, r_view.cx + off_x);
        vu1_emit_f32(&p, r_view.cy + off_y);
        vu1_emit_f32(&p, 0.5f * PS2_Z_MAX + z_offset);
        vu1_emit_f32(&p, 0.0f);
        vu1_emit_f32(&p, 4095.0f);
        vu1_emit_f32(&p, 4095.0f);
        vu1_emit_f32(&p, PS2_Z_MAX);
        vu1_emit_f32(&p, 255.0f);
        /* GIFTAG (PACKED, NLOOP=nverts, EOP=1, PRE=1, NREG=2: RGBAQ, XYZ2/XYZF2) */
        u64 gif_lo = ((u64)nverts) | (1ULL << 15) | (1ULL << 46) | (prim << 47) | (2ULL << 60);
        u64 gif_hi = (0x01ULL << 0) | (((fog_ofs >= 0) ? 0x04ULL : 0x05ULL) << 4);
        *p++ = (u32)(gif_lo & 0xFFFFFFFFu);
        *p++ = (u32)(gif_lo >> 32);
        *p++ = (u32)(gif_hi & 0xFFFFFFFFu);
        *p++ = (u32)(gif_hi >> 32);

        /* Interleaved VIF1 UNPACK via STCYCL(CL=2, WL=1):
         *   vu_addr+0: RGBA (V4_8 unsigned)
         *   vu_addr+1: XYZ  (V4_32) */
        const float *v_base = buf_vbo + done * tri_stride;
        *p++ = VIF_STCYCL(2, 1);

        *p++ = VIF_UNPACK_V4_8_USN(nverts, 4, 1);
        {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                *p++ = ((const u32 *)v)[cofs];
            }
        }

        *p++ = VIF_UNPACK_V4_32(nverts, 5, 1);
        if (fog_ofs >= 0) {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                const float q = v[3];
                vu1_emit_f32(&p, v[0] * q);
                vu1_emit_f32(&p, v[1] * q);
                vu1_emit_f32(&p, v[2] * q);
                vu1_emit_f32(&p, v[fog_ofs]);
            }
        } else {
            const float *v = v_base;
            for (u32 vi = 0; vi < nverts; vi++, v += vtx_stride) {
                vu1_emit_f32(&p, v[0]);
                vu1_emit_f32(&p, v[1]);
                vu1_emit_f32(&p, v[2]);
                vu1_emit_f32(&p, v[3]); /* inv_w -> VU1 mulw.xyz */
            }
        }

        *p++ = VIF_ITOP(nverts);
        *p++ = VIF_MSCALF((fog_ofs >= 0) ? s_vu1_entry_col_fog : s_vu1_entry_col);
        while (((uintptr_t)p & 15u) != 0) *p++ = VIF_NOP;

        u32 qwc = (u32)(p - base) / 4;
        vu1_dma_wait();
        vu1_dma_send(base, qwc);
        done += chunk_tris;
    }
}

/* ==================================================================
 * Direct SPR VIF1 vertex streaming (eliminates buf_vbo double-copy
 * and offloads UV scale+bias to VU1 vu1_draw_tex_uv/tex_fog_uv)
 * ================================================================== */
#define VU1_STREAM_MAX_TRIS_TEX 28u /* 84 verts * 3 qw = 252 qw (<= 255 VIF UNPACK max) */
#define VU1_STREAM_MAX_TRIS_COL 42u /* 126 verts * 2 qw = 252 qw (<= 255 VIF UNPACK max) */

static u32  *s_st_base = NULL;
static u32  *s_st_p = NULL;
static u32  *s_st_gif_lo = NULL;
static u32  *s_st_unpack = NULL;
static u32   s_st_tris = 0;
static u32   s_st_max_tris = 0;
static u32   s_st_qpv = 0;
static u32   s_st_vtx_addr = 0;
static u32   s_st_entry = 0;
static u64   s_st_gif_lo_tpl = 0;
static u64   s_st_gif_hi = 0;
static int   s_st_mode = 0;
static int   s_st_col_mode = 0;
static int   s_st_ztest = 2;
static float s_st_us = 0.0f, s_st_vs = 0.0f, s_st_ub = 0.0f, s_st_vb = 0.0f;

static void vu1_stream_open_chunk(int emit_gs_state) {
    const float off_x = (float)gs_global->OffsetX * (1.0f / 16.0f);
    const float off_y = (float)gs_global->OffsetY * (1.0f / 16.0f);

    u32 *base = VU1_SPR_BUF(s_vif1_idx);
    s_vif1_idx ^= 1;
    u32 *p = base;

    if (emit_gs_state) {
        vu1_emit_gs_state_direct(&p, (s_st_qpv == 3u) ? cur_tex[0] : NULL, s_st_ztest);
    }

    const u32 hdr_qw = (s_st_qpv == 3u) ? 6u : 4u;
    *p++ = VIF_STCYCL(4, 4);
    *p++ = VIF_NOP;
    *p++ = VIF_NOP;
    *p++ = VIF_UNPACK_V4_32(hdr_qw, 0, 1);

    /* XTOP+0: viewport scale */
    vu1_emit_f32(&p, r_view.hw);
    vu1_emit_f32(&p, -r_view.hh);
    vu1_emit_f32(&p, -0.5f * PS2_Z_MAX);
    vu1_emit_f32(&p, 0.0f);
    /* XTOP+1: viewport offset + GS XYOFFSET */
    vu1_emit_f32(&p, r_view.cx + off_x);
    vu1_emit_f32(&p, r_view.cy + off_y);
    vu1_emit_f32(&p, 0.5f * PS2_Z_MAX + z_offset);
    vu1_emit_f32(&p, 0.0f);
    /* XTOP+2: clamp maxima */
    vu1_emit_f32(&p, 4095.0f);
    vu1_emit_f32(&p, 4095.0f);
    vu1_emit_f32(&p, PS2_Z_MAX);
    vu1_emit_f32(&p, 255.0f);

    if (s_st_qpv == 3u) {
        /* XTOP+3: vf04 = (u_scale, v_scale, 0, 0) */
        vu1_emit_f32(&p, s_st_us);
        vu1_emit_f32(&p, s_st_vs);
        vu1_emit_f32(&p, 0.0f);
        vu1_emit_f32(&p, 0.0f);
        /* XTOP+4: vf14 = (u_bias, v_bias, 0, 0) */
        vu1_emit_f32(&p, s_st_ub);
        vu1_emit_f32(&p, s_st_vb);
        vu1_emit_f32(&p, 0.0f);
        vu1_emit_f32(&p, 0.0f);
    }

    /* GIFTAG placeholder (NLOOP patched on flush) */
    s_st_gif_lo = p;
    *p++ = (u32)(s_st_gif_lo_tpl & 0xFFFFFFFFu);
    *p++ = (u32)(s_st_gif_lo_tpl >> 32);
    *p++ = (u32)(s_st_gif_hi & 0xFFFFFFFFu);
    *p++ = (u32)(s_st_gif_hi >> 32);

    /* Pad with 3 NOPs before UNPACK so vertex write cursor `p` is 16-byte aligned in SPR */
    *p++ = VIF_NOP;
    *p++ = VIF_NOP;
    *p++ = VIF_NOP;
    s_st_unpack = p;
    *p++ = VIF_UNPACK_V4_32(0, s_st_vtx_addr, 1);

    s_st_base = base;
    s_st_p = p;
}

void gfx_ps2_stream_flush(void) {
    if (s_st_tris == 0) return;
    ps2_prof_push(PS2_PROF_VU1);

    u32 nverts = s_st_tris * 3u;
    *s_st_gif_lo = (u32)((s_st_gif_lo_tpl | (u64)nverts) & 0xFFFFFFFFu);
    *s_st_unpack = VIF_UNPACK_V4_32(nverts * s_st_qpv, s_st_vtx_addr, 1);

    u32 *p = s_st_p;
    *p++ = VIF_ITOP(nverts);
    *p++ = VIF_MSCALF(s_st_entry);
    while (((uintptr_t)p & 15u) != 0) *p++ = VIF_NOP;

    u32 qwc = (u32)(p - s_st_base) / 4u;
    vu1_dma_wait();
    vu1_dma_send(s_st_base, qwc);

    s_st_tris = 0;
    ps2_prof_pop();
}

/* Returns:
 *   0 = unsupported shader (fall back to buf_vbo)
 *  -1 = textured shader with missing texture (skip triangle)
 *   1 = tex (no fog), 2 = tex + fog, 3 = col (no fog), 4 = col + fog
 * On >0, *out_dst is a 16-byte-aligned pointer into EE Scratchpad RAM for 3 vertices. */
int gfx_ps2_stream_begin_tri(u32 **out_dst, int *out_col_mode,
                             float u_scale, float v_scale, float u_bias, float v_bias) {
    if (s_st_tris > 0) {
        if (s_st_tris < s_st_max_tris) {
            *out_dst = s_st_p;
            s_st_p += s_st_qpv * 12u; /* 3 verts * qpv qwords * 4 u32 */
            s_st_tris++;
            *out_col_mode = s_st_col_mode;
            return s_st_mode;
        }
        gfx_ps2_stream_flush();
        vu1_stream_open_chunk(0);
        *out_dst = s_st_p;
        s_st_p += s_st_qpv * 12u;
        s_st_tris = 1;
        *out_col_mode = s_st_col_mode;
        return s_st_mode;
    }

    if (!s_vu1_ready || !cur_shader) return 0;

    int mode = 0;
    int col_mode = 0; /* 0=normal, 1=white(0x80808080), 2=white_rgb+in_a, 3=in_rgb+0x80_a */
    switch (cur_shader->draw_fn) {
        case DRAW_TEX0_COL0:       mode = 1; col_mode = 0; break;
        case DRAW_TEX0_COL0_FOG:   mode = 2; col_mode = 0; break;
        case DRAW_TEX0_COL0_TEXA:  mode = cur_shader->use_fog ? 2 : 1; col_mode = 3; break;
        case DRAW_TEX0_ALPHA0:     mode = 1; col_mode = 2; break;
        case DRAW_TEX0:            mode = 1; col_mode = 1; break;
        case DRAW_TEX0_FOG:        mode = 2; col_mode = 1; break;
        case DRAW_COL0:            mode = 3; col_mode = 0; break;
        case DRAW_COL0_FOG:        mode = 4; col_mode = 0; break;
        default: return 0;
    }

    const int is_tex = (mode <= 2);
    const int is_fog = (mode == 2 || mode == 4);
    if (is_tex) {
        if (!cur_tex[0] || !cur_tex[0]->tex.Mem) return -1;
        vu1_bind_texture_path2(cur_tex[0]);
    }
    vu1_flush_gskit_if_pending();

    const bool zge = z_test && z_decal;
    s_st_ztest = z_test + zge + 1;
    s_st_mode = mode;
    s_st_col_mode = col_mode;
    s_st_us = u_scale;
    s_st_vs = v_scale;
    s_st_ub = u_bias;
    s_st_vb = v_bias;

    const u64 prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRIANGLE, 1, is_tex, is_fog,
        gs_global->PrimAlphaEnable, gs_global->PrimAAEnable, 0, gs_global->PrimContext, 0);

    if (is_tex) {
        s_st_qpv = 3u;
        s_st_vtx_addr = 6u;
        s_st_max_tris = VU1_STREAM_MAX_TRIS_TEX;
        s_st_entry = is_fog ? s_vu1_entry_tex_fog_uv : s_vu1_entry_tex_uv;
        s_st_gif_lo_tpl = (1ULL << 15) | (1ULL << 46) | (prim << 47) | (3ULL << 60);
        s_st_gif_hi = (0x02ULL << 0) | (0x01ULL << 4) | ((is_fog ? 0x04ULL : 0x05ULL) << 8);
    } else {
        s_st_qpv = 2u;
        s_st_vtx_addr = 4u;
        s_st_max_tris = VU1_STREAM_MAX_TRIS_COL;
        s_st_entry = is_fog ? s_vu1_entry_col_fog : s_vu1_entry_col;
        s_st_gif_lo_tpl = (1ULL << 15) | (1ULL << 46) | (prim << 47) | (2ULL << 60);
        s_st_gif_hi = (0x01ULL << 0) | ((is_fog ? 0x04ULL : 0x05ULL) << 4);
    }

    vu1_stream_open_chunk(1);
    *out_dst = s_st_p;
    s_st_p += s_st_qpv * 12u;
    s_st_tris = 1;
    *out_col_mode = col_mode;
    return mode;
}

static void gfx_ps2_draw_triangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris) {
    ps2_prof_push(PS2_PROF_VU1);
    const size_t vtx_stride = buf_vbo_len / (buf_vbo_num_tris * 3);
    const size_t tri_stride = vtx_stride * 3;

    const bool zge = z_test && z_decal;
    const int ztest = z_test + zge + 1;

    if (cur_shader->used_textures[0]) {
        if (!cur_tex[0] || !cur_tex[0]->tex.Mem) { ps2_prof_pop(); return; }
        vu1_bind_texture_path2(cur_tex[0]);
    }

    if (s_vu1_ready) {
        switch (cur_shader->draw_fn) {
            case DRAW_TEX0_TEX1_COL0: {
                const int fog_ofs = cur_shader->use_fog ? 6 : -1;
                const int cofs = cur_shader->use_fog ? 7 : 6;
                vu1_draw_triangles_tex_ex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, cur_tex[0], cofs, 1, 0, 0, ztest, fog_ofs);
                if (cur_tex[1] && cur_tex[1]->tex.Mem) {
                    vu1_bind_texture_path2(cur_tex[1]);
                    const bool old_blend = do_blend;
                    const bool old_atest = a_test;
                    const u8 old_prim_alpha_en = gs_global->PrimAlphaEnable;
                    const u64 old_prim_alpha = gs_global->PrimAlpha;
                    a_test = false;
                    gfx_ps2_set_use_alpha(true);
                    vu1_draw_triangles_tex_ex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, cur_tex[1], cofs, 3, 0, 0, 2, fog_ofs);
                    a_test = old_atest;
                    do_blend = old_blend;
                    gs_global->PrimAlphaEnable = old_prim_alpha_en;
                    gs_global->PrimAlpha = old_prim_alpha;
                }
                ps2_prof_pop();
                return;
            }
            case DRAW_TEX0_COL0:       vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 6, 0, 0, 0, ztest, -1); ps2_prof_pop(); return;
            case DRAW_TEX0_COL0_FOG:   vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 7, 0, 0, 0, ztest,  6); ps2_prof_pop(); return;
            case DRAW_TEX0_COL0_COL1:  vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, cur_shader->use_fog ? 8 : 7, 0, 0, 1, ztest, cur_shader->use_fog ? 6 : -1); ps2_prof_pop(); return;
            case DRAW_TEX0_COL0_TEXA:  vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, cur_shader->use_fog ? 7 : 6, 0, 1, 0, ztest, cur_shader->use_fog ? 6 : -1); ps2_prof_pop(); return;
            case DRAW_TEX0_COL0_DECAL: {
                const int fog_ofs = cur_shader->use_fog ? 6 : -1;
                const int cofs = cur_shader->use_fog ? 7 : 6;
                vu1_draw_triangles_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, cofs, ztest, fog_ofs);
                const bool old_blend = do_blend;
                const u8 old_prim_alpha_en = gs_global->PrimAlphaEnable;
                const u64 old_prim_alpha = gs_global->PrimAlpha;
                gfx_ps2_set_use_alpha(true);
                vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, cofs, 1, 0, 0, 2, fog_ofs);
                do_blend = old_blend;
                gs_global->PrimAlphaEnable = old_prim_alpha_en;
                gs_global->PrimAlpha = old_prim_alpha;
                ps2_prof_pop();
                return;
            }
            case DRAW_TEX0_ALPHA0:     vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 6, 2, 0, 0, ztest, -1); ps2_prof_pop(); return;
            case DRAW_TEX0:            vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 6, 1, 0, 0, ztest, -1); ps2_prof_pop(); return;
            case DRAW_TEX0_FOG:        vu1_draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 7, 1, 0, 0, ztest,  6); ps2_prof_pop(); return;
            case DRAW_COL0:            vu1_draw_triangles_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 4, ztest, -1);          ps2_prof_pop(); return;
            case DRAW_COL0_FOG:        vu1_draw_triangles_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 5, ztest,  4);          ps2_prof_pop(); return;
            default: break;
        }
    }

    /* Non-VU1 fallback (fog/decal/tex1): wait for prior async VU1 before PATH3 */
    vu1_dma_wait();
    draw_apply_zmask(z_mask || !z_test);
    draw_set_blendmode(do_blend ? BMODE_BLEND : 0);
    draw_update_env(a_test, ztest, cur_shader->use_fog);
    if (cur_shader->used_textures[0]) {
        draw_set_clamp(cur_tex[0]);
    }
    s_gskit_dirty = true;

    switch (cur_shader->draw_fn) {
        case DRAW_TEX0_TEX1_COL0:  draw_triangles_tex_tex_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0_COL0_COL1:  draw_triangles_tex_col_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0_COL0_TEXA:  draw_triangles_tex_col_texalpha(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0_COL0_DECAL: draw_triangles_tex_col_decal(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0_COL0_FOG:   draw_triangles_tex_col_fog(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0_COL0:       draw_triangles_tex_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0_FOG:        draw_triangles_tex_fog(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        case DRAW_TEX0:            draw_triangles_tex(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride); break;
        /* [port] PS2: the colour slot is always the FIRST one after the
         * position (index 4). The upstream `rgba_add = num_inputs > 1` skips
         * to the second input, which gfx_pc writes for alpha sources — that
         * made every two-input (model) batch read the alpha slot and render
         * fully transparent. */
        case DRAW_COL0_FOG:        draw_triangles_col_fog(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 0); break;
        default:                   draw_triangles_col(buf_vbo, buf_vbo_num_tris, vtx_stride, tri_stride, 0); break;
    }
    ps2_prof_pop();
}

static void gfx_ps2_init(void) {
    gsKit_mode_switch(gs_global, GS_ONESHOT);

    gs_global->Test->ZTST = 2;

    // set alpha register for proper RGBA5551 alpha:
    // TA0 = 0x00: alpha bit is 0 -> alpha is 0x00
    // TA1 = 0x80: alpha bit is 1 -> alpha is 0x80

    u64 *p_data = gsKit_heap_alloc(gs_global, 1, 16, GIF_AD);

    *p_data++ = GIF_TAG_AD(1);
    *p_data++ = GIF_AD;

    *p_data++ = GS_SETREG_TEXA(0x00, 0, 0x80);
    *p_data++ = GS_TEXA;

    gsKit_queue_exec(gs_global);
    gsKit_queue_reset(gs_global->Os_Queue);

    r_clip.x0 = 0;
    r_clip.y0 = 0;
    r_clip.x1 = gs_global->Width - 1;
    r_clip.y1 = gs_global->Height - 1;
    s_vu1_scissor_reg = GS_SETREG_SCISSOR_1(r_clip.x0, r_clip.x1, r_clip.y0, r_clip.y1);
    s_vu1_fogcol_reg = GS_SETREG_FOGCOL(0, 0, 0);

    // initialize 2-bank ping-pong VIF1 PATH2 VRAM allocator above framebuffers + Z-buffer
    u32 vram_base = ALIGN((u32)gs_global->CurrentPointer, 256u);
    u32 vram_mid  = ALIGN(vram_base + ((s_vram_end - vram_base) >> 1), 256u);
    s_vram_bank_base[0] = vram_base;
    s_vram_bank_end[0]  = vram_mid;
    s_vram_bank_cur[0]  = vram_base;
    s_vram_bank_gen[0]  = 1;
    s_vram_bank_base[1] = vram_mid;
    s_vram_bank_end[1]  = s_vram_end;
    s_vram_bank_cur[1]  = vram_mid;
    s_vram_bank_gen[1]  = 1;
    s_vram_active_bank  = 0;
    printf("[vram] PATH2 2-bank texture ring: 0x%06x..0x%06x | 0x%06x..0x%06x (%u KiB total)\n",
           vram_base, vram_mid, vram_mid, s_vram_end, (s_vram_end - vram_base) / 1024u);

    // allocate texture cache
    tex_cache = memalign(128, TEXCACHE_SIZE);
    if (!tex_cache) {
        printf("gfx_ps2_init(): could not alloc %u byte texture cache\n", TEXCACHE_SIZE);
        abort();
    }
    tex_cache_end = tex_cache + TEXCACHE_SIZE;
    tex_cache_ptr = tex_cache;

    vu1_upload_microprogram();
}

static void gfx_ps2_on_resize(void) {

}

static void gfx_ps2_start_frame(void) {
    draw_clear(c_black);
    s_last_sc_x0 = -1;
    s_gskit_dirty = true;
    vu1_invalidate_gs_cache();
}

static void gfx_ps2_draw_save_indicator(void);

static void gfx_ps2_end_frame(void) {
    gfx_ps2_stream_flush();
    gfx_ps2_draw_save_indicator();
    vu1_dma_wait();
    s_gskit_dirty = false;
}

static void gfx_ps2_draw_save_indicator(void) {
    extern int ps2_mc_is_saving(void);
    static int s_save_hold = 0;
    static u32 s_save_phase = 0;
    static struct Texture s_save_tex;
    static int s_save_tex_init = 0;

    if (!s_vu1_ready || !gs_global) return;

    if (ps2_mc_is_saving()) {
        s_save_hold = 45; /* ~1.5 s minimum visible flash at 30 FPS */
    } else if (s_save_hold > 0) {
        s_save_hold--;
    } else {
        s_save_phase = 0;
        return;
    }

    if (!s_save_tex_init) {
        memset(&s_save_tex, 0, sizeof(s_save_tex));
        s_save_tex.tex.Width = PS2_SAVE_ICON_W;
        s_save_tex.tex.Height = PS2_SAVE_ICON_H;
        s_save_tex.tex.PSM = GS_PSM_CT32;
        s_save_tex.tex.Filter = GS_FILTER_LINEAR;
        s_save_tex.tex.Mem = (u32 *)ps2_save_icon_rgba32;
        s_save_tex.clamp_s = GS_CMODE_CLAMP;
        s_save_tex.clamp_t = GS_CMODE_CLAMP;
        s_save_tex.vram_gen = 0;
        s_save_tex_init = 1;
    }

    /* Smooth triangle-wave pulse between alpha 0x18 and 0x80 (~0.8 s/cycle) */
    u32 p = (s_save_phase++) % 24u;
    u32 tri = (p < 12u) ? p : (24u - p);
    u32 alpha = 0x18u + (tri * (0x80u - 0x18u)) / 12u;
    union { float f; u32 u; } col;
    col.u = 0x00808080u | (alpha << 24);

    /* Save active renderer state */
    const struct Viewport old_view = r_view;
    const u64 old_scissor = s_vu1_scissor_reg;
    const bool old_blend = do_blend;
    const bool old_atest = a_test;
    const bool old_ztest = z_test;
    const bool old_zmask = z_mask;
    const u8 old_prim_alpha_en = gs_global->PrimAlphaEnable;
    const u64 old_prim_alpha = gs_global->PrimAlpha;

    /* Full-screen viewport & scissor so HUD/dialogue scissors never clip it */
    r_view.x = 0.0f;
    r_view.y = 0.0f;
    r_view.w = (float)gs_global->Width;
    r_view.h = (float)gs_global->Height;
    r_view.hw = 0.5f * r_view.w;
    r_view.hh = 0.5f * r_view.h;
    r_view.cx = r_view.hw;
    r_view.cy = r_view.hh;
    s_vu1_scissor_reg = GS_SETREG_SCISSOR_1(0, gs_global->Width - 1, 0, gs_global->Height - 1);

    a_test = false;
    z_test = false;
    z_mask = false;
    do_blend = true;
    gs_global->PrimAlphaEnable = GS_SETTING_ON;
    gs_global->PrimAlpha = BMODE_BLEND;

    vu1_bind_texture_path2(&s_save_tex);

    /* Lower-right corner with CRT overscan margin (28px right, 24px bottom) */
    const float iw = (float)PS2_SAVE_ICON_W;
    const float ih = (float)PS2_SAVE_ICON_H;
    const float x1 = 1.0f - (2.0f * 28.0f / r_view.w);
    const float x0 = x1   - (2.0f * iw    / r_view.w);
    const float y0 = -1.0f + (2.0f * 24.0f / r_view.h);
    const float y1 = y0    + (2.0f * ih    / r_view.h);

    float vbo[6 * 7] = {
        /* tri 0: TL, BL, BR */
        x0, y1, 0.0f, 1.0f, 0.0f, 0.0f, col.f,
        x0, y0, 0.0f, 1.0f, 0.0f, 1.0f, col.f,
        x1, y0, 0.0f, 1.0f, 1.0f, 1.0f, col.f,
        /* tri 1: TL, BR, TR */
        x0, y1, 0.0f, 1.0f, 0.0f, 0.0f, col.f,
        x1, y0, 0.0f, 1.0f, 1.0f, 1.0f, col.f,
        x1, y1, 0.0f, 1.0f, 1.0f, 0.0f, col.f,
    };

    vu1_draw_triangles_tex_ex(vbo, 2, 7, 21, &s_save_tex, 6, 0, 0, 0, 1, -1);
    vu1_dma_wait();

    /* Restore renderer state */
    r_view = old_view;
    s_vu1_scissor_reg = old_scissor;
    do_blend = old_blend;
    a_test = old_atest;
    z_test = old_ztest;
    z_mask = old_zmask;
    gs_global->PrimAlphaEnable = old_prim_alpha_en;
    gs_global->PrimAlpha = old_prim_alpha;
    vu1_invalidate_gs_cache();
}

static void gfx_ps2_finish_render(void) {
}

struct GfxRenderingAPI gfx_ps2_rapi = {
    gfx_ps2_z_is_from_0_to_1,
    gfx_ps2_unload_shader,
    gfx_ps2_load_shader,
    gfx_ps2_create_and_load_new_shader,
    gfx_ps2_lookup_shader,
    gfx_ps2_shader_get_info,
    gfx_ps2_new_texture,
    gfx_ps2_select_texture,
    gfx_ps2_upload_texture,
    gfx_ps2_set_sampler_parameters,
    gfx_ps2_set_depth_test,
    gfx_ps2_set_depth_mask,
    gfx_ps2_set_zmode_decal,
    gfx_ps2_set_viewport,
    gfx_ps2_set_scissor,
    gfx_ps2_set_use_alpha,
    gfx_ps2_draw_triangles,
    gfx_ps2_init,
    gfx_ps2_on_resize,
    gfx_ps2_start_frame,
    gfx_ps2_end_frame,
    gfx_ps2_finish_render,
    gfx_ps2_upload_texture_ext,
    gfx_ps2_flush_textures,
    gfx_ps2_set_fog_color,
};


#endif // TARGET_PS2
