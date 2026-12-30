#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>

#ifndef _LANGUAGE_C
#define _LANGUAGE_C
#endif
#include <PR/gbi.h>

#include "gfx_pc.h"
#include "gfx_cc.h"
#include "gfx_window_manager_api.h"
#include "gfx_rendering_api.h"
#include "gfx_screen_config.h"
#ifdef TARGET_PS2
#include "../../ps2/ps2_prof.h"
#endif

#define SUPPORT_CHECK(x) assert(x)

// SCALE_M_N: upscale/downscale M-bit integer to N-bit
#define SCALE_5_8(VAL_) (((VAL_) * 0xFF) / 0x1F)
#define SCALE_8_5(VAL_) ((((VAL_) + 4) * 0x1F) / 0xFF)
#define SCALE_4_8(VAL_) ((VAL_) * 0x11)
#define SCALE_8_4(VAL_) ((VAL_) / 0x11)
#define SCALE_3_8(VAL_) ((VAL_) * 0x24)
#define SCALE_8_3(VAL_) ((VAL_) / 0x24)

#ifdef TARGET_PS2
/* Banjo-Kazooie renders to a 292x216 framebuffer (not SM64's 320x240);
 * matching it fills the PS2 4:3 CRT edge-to-edge with no black border. */
#define SCREEN_WIDTH 292
#define SCREEN_HEIGHT 216
#else
#define SCREEN_WIDTH 320
#define SCREEN_HEIGHT 240
#endif
#define HALF_SCREEN_WIDTH (SCREEN_WIDTH / 2)
#define HALF_SCREEN_HEIGHT (SCREEN_HEIGHT / 2)

#define RATIO_X (gfx_current_dimensions.width / (2.0f * HALF_SCREEN_WIDTH))
#define RATIO_Y (gfx_current_dimensions.height / (2.0f * HALF_SCREEN_HEIGHT))

#define MAX_BUFFERED 256
#define MAX_LIGHTS 2
#define MAX_VERTICES 64

#ifdef TARGET_PS2

// pack colors into 32-bit uints
#define GFX_PACK_COLORS 1
// do manual clipping
#define GFX_MANUAL_CLIPPING 1
// premultiply XYZ by 1/w
#define GFX_W_PREMULT 1
// round UVs up if they are non power of two
#define GFX_ROUND_NPOT_UV 1
// rapi doesn't have mirrored repeat
#define GFX_NO_MIRRORED_REPEAT 1
// only store fog intensity
#define GFX_FOG_INTENSITY_ONLY 1

#define GFX_COLOR_CONV(x) ((x) >> 1)
/* Bit-exact replacement for (int)((x) * 128.f) / 255 for all x in 0..255:
 * eliminates float mul + cvt.w.s + 37-cycle hardware integer divide. */
#define GFX_ALPHA_CONV(x) (((uint32_t)(x) + ((uint32_t)(x) == 255u)) >> 1)

#define GFX_TEXALPHA_CONV(x) ((int)x * 128 / 255)
#define GFX_TEXALPHA_BOOL(x) ((x) ? 0x80 : 0x00)

#define GFX_ALPHA_ONE  0x80
#define GFX_ALPHA_ZERO 0x00

#else

#define GFX_COLOR_CONV(x) ((x) / 255.f)
#define GFX_ALPHA_CONV(x) ((x) / 255.f)

#define GFX_TEXALPHA_CONV(x) x
#define GFX_TEXALPHA_BOOL(x) ((x) ? 0xFF : 0x00)

#define GFX_ALPHA_ONE  0xFF
#define GFX_ALPHA_ZERO 0x00

#endif

#ifdef GFX_W_PREMULT
# define GFX_OUT_COORD(x) (x * inv_w)
#else
# define GFX_OUT_COORD(x) (x)
#endif

enum {
    CLIP_NONE   = 0,
    CLIP_NEAR   = 1,
    CLIP_FAR    = 2,
    CLIP_TOP    = 4,
    CLIP_BOTTOM = 8,
    CLIP_RIGHT  = 16,
    CLIP_LEFT   = 32,
    CLIP_ALL    = 63,
#ifdef TARGET_PS2
    CLIP_GUARD  = 64,
#endif
};

typedef float vec4[4]    __attribute__((__aligned__(16)));
typedef float mat4[4][4] __attribute__((__aligned__(16)));

union RGBA {
    struct { uint8_t r, g, b, a; };
    uint32_t rgba;
};

struct XYWidthHeight {
    uint16_t x, y, width, height;
};

struct LoadedVertex {
    float x, y, z, w;
    float u, v;
    union RGBA color;
    uint8_t clip_rej;
#ifdef TARGET_PS2
    float inv_w;
    float x_ndc, y_ndc;
#endif
} __attribute__((__aligned__(16)));

struct TextureHashmapNode {
    struct TextureHashmapNode *next;
    
    const uint8_t *texture_addr;
    const uint8_t *palette_addr;
    uint8_t fmt, siz, pal_idx;
#ifdef TARGET_PS2
    uint16_t size_bytes;
    uint16_t line_size_bytes;
    uint32_t sig;
    uint32_t load_key;
#endif
    
    uint32_t texture_id;
    uint8_t cms, cmt;
    bool linear_filter;
};
static struct {
#ifdef TARGET_PS2
    struct TextureHashmapNode *hashmap[4096];
    struct TextureHashmapNode pool[2048];
#else
    struct TextureHashmapNode *hashmap[1024];
    struct TextureHashmapNode pool[512];
#endif
    uint32_t pool_pos;
} gfx_texture_cache;

struct ColorCombiner {
    uint32_t cc_id;
    struct ShaderProgram *prg;
    uint8_t shader_input_mapping[2][4];
    bool tex_decal;
#ifdef TARGET_PS2
    bool ps2_fold_k;
    bool ps2_fold_env_a;
#endif
};

#define MAX_COLOR_COMBINERS 256
static struct ColorCombiner color_combiner_pool[MAX_COLOR_COMBINERS];
static uint16_t color_combiner_pool_size;

static struct RSP {
    mat4 modelview_matrix_stack[11];
    uint8_t modelview_matrix_stack_size;
    
    mat4 MP_matrix;
    mat4 P_matrix;
    
    Light_t current_lights[MAX_LIGHTS + 1];
    vec4 current_lights_coeffs[MAX_LIGHTS];
    vec4 current_lookat_coeffs[2]; // lookat_x, lookat_y
    uint8_t current_num_lights; // includes ambient light
    bool lights_changed;
    
    uint32_t geometry_mode;
    int16_t fog_mul, fog_offset;
    
    struct {
        // U0.16
        uint16_t s, t;
    } texture_scaling_factor;
#ifdef TARGET_PS2
    uint8_t render_tile;
#endif
    
    struct LoadedVertex loaded_vertices[MAX_VERTICES + 4];
} rsp;

static struct RDP {
    const uint8_t *palette;
    uint16_t tlut_count;
    struct {
        const uint8_t *addr;
        uint8_t siz;
        uint8_t tile_number;
        uint32_t line_size_bytes;
#ifdef TARGET_PS2
        uint32_t img_width;
#endif
    } texture_to_load;
    struct {
        const uint8_t *addr;
#ifdef TARGET_PS2
        const uint8_t *cache_addr;
        uint32_t load_key;
        bool repack_needed;
        bool repack_odd_ci4;
        uint16_t repack_dram_stride;
        uint16_t repack_tmem_stride;
        uint16_t repack_uls_bytes;
        uint16_t repack_ult_px;
        uint16_t repack_copy_bytes;
        uint16_t repack_rows;
#endif
        uint32_t size_bytes;
    } loaded_texture[2];
    struct {
        uint8_t fmt;
        uint8_t siz;
        uint8_t palette;
        uint8_t cms, cmt;
        uint16_t uls, ult, lrs, lrt; // U10.2
        uint32_t line_size_bytes;
    } texture_tile;
#ifdef TARGET_PS2
    struct {
        uint8_t fmt;
        uint8_t siz;
        uint8_t palette;
        uint8_t cms, cmt;
        uint16_t uls, ult, lrs, lrt; // U10.2
        uint32_t line_size_bytes;
    } tiles[8];
#endif
    bool textures_changed[2];
    
    uint32_t other_mode_l, other_mode_h;
    uint32_t combine_mode;
    
    union RGBA env_color, prim_color, fog_color, fill_color, blend_color;
    struct XYWidthHeight viewport, scissor;
    bool viewport_or_scissor_changed;
    void *z_buf_address;
    void *color_image_address;
#ifdef TARGET_PS2
    /* [port] PS2: 2-cycle combine fold. The fold is recognised when the combine
     * command is decoded, but only applied when the primitive is drawn in
     * 2-cycle mode (the DL can set the cycle type after the combine). */
    bool ps2_fold_ok;
    uint32_t ps2_cc_folded;
#endif
} rdp;

static struct RenderingState {
    bool depth_test;
    bool depth_mask;
    bool decal_mode;
    bool alpha_blend;
    uint32_t shader_id;
    struct XYWidthHeight viewport, scissor;
    struct ShaderProgram *shader_program;
    struct TextureHashmapNode *textures[2];
} rendering_state;

struct GfxDimensions gfx_current_dimensions;

static bool dropped_frame;

static float buf_vbo[MAX_BUFFERED * (26 * 3)] __attribute__((__aligned__(16))); // 3 vertices in a triangle and 26 floats per vtx
static size_t buf_vbo_len;
static size_t buf_vbo_num_tris;

#ifdef TARGET_PS2
/* [port] PS2 pixels milestone: TEXTURES ARE NOT CONVERTED YET. Texels load
 * big-endian, so every textured draw samples garbage and the GS shows
 * nothing. Until the texture/TMEM phase lands, render FLAT: drop texture
 * state, force one colour input per vertex, and resolve TEXELn to the vertex
 * colour. The rapi mirrors this in gfx_ps2_create_and_load_new_shader so both
 * sides agree on the vertex layout. Set to 0 only together with the texture
 * conversion. */
int ps2_gfx_flat_shading = 0;
#endif

static struct GfxWindowManagerAPI *gfx_wapi;
static struct GfxRenderingAPI *gfx_rapi;

static inline uint32_t next_pot(uint32_t v) {
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    v++;
    return v;
}

static inline uint32_t is_pot(const uint32_t v) {
    return (v & (v - 1)) == 0;
}

static unsigned long get_time(void) {
    return 0;
}

static unsigned int g_dbg_tris_total, g_dbg_draws_total;
unsigned int ps2_gfx_take_tris(unsigned int *draws) { unsigned int v = g_dbg_tris_total; g_dbg_tris_total = 0; if (draws) { *draws = g_dbg_draws_total; g_dbg_draws_total = 0; } return v; }

#ifdef TARGET_PS2
extern int gfx_ps2_stream_begin_tri(uint32_t **out_dst, int *out_col_mode,
                                    float u_scale, float v_scale, float u_bias, float v_bias);
extern void gfx_ps2_stream_flush(void);
static size_t s_ps2_batch_tris = 0;

static inline void ps2_store_rgba_mmi(uint32_t *dst, uint32_t rgba) {
    /* Unpack 4 packed u8 bytes (r, g, b, a) into 4x u32 qword in 3 cycles */
    asm __volatile__ (
        "pextlb $8, $0, %0  \n"
        "pextlh $8, $0, $8  \n"
        "sq     $8, 0(%1)   \n"
        : : "r"(rgba), "r"(dst) : "$8", "memory"
    );
}
#endif

static void gfx_flush(void) {
#ifdef TARGET_PS2
    if (s_ps2_batch_tris > 0) {
        g_dbg_tris_total += (unsigned int)s_ps2_batch_tris;
        g_dbg_draws_total += 1;
        gfx_ps2_stream_flush();
        s_ps2_batch_tris = 0;
    }
#endif
    if (buf_vbo_len > 0) {
        int num = buf_vbo_num_tris;
#ifdef TARGET_PS2
        {   /* [triage] screen-space bbox of the queued triangle batch */
            static unsigned int fcnt;
            if (fcnt++ < 10) {
                float x0 = buf_vbo[0], y0 = buf_vbo[1];
                float x1 = buf_vbo[26], y1 = buf_vbo[27];
                float x2 = buf_vbo[52], y2 = buf_vbo[53];
                printf("[flush] tris=%d v=%.2f,%.2f %.2f,%.2f %.2f,%.2f | vp=%.1f,%.1f %.1fx%.1f sc=%.1f,%.1f %.1fx%.1f dim=%ux%u\n",
                       num, (double) x0, (double) y0, (double) x1, (double) y1, (double) x2, (double) y2,
                       (double) rdp.viewport.x, (double) rdp.viewport.y,
                       (double) rdp.viewport.width, (double) rdp.viewport.height,
                       (double) rdp.scissor.x, (double) rdp.scissor.y,
                       (double) rdp.scissor.width, (double) rdp.scissor.height,
                       (unsigned) gfx_current_dimensions.width, (unsigned) gfx_current_dimensions.height);
            }
        }
#endif
        g_dbg_tris_total += (unsigned int) num;
        g_dbg_draws_total += 1;
        unsigned long t0 = get_time();
        gfx_rapi->draw_triangles(buf_vbo, buf_vbo_len, buf_vbo_num_tris);
        buf_vbo_len = 0;
        buf_vbo_num_tris = 0;
        unsigned long t1 = get_time();
        /*if (t1 - t0 > 1000) {
            printf("f: %d %d\n", num, (int)(t1 - t0));
        }*/
    }
}

static struct ShaderProgram *gfx_lookup_or_create_shader_program(uint32_t shader_id) {
    struct ShaderProgram *prg = gfx_rapi->lookup_shader(shader_id);
    if (prg == NULL) {
        gfx_rapi->unload_shader(rendering_state.shader_program);
        prg = gfx_rapi->create_and_load_new_shader(shader_id);
        rendering_state.shader_program = prg;
        rendering_state.shader_id = shader_id;
    }
    return prg;
}

static void gfx_generate_cc(struct ColorCombiner *comb, uint32_t cc_id) {
    uint8_t c[2][4];
    uint32_t shader_id = (cc_id >> 24) << 24;
#ifdef TARGET_PS2
    shader_id = ((cc_id >> 24) & 0xF) << 24; /* bit 28 is the 2-cycle fold flag, not a shader option */
#endif
    uint8_t shader_input_mapping[2][4] = {{0}};
    for (int i = 0; i < 4; i++) {
        c[0][i] = (cc_id >> (i * 3)) & 7;
        c[1][i] = (cc_id >> (12 + i * 3)) & 7;
    }
    for (int i = 0; i < 2; i++) {
        if (c[i][0] == c[i][1] || c[i][2] == CC_0) {
            c[i][0] = c[i][1] = c[i][2] = 0;
        }
        uint8_t input_number[8] = {0};
        int next_input_number = SHADER_INPUT_1;
        for (int j = 0; j < 4; j++) {
            int val = 0;
            switch (c[i][j]) {
                case CC_0:
                    break;
                case CC_TEXEL0:
                    val = SHADER_TEXEL0;
                    break;
                case CC_TEXEL1:
                    val = SHADER_TEXEL1;
                    break;
                case CC_TEXEL0A:
                    val = SHADER_TEXEL0A;
                    break;
                case CC_PRIM:
                case CC_SHADE:
                case CC_ENV:
                case CC_LOD:
                    if (input_number[c[i][j]] == 0) {
                        shader_input_mapping[i][next_input_number - 1] = c[i][j];
                        input_number[c[i][j]] = next_input_number++;
                    }
                    val = input_number[c[i][j]];
                    break;
            }
            shader_id |= val << (i * 12 + j * 3);
        }
    }
    comb->cc_id = cc_id;
#ifdef TARGET_PS2
    comb->ps2_fold_k = (cc_id & (1u << 28)) != 0;
    comb->ps2_fold_env_a = (cc_id & (1u << 29)) != 0;
#endif
    comb->prg = gfx_lookup_or_create_shader_program(shader_id);
    comb->tex_decal = (shader_id == 0x01200A00 || shader_id == 0x0000038D || shader_id == 0x0120038D); // HACK: use flags for this
    memcpy(comb->shader_input_mapping, shader_input_mapping, sizeof(shader_input_mapping));
}

static struct ColorCombiner *gfx_lookup_or_create_color_combiner(uint32_t cc_id) {
    static struct ColorCombiner *prev_combiner;
    if (prev_combiner != NULL && prev_combiner->cc_id == cc_id) {
        return prev_combiner;
    }
    
    for (size_t i = 0; i < color_combiner_pool_size; i++) {
        if (color_combiner_pool[i].cc_id == cc_id) {
            return prev_combiner = &color_combiner_pool[i];
        }
    }
    gfx_flush();
    if (color_combiner_pool_size >= MAX_COLOR_COMBINERS) {
        color_combiner_pool_size = MAX_COLOR_COMBINERS - 1;
    }
    struct ColorCombiner *comb = &color_combiner_pool[color_combiner_pool_size++];
    gfx_generate_cc(comb, cc_id);
    return prev_combiner = comb;
}

#ifdef TARGET_PS2
extern bool gfx_ps2_tex_cache_near_full(void);
static volatile int s_pending_tex_cache_clear = 0;

void gfx_texture_cache_clear(void) {
    /* Defer the actual flush to the render thread at the start of gfx_run()
     * so we never race with in-flight gsKit/VU1/texture-cache access. */
    s_pending_tex_cache_clear = 1;
}

static void gfx_texture_cache_clear_now(void) {
    if (gfx_rapi && gfx_rapi->flush_textures) gfx_rapi->flush_textures();
    gfx_texture_cache.pool_pos = 0;
    memset(gfx_texture_cache.hashmap, 0, sizeof(gfx_texture_cache.hashmap));
    memset(gfx_texture_cache.pool, 0, sizeof(gfx_texture_cache.pool));
    rdp.textures_changed[0] = true;
    rdp.textures_changed[1] = true;
    rendering_state.textures[0] = NULL;
    rendering_state.textures[1] = NULL;
}

static inline uint32_t ps2_tex_sig(const uint8_t *addr, uint32_t sz, const uint8_t *pal) {
    uint32_t h = sz * 2654435761u;
    if (addr && sz >= 4) {
        uint32_t w0 = ((uint32_t)addr[0]) | ((uint32_t)addr[1] << 8) | ((uint32_t)addr[2] << 16) | ((uint32_t)addr[3] << 24);
        uint32_t wm = ((uint32_t)addr[sz >> 1]) | ((uint32_t)addr[(sz >> 1) + 1] << 8);
        uint32_t we = ((uint32_t)addr[sz - 4]) | ((uint32_t)addr[sz - 3] << 8) | ((uint32_t)addr[sz - 2] << 16) | ((uint32_t)addr[sz - 1] << 24);
        h ^= w0;
        h = (h << 13) | (h >> 19);
        h ^= (wm * 2246822519u) ^ we;
    }
    if (pal) {
        uint32_t p0 = ((uint32_t)pal[0]) | ((uint32_t)pal[1] << 8) | ((uint32_t)pal[2] << 16) | ((uint32_t)pal[3] << 24);
        uint32_t p1 = ((uint32_t)pal[12]) | ((uint32_t)pal[13] << 8) | ((uint32_t)pal[14] << 16) | ((uint32_t)pal[15] << 24);
        h ^= (p0 * 3266489917u) ^ p1;
    }
    return h;
}
static inline uint32_t ps2_tex_sig_tile(int tile, uint32_t sz, const uint8_t *pal) {
    /* Keep one signature domain for the entire loaded-texture lifetime:
     * strided G_LOADTILE loads (load_key != 0) always hash the original DRAM
     * rows even after a cache miss repacks into s_ps2_load_tile_buf. */
    if (rdp.loaded_texture[tile].load_key == 0) {
        return ps2_tex_sig(rdp.loaded_texture[tile].addr, sz, pal);
    }
    const uint8_t *src = rdp.loaded_texture[tile].cache_addr;
    const uint32_t dstride = rdp.loaded_texture[tile].repack_dram_stride;
    const uint32_t uls_b = rdp.loaded_texture[tile].repack_uls_bytes;
    const uint32_t ult_p = rdp.loaded_texture[tile].repack_ult_px;
    const uint32_t cbytes = rdp.loaded_texture[tile].repack_copy_bytes;
    const uint32_t rows = rdp.loaded_texture[tile].repack_rows;
    uint32_t h = (sz * 2654435761u) ^ (rdp.loaded_texture[tile].load_key * 2246822519u);
    if (src && rows > 0 && cbytes > 0) {
        const uint8_t *r0 = src + ult_p * dstride + uls_b;
        const uint8_t *rm = src + (ult_p + (rows >> 1)) * dstride + uls_b;
        const uint8_t *re = src + (ult_p + rows - 1u) * dstride + uls_b;
        uint32_t w0 = r0[0];
        if (cbytes >= 4) w0 |= ((uint32_t)r0[1] << 8) | ((uint32_t)r0[2] << 16) | ((uint32_t)r0[3] << 24);
        else if (cbytes >= 2) w0 |= ((uint32_t)r0[1] << 8);
        uint32_t wm = rm[cbytes >> 1];
        if ((cbytes >> 1) + 1u < cbytes) wm |= ((uint32_t)rm[(cbytes >> 1) + 1u] << 8);
        uint32_t we = re[cbytes - 1u];
        if (cbytes >= 4) we = ((uint32_t)re[cbytes - 4u]) | ((uint32_t)re[cbytes - 3u] << 8) | ((uint32_t)re[cbytes - 2u] << 16) | ((uint32_t)re[cbytes - 1u] << 24);
        h ^= w0;
        h = (h << 13) | (h >> 19);
        h ^= (wm * 2246822519u) ^ we;
    }
    if (pal) {
        uint32_t p0 = ((uint32_t)pal[0]) | ((uint32_t)pal[1] << 8) | ((uint32_t)pal[2] << 16) | ((uint32_t)pal[3] << 24);
        uint32_t p1 = ((uint32_t)pal[12]) | ((uint32_t)pal[13] << 8) | ((uint32_t)pal[14] << 16) | ((uint32_t)pal[15] << 24);
        h ^= (p0 * 3266489917u) ^ p1;
    }
    return h;
}
#endif

static bool gfx_texture_cache_lookup(int tile, struct TextureHashmapNode **n, const uint8_t *orig_addr, uint32_t fmt, uint32_t siz) {
#ifdef TARGET_PS2
    const bool is_ci = (fmt == G_IM_FMT_CI) || (fmt == G_IM_FMT_RGBA && siz == G_IM_SIZ_4b);
    const uint8_t *pal_addr = is_ci ? rdp.palette : NULL;
    uint8_t pal_idx = (is_ci && siz == G_IM_SIZ_4b) ? rdp.texture_tile.palette : 0;
    uint16_t sz_bytes = (uint16_t)rdp.loaded_texture[tile].size_bytes;
    uint16_t line_bytes = (uint16_t)rdp.texture_tile.line_size_bytes;
    uint32_t load_key = rdp.loaded_texture[tile].load_key;
    uint32_t sig = ps2_tex_sig_tile(tile, sz_bytes, pal_addr);
    size_t hash = (uintptr_t)orig_addr ^ ((uintptr_t)pal_addr >> 2) ^ ((size_t)pal_idx << 8) ^ ((size_t)load_key * 2654435761u);
    hash = (hash >> 5) & 0xfff;
#else
    const uint8_t *pal_addr = (fmt == G_IM_FMT_CI) ? rdp.palette : NULL;
    uint8_t pal_idx = (fmt == G_IM_FMT_CI && siz == G_IM_SIZ_4b) ? rdp.texture_tile.palette : 0;
    size_t hash = (uintptr_t)orig_addr ^ ((uintptr_t)pal_addr >> 2) ^ ((size_t)pal_idx << 8);
    hash = (hash >> 5) & 0x3ff;
#endif
    struct TextureHashmapNode **node = &gfx_texture_cache.hashmap[hash];
    while (*node != NULL && *node - gfx_texture_cache.pool < (int)gfx_texture_cache.pool_pos) {
        if ((*node)->texture_addr == orig_addr && (*node)->fmt == fmt && (*node)->siz == siz &&
            (*node)->palette_addr == pal_addr && (*node)->pal_idx == pal_idx
#ifdef TARGET_PS2
            && (*node)->size_bytes == sz_bytes && (*node)->line_size_bytes == line_bytes
            && (*node)->load_key == load_key && (*node)->sig == sig
#endif
        ) {
            gfx_rapi->select_texture(tile, (*node)->texture_id);
            *n = *node;
            return true;
        }
        node = &(*node)->next;
    }
    if (gfx_texture_cache.pool_pos == sizeof(gfx_texture_cache.pool) / sizeof(struct TextureHashmapNode)
#ifdef TARGET_PS2
        || gfx_ps2_tex_cache_near_full()
#endif
    ) {
        // Pool is full (or EE texture cache nearly full). Invalidate everything and start over.
        if (gfx_rapi->flush_textures) gfx_rapi->flush_textures();
        gfx_texture_cache.pool_pos = 0;
        memset(gfx_texture_cache.hashmap, 0, sizeof(gfx_texture_cache.hashmap));
        memset(gfx_texture_cache.pool, 0, sizeof(gfx_texture_cache.pool));
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
        rendering_state.textures[0] = NULL;
        rendering_state.textures[1] = NULL;
        node = &gfx_texture_cache.hashmap[hash];
        //puts("Clearing texture cache");
    }
    *node = &gfx_texture_cache.pool[gfx_texture_cache.pool_pos++];
    if ((*node)->texture_addr == NULL) {
        (*node)->texture_id = gfx_rapi->new_texture();
    }
    gfx_rapi->select_texture(tile, (*node)->texture_id);
    gfx_rapi->set_sampler_parameters(tile, false, 0, 0);
    (*node)->cms = 0;
    (*node)->cmt = 0;
    (*node)->linear_filter = false;
    (*node)->next = NULL;
    (*node)->texture_addr = orig_addr;
    (*node)->palette_addr = pal_addr;
    (*node)->fmt = fmt;
    (*node)->siz = siz;
    (*node)->pal_idx = pal_idx;
#ifdef TARGET_PS2
    (*node)->size_bytes = sz_bytes;
    (*node)->line_size_bytes = line_bytes;
    (*node)->sig = sig;
    (*node)->load_key = load_key;
#endif
    *n = *node;
    return false;
}

#ifdef TARGET_PS2
/* Use EE 16 KiB Scratchpad RAM (0x70000000) for texture conversion when the
 * output fits (all standard N64 <= 4 KiB TMEM textures), avoiding D-cache
 * thrashing; fall back to s_ps2_tex_import_buf for oversized textures. */
#define PS2_SPR_TEX_BUF ((uint8_t *)0x70000000u)
#define PS2_SPR_TEX_MAX 16384u
static uint8_t s_ps2_tex_import_buf[32768] __attribute__((aligned(16)));
static inline uint8_t *ps2_tex_scratch(uint32_t bytes) {
    if (bytes <= PS2_SPR_TEX_MAX) {
        /* Ensure any in-flight SPR->VIF1 DMA finishes before reusing SPR */
        while (*(volatile uint32_t *)0x10009000u & 0x100u) { }
        return PS2_SPR_TEX_BUF;
    }
    return s_ps2_tex_import_buf;
}
#else
static uint8_t s_ps2_tex_import_buf[32768] __attribute__((aligned(16)));
static inline uint8_t *ps2_tex_scratch(uint32_t bytes) { (void)bytes; return s_ps2_tex_import_buf; }
#endif

static inline void import_texture_rgba16_convert(const uint32_t width, const uint32_t height, const int tile) {
    uint8_t *rgba32_buf = ps2_tex_scratch(rdp.loaded_texture[tile].size_bytes * 2);

    for (uint32_t i = 0; i < rdp.loaded_texture[tile].size_bytes / 2; i++) {
        uint16_t col16 = (rdp.loaded_texture[tile].addr[2 * i] << 8) | rdp.loaded_texture[tile].addr[2 * i + 1];
        uint8_t a = col16 & 1;
        uint8_t r = col16 >> 11;
        uint8_t g = (col16 >> 6) & 0x1f;
        uint8_t b = (col16 >> 1) & 0x1f;
        rgba32_buf[4*i + 0] = SCALE_5_8(r);
        rgba32_buf[4*i + 1] = SCALE_5_8(g);
        rgba32_buf[4*i + 2] = SCALE_5_8(b);
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_BOOL(a);
    }
    
    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static inline void import_texture_rgba16_swap(const uint32_t width, const uint32_t height, const int tile) {
    uint32_t npix = width * height;
    if (npix > sizeof(s_ps2_tex_import_buf) / 2) npix = sizeof(s_ps2_tex_import_buf) / 2;
    uint16_t *rgba16_buf = (uint16_t *) ps2_tex_scratch(npix * 2);

    for (uint32_t i = 0; i < npix; i++) {
        const uint16_t col16 = (rdp.loaded_texture[tile].addr[2 * i] << 8) | rdp.loaded_texture[tile].addr[2 * i + 1];
        const uint8_t a = col16 & 1;
        const uint8_t r = (col16 >> 11) & 0x1f;
        const uint8_t g = (col16 >>  6) & 0x1f;
        const uint8_t b = (col16 >>  1) & 0x1f;
        rgba16_buf[i] = (a << 15)  | (b << 10)  | (g << 5) | (r);
    }

    gfx_rapi->upload_texture_ext((uint8_t *)rgba16_buf, width, height, G_IM_FMT_RGBA, G_IM_SIZ_16b, NULL);
}

static void import_texture_rgba16(int tile) {
    const uint32_t width = rdp.texture_tile.line_size_bytes / 2;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
#ifdef TARGET_PS2
    uint32_t tile_h = (rdp.texture_tile.lrt - rdp.texture_tile.ult + 4) >> 2;
    if (tile_h > 0 && height > tile_h) height = tile_h;
    if (width == 0 || height == 0) return;
#endif

    if (gfx_rapi->upload_texture_ext)
        import_texture_rgba16_swap(width, height, tile);
    else
        import_texture_rgba16_convert(width, height, tile);
}

static void import_texture_rgba32(int tile) {
    uint32_t width = rdp.texture_tile.line_size_bytes / 2;
    uint32_t height = (rdp.loaded_texture[tile].size_bytes / 2) / rdp.texture_tile.line_size_bytes;
#ifdef TARGET_PS2
    uint8_t *rgba32_buf = s_ps2_tex_import_buf;
    const uint8_t *src = rdp.loaded_texture[tile].addr;
    uint32_t npix = width * height;
    if (npix > sizeof(s_ps2_tex_import_buf) / 4) npix = sizeof(s_ps2_tex_import_buf) / 4;
    for (uint32_t i = 0; i < npix; i++) {
        rgba32_buf[4*i + 0] = src[4*i + 0];
        rgba32_buf[4*i + 1] = src[4*i + 1];
        rgba32_buf[4*i + 2] = src[4*i + 2];
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_CONV(src[4*i + 3]);
    }
    gfx_rapi->upload_texture(rgba32_buf, width, height);
#else
    gfx_rapi->upload_texture(rdp.loaded_texture[tile].addr, width, height);
#endif
}

static void import_texture_ia4(int tile) {
    uint8_t *rgba32_buf = s_ps2_tex_import_buf;
    
    for (uint32_t i = 0; i < rdp.loaded_texture[tile].size_bytes * 2; i++) {
        uint8_t byte = rdp.loaded_texture[tile].addr[i / 2];
        uint8_t part = (byte >> (4 - (i % 2) * 4)) & 0xf;
        uint8_t intensity = part >> 1;
        uint8_t alpha = part & 1;
        uint8_t r = intensity;
        uint8_t g = intensity;
        uint8_t b = intensity;
        rgba32_buf[4*i + 0] = SCALE_3_8(r);
        rgba32_buf[4*i + 1] = SCALE_3_8(g);
        rgba32_buf[4*i + 2] = SCALE_3_8(b);
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_BOOL(alpha);
    }
    
    uint32_t width = rdp.texture_tile.line_size_bytes * 2;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
    
    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static void import_texture_ia8(int tile) {
    uint8_t *rgba32_buf = s_ps2_tex_import_buf;

#ifdef GFX_NO_MIRRORED_REPEAT
    // mirror the texture by hand

    const uint32_t orig_width = rdp.texture_tile.line_size_bytes;
    const uint32_t orig_height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
    const uint32_t width = (rdp.texture_tile.cms & G_TX_MIRROR) ? orig_width * 2 : orig_width;
    const uint32_t height = (rdp.texture_tile.cmt & G_TX_MIRROR) ? orig_height * 2 : orig_height;
    const uint8_t src_stride = orig_width;

    register uint32_t src, dst = 0, src_base = 0, x;
    
    for (uint32_t y = 0; y < height; ++y) {
        src = src_base;
        for (x = 0; x < orig_width; ++x, dst += 4, ++src) {
            uint8_t intensity = rdp.loaded_texture[tile].addr[src] >> 4;
            uint8_t alpha = rdp.loaded_texture[tile].addr[src] & 0xf;
            uint8_t r = intensity;
            uint8_t g = intensity;
            uint8_t b = intensity;
            alpha = SCALE_4_8(alpha);
            rgba32_buf[dst + 0] = SCALE_4_8(r);
            rgba32_buf[dst + 1] = SCALE_4_8(g);
            rgba32_buf[dst + 2] = SCALE_4_8(b);
            rgba32_buf[dst + 3] = GFX_TEXALPHA_CONV(alpha);
        }
        --src;
        for (x = orig_width; x < width; ++x, dst += 4, --src) {
            uint8_t intensity = rdp.loaded_texture[tile].addr[src] >> 4;
            uint8_t alpha = rdp.loaded_texture[tile].addr[src] & 0xf;
            uint8_t r = intensity;
            uint8_t g = intensity;
            uint8_t b = intensity;
            alpha = SCALE_4_8(alpha);
            rgba32_buf[dst + 0] = SCALE_4_8(r);
            rgba32_buf[dst + 1] = SCALE_4_8(g);
            rgba32_buf[dst + 2] = SCALE_4_8(b);
            rgba32_buf[dst + 3] = GFX_TEXALPHA_CONV(alpha);
        }
        if (y < orig_height - 1)   src_base += src_stride;
        else if (y >= orig_height) src_base -= src_stride;
    }
#else
    for (uint32_t i = 0; i < rdp.loaded_texture[tile].size_bytes; i++) {
        uint8_t intensity = rdp.loaded_texture[tile].addr[i] >> 4;
        uint8_t alpha = rdp.loaded_texture[tile].addr[i] & 0xf;
        uint8_t r = intensity;
        uint8_t g = intensity;
        uint8_t b = intensity;
        alpha = SCALE_4_8(alpha);
        rgba32_buf[4*i + 0] = SCALE_4_8(r);
        rgba32_buf[4*i + 1] = SCALE_4_8(g);
        rgba32_buf[4*i + 2] = SCALE_4_8(b);
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_CONV(alpha);
    }
    
    uint32_t width = rdp.texture_tile.line_size_bytes;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
#endif
    
    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static void import_texture_ia16(int tile) {
    uint8_t *rgba32_buf = s_ps2_tex_import_buf;
    
    for (uint32_t i = 0; i < rdp.loaded_texture[tile].size_bytes / 2; i++) {
        uint8_t intensity = rdp.loaded_texture[tile].addr[2 * i];
        uint8_t alpha = rdp.loaded_texture[tile].addr[2 * i + 1];
        uint8_t r = intensity;
        uint8_t g = intensity;
        uint8_t b = intensity;
        rgba32_buf[4*i + 0] = r;
        rgba32_buf[4*i + 1] = g;
        rgba32_buf[4*i + 2] = b;
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_CONV(alpha);
    }
    
    uint32_t width = rdp.texture_tile.line_size_bytes / 2;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
    
    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static void import_texture_i4(int tile) {
    uint8_t *rgba32_buf = s_ps2_tex_import_buf;

    for (uint32_t i = 0; i < rdp.loaded_texture[tile].size_bytes * 2; i++) {
        uint8_t byte = rdp.loaded_texture[tile].addr[i / 2];
        uint8_t part = (byte >> (4 - (i % 2) * 4)) & 0xf;
        uint8_t intensity = part;
        uint8_t r = intensity;
        uint8_t g = intensity;
        uint8_t b = intensity;
        rgba32_buf[4*i + 0] = SCALE_4_8(r);
        rgba32_buf[4*i + 1] = SCALE_4_8(g);
        rgba32_buf[4*i + 2] = SCALE_4_8(b);
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_CONV(SCALE_4_8(intensity));
    }

    uint32_t width = rdp.texture_tile.line_size_bytes * 2;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;

    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static void import_texture_i8(int tile) {
    uint8_t *rgba32_buf = s_ps2_tex_import_buf;

    for (uint32_t i = 0; i < rdp.loaded_texture[tile].size_bytes; i++) {
        uint8_t intensity = rdp.loaded_texture[tile].addr[i];
        uint8_t r = intensity;
        uint8_t g = intensity;
        uint8_t b = intensity;
        rgba32_buf[4*i + 0] = r;
        rgba32_buf[4*i + 1] = g;
        rgba32_buf[4*i + 2] = b;
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_CONV(intensity);
    }

    uint32_t width = rdp.texture_tile.line_size_bytes;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;

    gfx_rapi->upload_texture(rgba32_buf, width, height);
}


static void import_texture_ci4(int tile) {
    if (rdp.palette == NULL) return;
    uint32_t width = rdp.texture_tile.line_size_bytes * 2;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
    uint32_t tile_h = (rdp.texture_tile.lrt - rdp.texture_tile.ult + 4) >> 2;
    if (tile_h > 0 && height > tile_h) height = tile_h;
    if (width == 0 || height == 0) return;
    /* gDPLoadTLUT_pal16 passes a 16-entry palette directly while setting
     * tile.palette to its TMEM slot (0,4,8,12). Only offset into rdp.palette
     * when a larger (e.g. 256-entry) TLUT was loaded. */
    uint32_t pal_base = (uint32_t)rdp.texture_tile.palette << 4;
    if (pal_base + 16 > rdp.tlut_count) pal_base = 0;

#ifdef TARGET_PS2
    if (gfx_rapi->upload_texture_ext && width > 0 && height > 0) {
        /* Decode CI4 -> native GS_PSM_CT16 (RGBA5551) in EE Scratchpad RAM.
         * Avoids GS PSMT4 TBW/CLUT alignment quirks on small sprites (e.g. 32x27
         * Jinjo HUD icons) while using 2x less VRAM/DMA than CT32. */
        uint16_t lut[16];
        for (uint32_t c = 0; c < 16; c++) {
            uint32_t idx = pal_base + c;
            uint16_t col16 = (rdp.palette[idx * 2] << 8) | rdp.palette[idx * 2 + 1];
            uint8_t a = col16 & 1;
            uint8_t r = (col16 >> 11) & 0x1f;
            uint8_t g = (col16 >> 6) & 0x1f;
            uint8_t b = (col16 >> 1) & 0x1f;
            lut[c] = (uint16_t)((a << 15) | (b << 10) | (g << 5) | r);
        }
        uint32_t npix = width * height;
        if (npix > sizeof(s_ps2_tex_import_buf) / 2) npix = sizeof(s_ps2_tex_import_buf) / 2;
        uint16_t *dst = (uint16_t *)ps2_tex_scratch(npix * 2);
        const uint8_t *src = rdp.loaded_texture[tile].addr;
        uint32_t pairs = npix >> 1;
        for (uint32_t i = 0; i < pairs; i++) {
            uint8_t b = src[i];
            dst[2 * i + 0] = lut[b >> 4];
            dst[2 * i + 1] = lut[b & 0xf];
        }
        if (npix & 1) {
            dst[npix - 1] = lut[src[pairs] >> 4];
        }
        gfx_rapi->upload_texture_ext((const uint8_t *)dst, width, height,
                                     G_IM_FMT_RGBA, G_IM_SIZ_16b, NULL);
        return;
    }
#endif

    uint8_t *rgba32_buf = s_ps2_tex_import_buf;
    uint32_t npix = width * height;
    if (npix > sizeof(s_ps2_tex_import_buf) / 4) npix = sizeof(s_ps2_tex_import_buf) / 4;

    for (uint32_t i = 0; i < npix; i++) {
        uint8_t byte = rdp.loaded_texture[tile].addr[i / 2];
        uint32_t idx = pal_base | ((byte >> (4 - (i % 2) * 4)) & 0xf);
        uint16_t col16 = (rdp.palette[idx * 2] << 8) | rdp.palette[idx * 2 + 1]; // Big endian load
        uint8_t a = col16 & 1;
        uint8_t r = col16 >> 11;
        uint8_t g = (col16 >> 6) & 0x1f;
        uint8_t b = (col16 >> 1) & 0x1f;
        rgba32_buf[4*i + 0] = SCALE_5_8(r);
        rgba32_buf[4*i + 1] = SCALE_5_8(g);
        rgba32_buf[4*i + 2] = SCALE_5_8(b);
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_BOOL(a);
    }
    
    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static void import_texture_ci8(int tile) {
    if (rdp.palette == NULL) return;
    uint32_t width = rdp.texture_tile.line_size_bytes;
    uint32_t height = rdp.loaded_texture[tile].size_bytes / rdp.texture_tile.line_size_bytes;
#ifdef TARGET_PS2
    uint32_t tile_h = (rdp.texture_tile.lrt - rdp.texture_tile.ult + 4) >> 2;
    if (tile_h > 0 && height > tile_h) height = tile_h;
    if (width == 0 || height == 0) return;

    if (gfx_rapi->upload_texture_ext) {
        /* Decode CI8 -> native GS_PSM_CT16 (RGBA5551) in EE Scratchpad RAM.
         * Avoids GS PSMT8 + CT16 CSM1 CLUT layout mismatches while still using
         * 2x less VRAM/DMA than CT32. */
        uint16_t lut[256];
        for (uint32_t idx = 0; idx < 256; idx++) {
            uint16_t col16 = (rdp.palette[idx * 2] << 8) | rdp.palette[idx * 2 + 1];
            uint8_t a = col16 & 1;
            uint8_t r = (col16 >> 11) & 0x1f;
            uint8_t g = (col16 >> 6) & 0x1f;
            uint8_t b = (col16 >> 1) & 0x1f;
            lut[idx] = (uint16_t)((a << 15) | (b << 10) | (g << 5) | r);
        }
        uint32_t npix = width * height;
        if (npix > sizeof(s_ps2_tex_import_buf) / 2) npix = sizeof(s_ps2_tex_import_buf) / 2;
        uint16_t *dst = (uint16_t *)ps2_tex_scratch(npix * 2);
        const uint8_t *src = rdp.loaded_texture[tile].addr;
        for (uint32_t i = 0; i < npix; i++) {
            dst[i] = lut[src[i]];
        }
        gfx_rapi->upload_texture_ext((const uint8_t *)dst, width, height,
                                     G_IM_FMT_RGBA, G_IM_SIZ_16b, NULL);
        return;
    }
#endif

    uint8_t *rgba32_buf = s_ps2_tex_import_buf;
    uint32_t npix = rdp.loaded_texture[tile].size_bytes;
    if (npix > sizeof(s_ps2_tex_import_buf) / 4) npix = sizeof(s_ps2_tex_import_buf) / 4;

    for (uint32_t i = 0; i < npix; i++) {
        uint8_t idx = rdp.loaded_texture[tile].addr[i];
        uint16_t col16 = (rdp.palette[idx * 2] << 8) | rdp.palette[idx * 2 + 1]; // Big endian load
        uint8_t a = col16 & 1;
        uint8_t r = col16 >> 11;
        uint8_t g = (col16 >> 6) & 0x1f;
        uint8_t b = (col16 >> 1) & 0x1f;
        rgba32_buf[4*i + 0] = SCALE_5_8(r);
        rgba32_buf[4*i + 1] = SCALE_5_8(g);
        rgba32_buf[4*i + 2] = SCALE_5_8(b);
        rgba32_buf[4*i + 3] = GFX_TEXALPHA_BOOL(a);
    }
    
    gfx_rapi->upload_texture(rgba32_buf, width, height);
}

static void import_texture(int tile) {
    uint8_t fmt = rdp.texture_tile.fmt;
    uint8_t siz = rdp.texture_tile.siz;

#ifdef TARGET_PS2
    /* [port] PS2: guard against line_size_bytes == 0 (MIPS divu traps on /0)
     * and NULL texture pointers (e.g. unresolved segment). */
    if (rdp.texture_tile.line_size_bytes == 0 || rdp.loaded_texture[tile].addr == NULL ||
        rdp.loaded_texture[tile].size_bytes == 0) {
        return;
    }
#endif
    
#ifdef TARGET_PS2
    const uint8_t *cache_key = rdp.loaded_texture[tile].cache_addr
        ? rdp.loaded_texture[tile].cache_addr
        : rdp.loaded_texture[tile].addr;
    if (gfx_texture_cache_lookup(tile, &rendering_state.textures[tile], cache_key, fmt, siz)) {
        return;
    }
    /* Lazy G_LOADTILE row repack: only run on texture-cache miss! */
    if (rdp.loaded_texture[tile].repack_needed) {
        static uint8_t s_ps2_load_tile_buf[2][4096] __attribute__((aligned(16)));
        uint8_t *dst = s_ps2_load_tile_buf[tile];
        const uint8_t *src = rdp.loaded_texture[tile].cache_addr;
        const uint32_t dram_stride = rdp.loaded_texture[tile].repack_dram_stride;
        const uint32_t tmem_stride = rdp.loaded_texture[tile].repack_tmem_stride;
        const uint32_t uls_bytes = rdp.loaded_texture[tile].repack_uls_bytes;
        const uint32_t ult_px = rdp.loaded_texture[tile].repack_ult_px;
        const uint32_t copy_bytes = rdp.loaded_texture[tile].repack_copy_bytes;
        const uint32_t rows = rdp.loaded_texture[tile].repack_rows;
        const bool odd_ci4 = rdp.loaded_texture[tile].repack_odd_ci4;
        for (uint32_t r = 0; r < rows; r++) {
            uint8_t *drow = dst + r * tmem_stride;
            if (copy_bytes > 0) {
                const uint8_t *srow = src + (ult_px + r) * dram_stride + uls_bytes;
                if (!odd_ci4) {
                    memcpy(drow, srow, copy_bytes);
                } else {
                    for (uint32_t x = 0; x < copy_bytes; x++) {
                        uint8_t hi = (uint8_t)((srow[x] & 0x0Fu) << 4);
                        uint8_t lo = (uls_bytes + x + 1u < dram_stride) ? (uint8_t)(srow[x + 1u] >> 4) : 0u;
                        drow[x] = hi | lo;
                    }
                }
            }
            if (copy_bytes < tmem_stride) {
                memset(drow + copy_bytes, 0, tmem_stride - copy_bytes);
            }
        }
        uint32_t filled = rows * tmem_stride;
        uint32_t sz = rdp.loaded_texture[tile].size_bytes;
        if (filled < sz) {
            memset(dst + filled, 0, sz - filled);
        }
        rdp.loaded_texture[tile].addr = dst;
        rdp.loaded_texture[tile].repack_needed = false;
    }
#else
    if (gfx_texture_cache_lookup(tile, &rendering_state.textures[tile], rdp.loaded_texture[tile].addr, fmt, siz)) {
        return;
    }
#endif
    
    int t0 = get_time();
    ps2_prof_push(PS2_PROF_TEX);
    if (fmt == G_IM_FMT_RGBA) {
        if (siz == G_IM_SIZ_16b) {
            import_texture_rgba16(tile);
        } else if (siz == G_IM_SIZ_32b) {
            import_texture_rgba32(tile);
        } else if (siz == G_IM_SIZ_4b) {
            /* [port] PS2: func_80348044() loads CI4 HUD sprites (air/health
             * honeycombs) with G_IM_FMT_RGBA + G_IM_SIZ_4b + G_TT_RGBA16. */
            import_texture_ci4(tile);
        } else {
            static int s_warn; if (s_warn++ < 10) printf("[tex] unsupported fmt=%u siz=%u\n", fmt, siz);
            ps2_prof_pop();
            return;
        }
    } else if (fmt == G_IM_FMT_IA) {
        if (siz == G_IM_SIZ_4b) {
            import_texture_ia4(tile);
        } else if (siz == G_IM_SIZ_8b) {
            import_texture_ia8(tile);
        } else if (siz == G_IM_SIZ_16b) {
            import_texture_ia16(tile);
        } else {
            static int s_warn; if (s_warn++ < 10) printf("[tex] unsupported fmt=%u siz=%u\n", fmt, siz);
            ps2_prof_pop();
            return;
        }
    } else if (fmt == G_IM_FMT_CI) {
        if (siz == G_IM_SIZ_4b) {
            import_texture_ci4(tile);
        } else if (siz == G_IM_SIZ_8b) {
            import_texture_ci8(tile);
        } else {
            static int s_warn; if (s_warn++ < 10) printf("[tex] unsupported fmt=%u siz=%u\n", fmt, siz);
            ps2_prof_pop();
            return;
        }
    } else if (fmt == G_IM_FMT_I) {
        if (siz == G_IM_SIZ_4b) {
            import_texture_i4(tile);
        } else if (siz == G_IM_SIZ_8b) {
            import_texture_i8(tile);
        } else {
            static int s_warn; if (s_warn++ < 10) printf("[tex] unsupported fmt=%u siz=%u\n", fmt, siz);
            ps2_prof_pop();
            return;
        }
    } else {
        static int s_warn; if (s_warn++ < 10) printf("[tex] unsupported fmt=%u siz=%u\n", fmt, siz);
        ps2_prof_pop();
        return;
    }
    ps2_prof_pop();
    int t1 = get_time();
    //printf("Time diff: %d\n", t1 - t0);
}

static void gfx_normalize_vector(vec4 v) {
#if defined(TARGET_PS2)
    asm __volatile__ (
        "lqc2      $vf1, 0x00(%0)    \n"
        "vmul.xyz  $vf2, $vf1, $vf1  \n"
        "vmulax.w  $ACC, $vf0, $vf2  \n"
        "vmadday.w $ACC, $vf0, $vf2  \n"
        "vmaddz.w  $vf2, $vf0, $vf2  \n"
        "vrsqrt    $Q, $vf0w, $vf2w  \n"
        "vsub.w    $vf1, $vf0, $vf0  \n"
        "vwaitq                      \n"
        "vmulq.xyz $vf1, $vf1, $Q    \n"
        "sqc2      $vf1, 0x00(%0)    \n"
        : : "r" (v) : "memory"
    );
#else
    const float s = 1.f / sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    v[0] *= s;
    v[1] *= s;
    v[2] *= s;
#endif
}

static void gfx_transposed_matrix_mul(vec4 res, const vec4 a, const mat4 b) {
    res[0] = a[0] * b[0][0] + a[1] * b[0][1] + a[2] * b[0][2];
    res[1] = a[0] * b[1][0] + a[1] * b[1][1] + a[2] * b[1][2];
    res[2] = a[0] * b[2][0] + a[1] * b[2][1] + a[2] * b[2][2];
}

static void calculate_normal_dir(const Light_t *light, vec4 coeffs) {
    const vec4 light_dir = {
        light->dir[0] / 127.0f,
        light->dir[1] / 127.0f,
        light->dir[2] / 127.0f,
        0.f
    };
    gfx_transposed_matrix_mul(coeffs, light_dir, rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1]);
    gfx_normalize_vector(coeffs);
}

static void gfx_matrix_mul(mat4 res, const mat4 a, const mat4 b) {
#if defined(TARGET_PS2)
    /* VU0 computes all 4 output rows into $vf1-$vf4 before any store, so
     * writing directly to res is alias-safe even when res == a or res == b. */
    asm __volatile__ (
        "lqc2         $vf1, 0x00(%1) \n"
        "lqc2         $vf2, 0x10(%1) \n"
        "lqc2         $vf3, 0x20(%1) \n"
        "lqc2         $vf4, 0x30(%1) \n"
        "lqc2         $vf5, 0x00(%2) \n"
        "lqc2         $vf6, 0x10(%2) \n"
        "lqc2         $vf7, 0x20(%2) \n"
        "lqc2         $vf8, 0x30(%2) \n"
        "vmulax.xyzw  $ACC, $vf5, $vf1 \n"
        "vmadday.xyzw $ACC, $vf6, $vf1 \n"
        "vmaddaz.xyzw $ACC, $vf7, $vf1 \n"
        "vmaddw.xyzw  $vf1, $vf8, $vf1 \n"
        "vmulax.xyzw  $ACC, $vf5, $vf2 \n"
        "vmadday.xyzw $ACC, $vf6, $vf2 \n"
        "vmaddaz.xyzw $ACC, $vf7, $vf2 \n"
        "vmaddw.xyzw  $vf2, $vf8, $vf2 \n"
        "vmulax.xyzw  $ACC, $vf5, $vf3 \n"
        "vmadday.xyzw $ACC, $vf6, $vf3 \n"
        "vmaddaz.xyzw $ACC, $vf7, $vf3 \n"
        "vmaddw.xyzw  $vf3, $vf8, $vf3 \n"
        "vmulax.xyzw  $ACC, $vf5, $vf4 \n"
        "vmadday.xyzw $ACC, $vf6, $vf4 \n"
        "vmaddaz.xyzw $ACC, $vf7, $vf4 \n"
        "vmaddw.xyzw  $vf4, $vf8, $vf4 \n"
        "sqc2         $vf1, 0x00(%0) \n"
        "sqc2         $vf2, 0x10(%0) \n"
        "sqc2         $vf3, 0x20(%0) \n"
        "sqc2         $vf4, 0x30(%0) \n"
        : : "r" (res), "r" (a), "r" (b) : "memory"
    );
#else
    mat4 tmp;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            tmp[i][j] = a[i][0] * b[0][j] +
                        a[i][1] * b[1][j] +
                        a[i][2] * b[2][j] +
                        a[i][3] * b[3][j];
        }
    }
    memcpy(res, tmp, sizeof(tmp));
#endif
}

static void gfx_sp_matrix(uint8_t parameters, const int32_t *addr) {
    mat4 matrix;
    if (addr == NULL) return;
#ifdef TARGET_PS2
    if ((uintptr_t)addr < 0x00100000u || (uintptr_t)addr >= 0x02000000u || ((uintptr_t)addr & 3u) != 0) return;
#endif
#ifndef GBI_FLOATS
    // Original GBI where fixed point matrices are used
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j += 2) {
            int32_t int_part = addr[i * 2 + j / 2];
            uint32_t frac_part = addr[8 + i * 2 + j / 2];
            matrix[i][j] = (int32_t)((int_part & 0xffff0000) | (frac_part >> 16)) * (1.0f / 65536.0f);
            matrix[i][j + 1] = (int32_t)((int_part << 16) | (frac_part & 0xffff)) * (1.0f / 65536.0f);
        }
    }
#else
    // For a modified GBI where fixed point values are replaced with floats
    memcpy(matrix, addr, sizeof(matrix));
#endif
    
    if (parameters & G_MTX_PROJECTION) {
#ifdef TARGET_PS2
        {   /* [triage] projection sanity: 4 diagonal terms + translation */
            static int shown;
            if (shown < 3) {
                shown++;
                printf("[mtx] addr=%p i0=%08x i1=%08x f0=%08x f1=%08x proj %f %f %f %f | %f %f %f %f | %f %f %f %f | %f %f %f %f\n",
                       (void *) addr,
                       (unsigned) ((u16 *) addr)[0] << 16 | ((u16 *) addr)[1],
                       (unsigned) ((u16 *) addr)[2] << 16 | ((u16 *) addr)[3],
                       (unsigned) ((u16 *) addr)[16] << 16 | ((u16 *) addr)[17],
                       (unsigned) ((u16 *) addr)[18] << 16 | ((u16 *) addr)[19],
                       matrix[0][0], matrix[0][1], matrix[0][2], matrix[0][3],
                       matrix[1][0], matrix[1][1], matrix[1][2], matrix[1][3],
                       matrix[2][0], matrix[2][1], matrix[2][2], matrix[2][3],
                       matrix[3][0], matrix[3][1], matrix[3][2], matrix[3][3]);
            }
        }
#endif
        if (parameters & G_MTX_LOAD) {
            memcpy(rsp.P_matrix, matrix, sizeof(matrix));
        } else {
            gfx_matrix_mul(rsp.P_matrix, matrix, rsp.P_matrix);
        }
    } else { // G_MTX_MODELVIEW
        if ((parameters & G_MTX_PUSH) && rsp.modelview_matrix_stack_size < 11) {
            ++rsp.modelview_matrix_stack_size;
            memcpy(rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1], rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 2], sizeof(matrix));
        }
        if (parameters & G_MTX_LOAD) {
            memcpy(rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1], matrix, sizeof(matrix));
        } else {
            /* [port] PS2: modelview keeps gfx_pc's pre-multiply order — the
             * N64 post-multiply order was tried and reverses the winding
             * (backface culling then rejects the model), so it is not settled
             * yet. See the projection case, which is post-multiplied. */
            gfx_matrix_mul(rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1], matrix, rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1]);
        }
        rsp.lights_changed = 1;
    }
    gfx_matrix_mul(rsp.MP_matrix, rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1], rsp.P_matrix);
}

static void gfx_sp_pop_matrix(uint32_t count) {
    while (count--) {
        if (rsp.modelview_matrix_stack_size > 0) {
            --rsp.modelview_matrix_stack_size;
            if (rsp.modelview_matrix_stack_size > 0) {
                gfx_matrix_mul(rsp.MP_matrix, rsp.modelview_matrix_stack[rsp.modelview_matrix_stack_size - 1], rsp.P_matrix);
            }
        }
    }
}

static float gfx_adjust_x_for_aspect_ratio(float x) {
#ifdef TARGET_PS2
    /* PS2 480i/576i 640x448/512 fills a 4:3 CRT tube natively (non-square pixels). */
    return x;
#else
    return x * (4.0f / 3.0f) / ((float)gfx_current_dimensions.width / (float)gfx_current_dimensions.height);
#endif
}

static void gfx_sp_vertex(size_t n_vertices, size_t dest_index, const Vtx *vertices) {
    if (vertices == NULL) return;
#ifdef TARGET_PS2
    /* Update lights once per batch before loading MP_matrix into VU0 $vf1-$vf4
     * (calculate_normal_dir uses VU0 $vf1-$vf2). */
    if ((rsp.geometry_mode & G_LIGHTING) && rsp.lights_changed) {
        for (int li = 0; li < rsp.current_num_lights - 1; li++) {
            calculate_normal_dir(&rsp.current_lights[li], rsp.current_lights_coeffs[li]);
        }
        static const Light_t lookat_x = {{0, 0, 0}, 0, {0, 0, 0}, 0, {127, 0, 0}, 0};
        static const Light_t lookat_y = {{0, 0, 0}, 0, {0, 0, 0}, 0, {0, 127, 0}, 0};
        calculate_normal_dir(&lookat_x, rsp.current_lookat_coeffs[0]);
        calculate_normal_dir(&lookat_y, rsp.current_lookat_coeffs[1]);
        rsp.lights_changed = false;
    }
    int ps2_vu0_lit = 0;
    int ps2_vu0_texgen = 0;
    int ps2_vu0_fog = (rsp.geometry_mode & G_FOG) != 0;
    if ((rsp.geometry_mode & G_LIGHTING) && (rsp.current_num_lights - 1) <= 3) {
        int ndir = rsp.current_num_lights - 1;
        vec4 ldir[3] = { {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0} };
        vec4 lcol[5] = {
            { (float)rsp.current_lights[ndir].col[0],
              (float)rsp.current_lights[ndir].col[1],
              (float)rsp.current_lights[ndir].col[2], 0.0f },
            { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 },
            { 255.0f, 255.0f, 255.0f, 255.0f }
        };
        const float inv127 = 1.0f / 127.0f;
        for (int li = 0; li < ndir; li++) {
            ldir[0][li] = rsp.current_lights_coeffs[li][0] * inv127;
            ldir[1][li] = rsp.current_lights_coeffs[li][1] * inv127;
            ldir[2][li] = rsp.current_lights_coeffs[li][2] * inv127;
            lcol[1 + li][0] = (float)rsp.current_lights[li].col[0];
            lcol[1 + li][1] = (float)rsp.current_lights[li].col[1];
            lcol[1 + li][2] = (float)rsp.current_lights[li].col[2];
        }
        asm __volatile__ (
            "lqc2 $vf10, 0x00(%0) \n"
            "lqc2 $vf11, 0x10(%0) \n"
            "lqc2 $vf12, 0x20(%0) \n"
            "lqc2 $vf13, 0x00(%1) \n"
            "lqc2 $vf14, 0x10(%1) \n"
            "lqc2 $vf15, 0x20(%1) \n"
            "lqc2 $vf16, 0x30(%1) \n"
            "lqc2 $vf17, 0x40(%1) \n"
            : : "r" (ldir), "r" (lcol) : "memory"
        );
        ps2_vu0_lit = 1;
        if (rsp.geometry_mode & G_TEXTURE_GEN) {
            const float sx = 0.25f * (float)rsp.texture_scaling_factor.s;
            const float sy = 0.25f * (float)rsp.texture_scaling_factor.t;
            vec4 tg[4] = {
                { rsp.current_lookat_coeffs[0][0] * inv127 * sx,
                  rsp.current_lookat_coeffs[1][0] * inv127 * sy, 0.0f, 0.0f },
                { rsp.current_lookat_coeffs[0][1] * inv127 * sx,
                  rsp.current_lookat_coeffs[1][1] * inv127 * sy, 0.0f, 0.0f },
                { rsp.current_lookat_coeffs[0][2] * inv127 * sx,
                  rsp.current_lookat_coeffs[1][2] * inv127 * sy, 0.0f, 0.0f },
                { sx, sy, 0.0f, 0.0f }
            };
            asm __volatile__ (
                "lqc2 $vf18, 0x00(%0) \n"
                "lqc2 $vf19, 0x10(%0) \n"
                "lqc2 $vf21, 0x20(%0) \n"
                "lqc2 $vf22, 0x30(%0) \n"
                : : "r" (tg) : "memory"
            );
            ps2_vu0_texgen = 1;
        }
    }
    if (ps2_vu0_fog) {
        vec4 fog_p = { rsp.fog_mul, rsp.fog_offset, 255.0f, 0.0f };
        asm __volatile__ ("lqc2 $vf20, 0x00(%0) \n" : : "r" (fog_p) : "memory");
    }
    asm __volatile__ (
        "pref 0, 0(%1)       \n"
        "lqc2 $vf1, 0x00(%0) \n"
        "lqc2 $vf2, 0x10(%0) \n"
        "lqc2 $vf3, 0x20(%0) \n"
        "lqc2 $vf4, 0x30(%0) \n"
        : : "r" (rsp.MP_matrix), "r" (vertices) : "memory"
    );
#endif
    for (size_t i = 0; i < n_vertices; i++, dest_index++) {
        const Vtx_t *v = &vertices[i].v;
        const Vtx_tn *vn = &vertices[i].n;
        struct LoadedVertex *d = &rsp.loaded_vertices[dest_index];

#ifdef TARGET_PS2
        if ((i & 3) == 0 && i + 4 < n_vertices) {
            asm __volatile__ ("pref 0, 64(%0)" : : "r" (v));
        }
        vec4 vu_in = { (float)v->ob[0], (float)v->ob[1], (float)v->ob[2], 1.0f };
        uint32_t vclip_flags;
        uint32_t vu_inv_w_bits;
        /* Kick VU0 MVP + vclipw + vdiv (7 VU0 cycles), then overlap UV and
         * lighting work before reading $18 (CLIP) and $22 ($Q) to hide vdiv latency. */
        asm __volatile__ (
            "lqc2         $vf6, 0x00(%1)     \n"
            "vmulax.xyzw  $ACC, $vf1, $vf6   \n"
            "vmadday.xyzw $ACC, $vf2, $vf6   \n"
            "vmaddaz.xyzw $ACC, $vf3, $vf6   \n"
            "vmaddw.xyzw  $vf6, $vf4, $vf0   \n"
            "vclipw.xyz   $vf6, $vf6         \n"
            "vdiv         $Q, $vf0w, $vf6w   \n"
            "sqc2         $vf6, 0x00(%0)     \n"
            :
            : "r" (&d->x), "r" (vu_in) : "memory"
        );
        float z = d->z;
        float w = d->w;
#else
        float x = v->ob[0] * rsp.MP_matrix[0][0] + v->ob[1] * rsp.MP_matrix[1][0] + v->ob[2] * rsp.MP_matrix[2][0] + rsp.MP_matrix[3][0];
        float y = v->ob[0] * rsp.MP_matrix[0][1] + v->ob[1] * rsp.MP_matrix[1][1] + v->ob[2] * rsp.MP_matrix[2][1] + rsp.MP_matrix[3][1];
        float z = v->ob[0] * rsp.MP_matrix[0][2] + v->ob[1] * rsp.MP_matrix[1][2] + v->ob[2] * rsp.MP_matrix[2][2] + rsp.MP_matrix[3][2];
        float w = v->ob[0] * rsp.MP_matrix[0][3] + v->ob[1] * rsp.MP_matrix[1][3] + v->ob[2] * rsp.MP_matrix[2][3] + rsp.MP_matrix[3][3];
        
        x = gfx_adjust_x_for_aspect_ratio(x);
#endif
#if defined(TARGET_PS2) && PS2_TRACE
        {   /* [triage] first vertex of each frame: object coords vs clip */
            static unsigned int vcnt;
            static float lastw;
            if (dest_index == 0 && i == 0 && (vcnt++ & 0x1F) == 0) {
                printf("[vtx] ob=%d,%d,%d -> x=%.2f y=%.2f z=%.2f w=%.3f tex=%d,%d col=%d,%d,%d,%d\n",
                       (int) v->ob[0], (int) v->ob[1], (int) v->ob[2],
                       (double) x, (double) y, (double) z, (double) w,
                       (int) v->tc[0], (int) v->tc[1],
                       (int) d->color.r, (int) d->color.g, (int) d->color.b, (int) d->color.a);
            }
            lastw = w;
        }
#endif
        
        short U = v->tc[0] * rsp.texture_scaling_factor.s >> 16;
        short V = v->tc[1] * rsp.texture_scaling_factor.t >> 16;
        
        if (rsp.geometry_mode & G_LIGHTING) {
#ifdef TARGET_PS2
            if (ps2_vu0_lit) {
                vec4 vn_in = { (float)vn->n[0], (float)vn->n[1], (float)vn->n[2], 0.0f };
                int32_t rgb_out[4] __attribute__((aligned(16)));
                if (ps2_vu0_texgen) {
                    int32_t uv_out[4] __attribute__((aligned(16)));
                    asm __volatile__ (
                        "lqc2        $vf7, 0x00(%2)     \n"
                        "vmulax.xyz  $ACC, $vf10, $vf7  \n"
                        "vmadday.xyz $ACC, $vf11, $vf7  \n"
                        "vmaddz.xyz  $vf8, $vf12, $vf7  \n"
                        "vmaxx.xyz   $vf8, $vf8,  $vf0  \n"
                        "vmulax.xyz  $ACC, $vf14, $vf8  \n"
                        "vmadday.xyz $ACC, $vf15, $vf8  \n"
                        "vmaddaz.xyz $ACC, $vf16, $vf8  \n"
                        "vmaddw.xyz  $vf9, $vf13, $vf0  \n"
                        "vminix.xyz  $vf9, $vf9,  $vf17 \n"
                        "vftoi0.xyz  $vf9, $vf9         \n"
                        "sqc2        $vf9, 0x00(%0)     \n"
                        "vmulax.xy   $ACC, $vf18, $vf7  \n"
                        "vmadday.xy  $ACC, $vf19, $vf7  \n"
                        "vmaddaz.xy  $ACC, $vf21, $vf7  \n"
                        "vmaddw.xy   $vf8, $vf22, $vf0  \n"
                        "vftoi0.xy   $vf8, $vf8         \n"
                        "sqc2        $vf8, 0x00(%1)     \n"
                        : : "r" (rgb_out), "r" (uv_out), "r" (vn_in) : "memory"
                    );
                    d->color.r = (uint8_t)rgb_out[0];
                    d->color.g = (uint8_t)rgb_out[1];
                    d->color.b = (uint8_t)rgb_out[2];
                    U = (short)uv_out[0];
                    V = (short)uv_out[1];
                } else {
                    asm __volatile__ (
                        "lqc2        $vf7, 0x00(%1)     \n"
                        "vmulax.xyz  $ACC, $vf10, $vf7  \n"
                        "vmadday.xyz $ACC, $vf11, $vf7  \n"
                        "vmaddz.xyz  $vf8, $vf12, $vf7  \n"
                        "vmaxx.xyz   $vf8, $vf8,  $vf0  \n"
                        "vmulax.xyz  $ACC, $vf14, $vf8  \n"
                        "vmadday.xyz $ACC, $vf15, $vf8  \n"
                        "vmaddaz.xyz $ACC, $vf16, $vf8  \n"
                        "vmaddw.xyz  $vf9, $vf13, $vf0  \n"
                        "vminix.xyz  $vf9, $vf9,  $vf17 \n"
                        "vftoi0.xyz  $vf9, $vf9         \n"
                        "sqc2        $vf9, 0x00(%0)     \n"
                        : : "r" (rgb_out), "r" (vn_in) : "memory"
                    );
                    d->color.r = (uint8_t)rgb_out[0];
                    d->color.g = (uint8_t)rgb_out[1];
                    d->color.b = (uint8_t)rgb_out[2];
                }
            } else
#endif
            {
            if (rsp.lights_changed) {
                for (int i = 0; i < rsp.current_num_lights - 1; i++) {
                    calculate_normal_dir(&rsp.current_lights[i], rsp.current_lights_coeffs[i]);
                }
                static const Light_t lookat_x = {{0, 0, 0}, 0, {0, 0, 0}, 0, {127, 0, 0}, 0};
                static const Light_t lookat_y = {{0, 0, 0}, 0, {0, 0, 0}, 0, {0, 127, 0}, 0};
                calculate_normal_dir(&lookat_x, rsp.current_lookat_coeffs[0]);
                calculate_normal_dir(&lookat_y, rsp.current_lookat_coeffs[1]);
                rsp.lights_changed = false;
            }
            
            int r = rsp.current_lights[rsp.current_num_lights - 1].col[0];
            int g = rsp.current_lights[rsp.current_num_lights - 1].col[1];
            int b = rsp.current_lights[rsp.current_num_lights - 1].col[2];
            
            for (int i = 0; i < rsp.current_num_lights - 1; i++) {
                float intensity = 0;
                intensity += vn->n[0] * rsp.current_lights_coeffs[i][0];
                intensity += vn->n[1] * rsp.current_lights_coeffs[i][1];
                intensity += vn->n[2] * rsp.current_lights_coeffs[i][2];
                intensity *= (1.0f / 127.0f);
                if (intensity > 0.0f) {
                    r += intensity * rsp.current_lights[i].col[0];
                    g += intensity * rsp.current_lights[i].col[1];
                    b += intensity * rsp.current_lights[i].col[2];
                }
            }
            
            d->color.r = r > 255 ? 255 : r;
            d->color.g = g > 255 ? 255 : g;
            d->color.b = b > 255 ? 255 : b;
            }
            
            if ((rsp.geometry_mode & G_TEXTURE_GEN) && !ps2_vu0_texgen) {
                float dotx = 0, doty = 0;
                dotx += vn->n[0] * rsp.current_lookat_coeffs[0][0];
                dotx += vn->n[1] * rsp.current_lookat_coeffs[0][1];
                dotx += vn->n[2] * rsp.current_lookat_coeffs[0][2];
                doty += vn->n[0] * rsp.current_lookat_coeffs[1][0];
                doty += vn->n[1] * rsp.current_lookat_coeffs[1][1];
                doty += vn->n[2] * rsp.current_lookat_coeffs[1][2];
                
                U = (int32_t)((dotx / 127.0f + 1.0f) / 4.0f * rsp.texture_scaling_factor.s);
                V = (int32_t)((doty / 127.0f + 1.0f) / 4.0f * rsp.texture_scaling_factor.t);
            }
        } else {
            d->color.r = v->cn[0];
            d->color.g = v->cn[1];
            d->color.b = v->cn[2];
        }
        
        d->u = U;
        d->v = V;
        
        // trivial clip rejection
#ifdef TARGET_PS2
        /* Collect overlapped VU0 vclipw ($18) and vdiv ($Q = $22) results */
        asm __volatile__ (
            "vwaitq             \n"
            "cfc2   %0, $18     \n"
            "cfc2   %1, $22     \n"
            : "=r" (vclip_flags), "=r" (vu_inv_w_bits)
        );
        /* VU0 vclipw.xyz outputs bits [0..5] = [RIGHT, LEFT, TOP, BOTTOM, NEAR, FAR].
         * When w <= 0.001f (at/behind the camera), |w| hides out-of-frustum planes,
         * so compute exact homogeneous outcodes + CLIP_GUARD instead of CLIP_ALL
         * (CLIP_ALL caused false clip_and rejections on large polygons like TTC water). */
        if (w <= 0.001f) {
            uint8_t rej = CLIP_GUARD;
            if (d->x < -w) rej |= CLIP_LEFT;
            if (d->x >  w) rej |= CLIP_RIGHT;
            if (d->y < -w) rej |= CLIP_BOTTOM;
            if (d->y >  w) rej |= CLIP_TOP;
            if (d->z < -w) rej |= CLIP_FAR;
            if (d->z >  w) rej |= CLIP_NEAR;
            d->clip_rej = rej;
        } else {
            d->clip_rej = (uint8_t)(((vclip_flags & 0x03u) << 4) |
                                    (vclip_flags & 0x0Cu) |
                                    ((vclip_flags & 0x30u) >> 4));
        }
#else
        d->clip_rej = 0;
        if (x < -w) d->clip_rej |= CLIP_LEFT;
        if (x >  w) d->clip_rej |= CLIP_RIGHT;
        if (y < -w) d->clip_rej |= CLIP_BOTTOM;
        if (y >  w) d->clip_rej |= CLIP_TOP;
        if (z < -w) d->clip_rej |= CLIP_FAR;
        if (z >  w) d->clip_rej |= CLIP_NEAR;
#endif
        
#ifndef TARGET_PS2
        d->x = x;
        d->y = y;
        d->z = z;
        d->w = w;
#else
        if (w != 0.0f) {
            union { uint32_t u; float f; } inv_u;
            union { float f[4]; int32_t i[4]; } ndc_out __attribute__((aligned(16)));
            inv_u.u = vu_inv_w_bits;
            d->inv_w = inv_u.f;
            if (ps2_vu0_fog && w >= 0.001f) {
                asm __volatile__ (
                    "vmulq.xyz  $vf6, $vf6, $Q      \n"
                    "vmulx.z    $vf6, $vf6, $vf20x  \n"
                    "vaddy.z    $vf6, $vf6, $vf20y  \n"
                    "vmaxx.z    $vf6, $vf6, $vf0x   \n"
                    "vminiz.z   $vf6, $vf6, $vf20z  \n"
                    "vftoi0.z   $vf6, $vf6          \n"
                    "sqc2       $vf6, 0x00(%0)      \n"
                    : : "r" (&ndc_out) : "memory"
                );
                d->x_ndc = ndc_out.f[0];
                d->y_ndc = ndc_out.f[1];
                d->color.a = (uint8_t)ndc_out.i[2];
            } else {
                asm __volatile__ (
                    "vmulq.xy   $vf6, $vf6, $Q      \n"
                    "sqc2       $vf6, 0x00(%0)      \n"
                    : : "r" (&ndc_out) : "memory"
                );
                d->x_ndc = ndc_out.f[0];
                d->y_ndc = ndc_out.f[1];
                if (ps2_vu0_fog) {
                    float winv = (w > -0.001f) ? 1000.0f : 32767.0f;
                    float fog_z = z * winv * rsp.fog_mul + rsp.fog_offset;
                    if (fog_z < 0.0f) fog_z = 0.0f;
                    if (fog_z > 255.0f) fog_z = 255.0f;
                    d->color.a = (uint8_t)fog_z;
                } else {
                    d->color.a = v->cn[3];
                }
            }
            if (__builtin_fabsf(d->x_ndc) > 2.0f || __builtin_fabsf(d->y_ndc) > 2.0f) {
                d->clip_rej |= CLIP_GUARD;
            }
        } else {
            d->inv_w = 0.0f;
            d->x_ndc = 0.0f;
            d->y_ndc = 0.0f;
            d->clip_rej |= CLIP_GUARD;
            if (ps2_vu0_fog) {
                float fog_z = z * 1000.0f * rsp.fog_mul + rsp.fog_offset;
                if (fog_z < 0.0f) fog_z = 0.0f;
                if (fog_z > 255.0f) fog_z = 255.0f;
                d->color.a = (uint8_t)fog_z;
            } else {
                d->color.a = v->cn[3];
            }
        }
#endif
        
#ifndef TARGET_PS2
        if (rsp.geometry_mode & G_FOG) {
            if (fabsf(w) < 0.001f) {
                // To avoid division by zero
                w = 0.001f;
            }
            
            float winv = 1.0f / w;
            if (winv < 0.0f) {
                winv = 32767.0f;
            }
            
            float fog_z = z * winv * rsp.fog_mul + rsp.fog_offset;
            if (fog_z < 0) fog_z = 0;
            if (fog_z > 255) fog_z = 255;
            d->color.a = fog_z; // Use alpha variable to store fog factor
        } else {
            d->color.a = v->cn[3];
        }
#endif
    }
}

static inline struct ColorCombiner *gfx_pick_combiner(bool *out_use_fog, bool *out_use_alpha) {
    uint32_t cc_id = rdp.combine_mode;
#ifdef TARGET_PS2
    const bool is_2cycle = (rdp.other_mode_h & (3U << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    if (rdp.ps2_fold_ok && is_2cycle) {
        cc_id = rdp.ps2_cc_folded;
    }
    bool use_alpha = is_2cycle
        ? (((rdp.other_mode_l >> 16) & 3) == G_BL_1MA && (rdp.other_mode_l & FORCE_BL) != 0)
        : ((rdp.other_mode_l & (G_BL_A_MEM << 18)) == 0);
    const bool fog_blend_tint = !is_2cycle &&
        ((rdp.other_mode_l >> 30) == G_BL_CLR_FOG) &&
        (((rdp.other_mode_l >> 26) & 3) == G_BL_A_FOG);
    const bool use_fog = ((rdp.other_mode_l >> 30) == G_BL_CLR_FOG) && !fog_blend_tint;
#else
    bool use_alpha = (rdp.other_mode_l & (G_BL_A_MEM << 18)) == 0;
    const bool use_fog = (rdp.other_mode_l >> 30) == G_BL_CLR_FOG;
#endif
    const bool texture_edge = (rdp.other_mode_l & CVG_X_ALPHA) == CVG_X_ALPHA;
    const bool use_noise = (rdp.other_mode_l & G_AC_DITHER) == G_AC_DITHER;

    if (texture_edge) {
        use_alpha = true;
    }

    if (use_alpha) cc_id |= SHADER_OPT_ALPHA;
    if (use_fog) cc_id |= SHADER_OPT_FOG;
    if (texture_edge) cc_id |= SHADER_OPT_TEXTURE_EDGE;
    if (use_noise) cc_id |= SHADER_OPT_NOISE;

    if (!use_alpha) {
        cc_id &= ~0xfff000;
    }

    struct ColorCombiner *comb = gfx_lookup_or_create_color_combiner(cc_id);
    struct ShaderProgram *prg = comb->prg;
    if (prg != rendering_state.shader_program) {
        gfx_flush();
        gfx_rapi->unload_shader(rendering_state.shader_program);
        gfx_rapi->load_shader(prg);
        rendering_state.shader_program = prg;
    }
    if (use_alpha != rendering_state.alpha_blend) {
        gfx_flush();
        gfx_rapi->set_use_alpha(use_alpha);
        rendering_state.alpha_blend = use_alpha;
    }

    if (out_use_fog) *out_use_fog = use_fog;
    if (out_use_alpha) *out_use_alpha = use_alpha;

    return comb;
}

static inline bool gfx_update_textures(const bool used_textures[2], const bool linear_filter) {
    for (int i = 0; i < 2; i++) {
        if (used_textures[i]) {
            if (rdp.textures_changed[i]) {
                gfx_flush();
                import_texture(i);
                rdp.textures_changed[i] = false;
            }
            if (rendering_state.textures[i] != NULL && (linear_filter != rendering_state.textures[i]->linear_filter || rdp.texture_tile.cms != rendering_state.textures[i]->cms || rdp.texture_tile.cmt != rendering_state.textures[i]->cmt)) {
                gfx_flush();
                gfx_rapi->set_sampler_parameters(i, linear_filter, rdp.texture_tile.cms, rdp.texture_tile.cmt);
                rendering_state.textures[i]->linear_filter = linear_filter;
                rendering_state.textures[i]->cms = rdp.texture_tile.cms;
                rendering_state.textures[i]->cmt = rdp.texture_tile.cmt;
            }
        }
    }
    return used_textures[0] || used_textures[1];
}

#ifdef TARGET_PS2
/* Out-of-line generic input0 color resolver for rare combiner modes
 * (ps2_fold_k, ps2_fold_env_a, CC_LOD, black-PRIM fallback). */
static __attribute__((noinline)) uint32_t ps2_resolve_rgba_generic(
    const struct LoadedVertex *lv, const struct LoadedVertex *v1,
    const struct ColorCombiner *comb, uint8_t num_inputs,
    bool use_alpha, bool use_fog, bool solid_texture)
{
    union RGBA out = (union RGBA) { { 0x80, 0x80, 0x80, GFX_ALPHA_ONE } };
    if (num_inputs == 0) return out.rgba;
    for (int k = 0; k < 1 + (use_alpha ? 1 : 0); k++) {
        uint8_t src = comb->shader_input_mapping[k][0];
        if (k == 1 && src == 0) {
            out.a = GFX_ALPHA_ONE;
            continue;
        }
        const union RGBA *color;
        union RGBA tmp;
        switch (src) {
            case CC_PRIM:
                if (k == 0 &&
                    rdp.prim_color.r == 0 && rdp.prim_color.g == 0 && rdp.prim_color.b == 0 &&
                    (lv->color.r || lv->color.g || lv->color.b)) {
                    color = &lv->color;
                    break;
                }
                color = &rdp.prim_color;
                break;
            case CC_SHADE:
                if (comb->ps2_fold_k) {
                    const uint32_t kr = rdp.prim_color.r + rdp.env_color.r - ((rdp.prim_color.r * rdp.env_color.r) >> 8);
                    const uint32_t kg = rdp.prim_color.g + rdp.env_color.g - ((rdp.prim_color.g * rdp.env_color.g) >> 8);
                    const uint32_t kb = rdp.prim_color.b + rdp.env_color.b - ((rdp.prim_color.b * rdp.env_color.b) >> 8);
                    tmp.r = (uint8_t)((lv->color.r * kr) >> 8);
                    tmp.g = (uint8_t)((lv->color.g * kg) >> 8);
                    tmp.b = (uint8_t)((lv->color.b * kb) >> 8);
                    tmp.a = lv->color.a;
                    color = &tmp;
                    break;
                }
                color = &lv->color;
                break;
            case CC_ENV:
                color = &rdp.env_color;
                break;
            case CC_TEXEL0:
            case CC_TEXEL1:
                if (rdp.prim_color.r || rdp.prim_color.g || rdp.prim_color.b) {
                    color = &rdp.prim_color;
                } else if (rdp.env_color.r || rdp.env_color.g || rdp.env_color.b) {
                    color = &rdp.env_color;
                } else {
                    color = &lv->color;
                }
                break;
            case CC_LOD: {
                float distance_frac = (v1->w - 3000.0f) / 3000.0f;
                if (distance_frac < 0.0f) distance_frac = 0.0f;
                if (distance_frac > 1.0f) distance_frac = 1.0f;
                tmp.r = tmp.g = tmp.b = tmp.a = (uint8_t)(distance_frac * 255.0f);
                color = &tmp;
                break;
            }
            default:
                tmp.rgba = 0;
                color = &tmp;
                break;
        }
        if (k == 0) {
            if (solid_texture) {
                out.r = GFX_COLOR_CONV(color->r);
                out.g = GFX_COLOR_CONV(color->g);
                out.b = GFX_COLOR_CONV(color->b);
            } else {
                out.r = color->r;
                out.g = color->g;
                out.b = color->b;
            }
        } else {
            if (use_fog && color == &lv->color)
                out.a = GFX_ALPHA_ONE;
            else
                out.a = GFX_ALPHA_CONV(color->a);
        }
    }
    if (use_alpha && comb->ps2_fold_env_a) {
        out.a = (uint8_t)(((uint32_t)out.a * (uint32_t)rdp.env_color.a) >> 8);
    }
    return out.rgba;
}

enum Ps2BatchColMode {
    PS2_BCOL_GENERIC = 0,
    PS2_BCOL_CONST,         /* constant u32 rgba for whole batch */
    PS2_BCOL_SHADE_SOLID_A, /* RGB = lv->color >> 1, A = constant s_c_batch_a */
    PS2_BCOL_SHADE_FULL_A,  /* RGB = lv->color,      A = constant s_c_batch_a */
    PS2_BCOL_SHADE_SOLID_VA,/* RGB = lv->color >> 1, A = GFX_ALPHA_CONV(lv->color.a) */
    PS2_BCOL_SHADE_FULL_VA, /* RGB = lv->color,      A = GFX_ALPHA_CONV(lv->color.a) */
};
#endif

static inline void gfx_push_triangle(const struct LoadedVertex *restrict v1, const struct LoadedVertex *restrict v2, const struct LoadedVertex *restrict v3) {
    const struct LoadedVertex *v_arr[3] = {v1, v2, v3};

#ifdef TARGET_PS2
    static uint32_t s_c_gm, s_c_oml, s_c_omh, s_c_cc, s_c_ccfold, s_c_prim, s_c_env, s_c_fog;
    static bool s_c_foldok, s_c_use_fog, s_c_use_alpha, s_c_use_tex, s_c_solid_tex;
    static bool s_c_mirror_u, s_c_mirror_v, s_c_linear;
    static uint8_t s_c_num_inputs;
    static uint8_t s_c_bcol_mode;
    static uint32_t s_c_batch_rgba;
    static uint32_t s_c_batch_a_mask;
    static struct ColorCombiner *s_c_comb;
    static float s_c_inv_tw, s_c_inv_th;
    static float s_c_u_scale, s_c_u_bias, s_c_v_scale, s_c_v_bias;

    uint8_t num_inputs;
    uint8_t bcol_mode;
    uint32_t batch_rgba, batch_a_mask;
    bool use_fog, use_alpha, use_texture, solid_texture;
#ifdef GFX_NO_MIRRORED_REPEAT
    bool mirror_u, mirror_v;
#endif
    struct ColorCombiner *comb;
    float inv_tex_width, inv_tex_height;
    float u_scale, u_bias, v_scale, v_bias;
    const bool z_is_from_0_to_1 = true;

    if ((buf_vbo_num_tris > 0 || s_ps2_batch_tris > 0) &&
        rsp.geometry_mode == s_c_gm &&
        rdp.other_mode_l == s_c_oml &&
        rdp.other_mode_h == s_c_omh &&
        rdp.combine_mode == s_c_cc &&
        rdp.ps2_cc_folded == s_c_ccfold &&
        rdp.ps2_fold_ok == s_c_foldok &&
        rdp.prim_color.rgba == s_c_prim &&
        rdp.env_color.rgba == s_c_env &&
        rdp.fog_color.rgba == s_c_fog &&
        !rdp.viewport_or_scissor_changed &&
        !rdp.textures_changed[0] &&
        !rdp.textures_changed[1]) {
        comb = s_c_comb;
        num_inputs = s_c_num_inputs;
        bcol_mode = s_c_bcol_mode;
        batch_rgba = s_c_batch_rgba;
        batch_a_mask = s_c_batch_a_mask;
        use_fog = s_c_use_fog;
        use_alpha = s_c_use_alpha;
        use_texture = s_c_use_tex;
        solid_texture = s_c_solid_tex;
        inv_tex_width = s_c_inv_tw;
        inv_tex_height = s_c_inv_th;
        u_scale = s_c_u_scale;
        u_bias = s_c_u_bias;
        v_scale = s_c_v_scale;
        v_bias = s_c_v_bias;
#ifdef GFX_NO_MIRRORED_REPEAT
        mirror_u = s_c_mirror_u;
        mirror_v = s_c_mirror_v;
#endif
    } else {
        const bool depth_test = ((rsp.geometry_mode & G_ZBUFFER) == G_ZBUFFER) && ((rdp.other_mode_l & Z_CMP) != 0);
        if (depth_test != rendering_state.depth_test) {
            gfx_flush();
            gfx_rapi->set_depth_test(depth_test);
            rendering_state.depth_test = depth_test;
        }

        const bool z_upd = (rdp.other_mode_l & Z_UPD) == Z_UPD;
        if (z_upd != rendering_state.depth_mask) {
            gfx_flush();
            gfx_rapi->set_depth_mask(z_upd);
            rendering_state.depth_mask = z_upd;
        }

        const bool zmode_decal = (rdp.other_mode_l & ZMODE_DEC) == ZMODE_DEC;
        if (zmode_decal != rendering_state.decal_mode) {
            gfx_flush();
            gfx_rapi->set_zmode_decal(zmode_decal);
            rendering_state.decal_mode = zmode_decal;
        }

        if (rdp.viewport_or_scissor_changed) {
            if (memcmp(&rdp.viewport, &rendering_state.viewport, sizeof(rdp.viewport)) != 0) {
                gfx_flush();
                gfx_rapi->set_viewport(rdp.viewport.x, rdp.viewport.y, rdp.viewport.width, rdp.viewport.height);
                rendering_state.viewport = rdp.viewport;
            }
            if (memcmp(&rdp.scissor, &rendering_state.scissor, sizeof(rdp.scissor)) != 0) {
                gfx_flush();
                gfx_rapi->set_scissor(rdp.scissor.x, rdp.scissor.y, rdp.scissor.width, rdp.scissor.height);
                rendering_state.scissor = rdp.scissor;
            }
            rdp.viewport_or_scissor_changed = false;
        }

        bool used_textures[2];
        comb = gfx_pick_combiner(&use_fog, &use_alpha);
        gfx_rapi->shader_get_info(rendering_state.shader_program, &num_inputs, used_textures);
        if (ps2_gfx_flat_shading && num_inputs < 1) num_inputs = 1;

        const bool linear_filter = (rdp.other_mode_h & (3U << G_MDSFT_TEXTFILT)) != G_TF_POINT;
        use_texture = gfx_update_textures(used_textures, linear_filter);
        if (ps2_gfx_flat_shading) use_texture = false;

        uint32_t tex_width = (rdp.texture_tile.lrs - rdp.texture_tile.uls + 4) >> 2;
        uint32_t tex_height = (rdp.texture_tile.lrt - rdp.texture_tile.ult + 4) >> 2;
#ifdef GFX_ROUND_NPOT_UV
        if (!is_pot(tex_width)) tex_width = next_pot(tex_width);
        if (!is_pot(tex_height)) tex_height = next_pot(tex_height);
#endif
#ifdef GFX_NO_MIRRORED_REPEAT
        mirror_u = (rdp.texture_tile.cms & G_TX_MIRROR);
        mirror_v = (rdp.texture_tile.cmt & G_TX_MIRROR);
        s_c_mirror_u = mirror_u;
        s_c_mirror_v = mirror_v;
#endif
        static uint32_t s_last_tw = 0, s_last_th = 0;
        static float s_inv_tw = 1.f, s_inv_th = 1.f;
        if (use_texture) {
            if (tex_width != s_last_tw)  { s_last_tw = tex_width;  s_inv_tw = 1.f / (float)tex_width; }
            if (tex_height != s_last_th) { s_last_th = tex_height; s_inv_th = 1.f / (float)tex_height; }
        }
        inv_tex_width = s_inv_tw;
        inv_tex_height = s_inv_th;
        {
            const float lin_off = linear_filter ? 0.5f : 0.0f;
            float su = inv_tex_width;
            float sv = inv_tex_height;
#ifdef GFX_NO_MIRRORED_REPEAT
            if (mirror_u) su *= 0.5f;
            if (mirror_v) sv *= 0.5f;
#endif
            u_scale = su * (1.0f / 32.0f);
            v_scale = sv * (1.0f / 32.0f);
            u_bias = (lin_off - (float)(rdp.texture_tile.uls * 8) * (1.0f / 32.0f)) * su;
            v_bias = (lin_off - (float)(rdp.texture_tile.ult * 8) * (1.0f / 32.0f)) * sv;
        }
        solid_texture = use_texture && !comb->tex_decal && (num_inputs < 2);

        s_c_gm = rsp.geometry_mode;
        s_c_oml = rdp.other_mode_l;
        s_c_omh = rdp.other_mode_h;
        s_c_cc = rdp.combine_mode;
        s_c_ccfold = rdp.ps2_cc_folded;
        s_c_foldok = rdp.ps2_fold_ok;
        s_c_comb = comb;
        s_c_num_inputs = num_inputs;
        s_c_prim = rdp.prim_color.rgba;
        s_c_env = rdp.env_color.rgba;
        s_c_fog = rdp.fog_color.rgba;
        s_c_use_fog = use_fog;
        s_c_use_alpha = use_alpha;
        s_c_use_tex = use_texture;
        s_c_solid_tex = solid_texture;
        s_c_inv_tw = inv_tex_width;
        s_c_inv_th = inv_tex_height;
        s_c_u_scale = u_scale;
        s_c_u_bias = u_bias;
        s_c_v_scale = v_scale;
        s_c_v_bias = v_bias;
        s_c_linear = linear_filter;

        /* Precompute fast per-batch color mode (hoists switch out of vertex loop) */
        bcol_mode = PS2_BCOL_GENERIC;
        batch_rgba = 0x80808080u;
        batch_a_mask = (uint32_t)GFX_ALPHA_ONE << 24;
        const bool fog_blend_tint =
            ((rdp.other_mode_h & (3U << G_MDSFT_CYCLETYPE)) != G_CYC_2CYCLE) &&
            ((rdp.other_mode_l >> 30) == G_BL_CLR_FOG) &&
            (((rdp.other_mode_l >> 26) & 3) == G_BL_A_FOG);
        if (fog_blend_tint) {
            /* 1-cycle GBL_c1(G_BL_CLR_FOG, G_BL_A_FOG, G_BL_CLR_MEM, G_BL_1MA):
             * full-screen tint/fade (e.g. underwater tint in gcbound_draw). */
            union RGBA out;
            out.r = rdp.fog_color.r;
            out.g = rdp.fog_color.g;
            out.b = rdp.fog_color.b;
            out.a = (uint8_t)GFX_ALPHA_CONV(rdp.fog_color.a);
            batch_rgba = out.rgba;
            bcol_mode = PS2_BCOL_CONST;
        } else if (num_inputs == 0) {
            bcol_mode = PS2_BCOL_CONST;
        } else if (!comb->ps2_fold_k && !comb->ps2_fold_env_a) {
            const uint8_t rgb_src = comb->shader_input_mapping[0][0];
            const uint8_t a_src = use_alpha ? comb->shader_input_mapping[1][0] : 0;
            const bool prim_nonblack = (rdp.prim_color.r | rdp.prim_color.g | rdp.prim_color.b) != 0;
            /* Resolve constant alpha if alpha does not depend on per-vertex shade */
            bool a_is_const = true;
            uint32_t a_val = GFX_ALPHA_ONE;
            if (use_alpha && a_src != 0) {
                if (a_src == CC_PRIM) a_val = GFX_ALPHA_CONV(rdp.prim_color.a);
                else if (a_src == CC_ENV) a_val = GFX_ALPHA_CONV(rdp.env_color.a);
                else if (a_src == CC_SHADE) {
                    if (use_fog) a_val = GFX_ALPHA_ONE;
                    else a_is_const = false;
                } else {
                    a_is_const = false;
                }
            }
            if (rgb_src == CC_SHADE) {
                if (a_is_const) {
                    batch_a_mask = a_val << 24;
                    bcol_mode = solid_texture ? PS2_BCOL_SHADE_SOLID_A : PS2_BCOL_SHADE_FULL_A;
                } else if (a_src == CC_SHADE && !use_fog) {
                    bcol_mode = solid_texture ? PS2_BCOL_SHADE_SOLID_VA : PS2_BCOL_SHADE_FULL_VA;
                }
            } else if (a_is_const && ((rgb_src == CC_PRIM && prim_nonblack) || rgb_src == CC_ENV)) {
                const union RGBA *c = (rgb_src == CC_PRIM) ? &rdp.prim_color : &rdp.env_color;
                union RGBA out;
                if (solid_texture) {
                    out.r = GFX_COLOR_CONV(c->r);
                    out.g = GFX_COLOR_CONV(c->g);
                    out.b = GFX_COLOR_CONV(c->b);
                } else {
                    out.r = c->r;
                    out.g = c->g;
                    out.b = c->b;
                }
                out.a = (uint8_t)a_val;
                batch_rgba = out.rgba;
                bcol_mode = PS2_BCOL_CONST;
            }
        }
        s_c_bcol_mode = bcol_mode;
        s_c_batch_rgba = batch_rgba;
        s_c_batch_a_mask = batch_a_mask;
    }
#else
    const bool depth_test = (rsp.geometry_mode & G_ZBUFFER) == G_ZBUFFER;
    if (depth_test != rendering_state.depth_test) {
        gfx_flush();
        gfx_rapi->set_depth_test(depth_test);
        rendering_state.depth_test = depth_test;
    }

    const bool z_upd = (rdp.other_mode_l & Z_UPD) == Z_UPD;
    if (z_upd != rendering_state.depth_mask) {
        gfx_flush();
        gfx_rapi->set_depth_mask(z_upd);
        rendering_state.depth_mask = z_upd;
    }

    const bool zmode_decal = (rdp.other_mode_l & ZMODE_DEC) == ZMODE_DEC;
    if (zmode_decal != rendering_state.decal_mode) {
        gfx_flush();
        gfx_rapi->set_zmode_decal(zmode_decal);
        rendering_state.decal_mode = zmode_decal;
    }

    if (rdp.viewport_or_scissor_changed) {
        if (memcmp(&rdp.viewport, &rendering_state.viewport, sizeof(rdp.viewport)) != 0) {
            gfx_flush();
            gfx_rapi->set_viewport(rdp.viewport.x, rdp.viewport.y, rdp.viewport.width, rdp.viewport.height);
            rendering_state.viewport = rdp.viewport;
        }
        if (memcmp(&rdp.scissor, &rendering_state.scissor, sizeof(rdp.scissor)) != 0) {
            gfx_flush();
            gfx_rapi->set_scissor(rdp.scissor.x, rdp.scissor.y, rdp.scissor.width, rdp.scissor.height);
            rendering_state.scissor = rdp.scissor;
        }
        rdp.viewport_or_scissor_changed = false;
    }

    uint8_t num_inputs;
    bool used_textures[2], use_fog, use_alpha;

    struct ColorCombiner *comb = gfx_pick_combiner(&use_fog, &use_alpha);
    gfx_rapi->shader_get_info(rendering_state.shader_program, &num_inputs, used_textures);

    const bool linear_filter = (rdp.other_mode_h & (3U << G_MDSFT_TEXTFILT)) != G_TF_POINT;
    bool use_texture = gfx_update_textures(used_textures, linear_filter);

    uint32_t tex_width = (rdp.texture_tile.lrs - rdp.texture_tile.uls + 4) >> 2;
    uint32_t tex_height = (rdp.texture_tile.lrt - rdp.texture_tile.ult + 4) >> 2;
#ifdef GFX_ROUND_NPOT_UV
    if (!is_pot(tex_width)) tex_width = next_pot(tex_width);
    if (!is_pot(tex_height)) tex_height = next_pot(tex_height);
#endif

#ifdef GFX_NO_MIRRORED_REPEAT
    const bool mirror_u = (rdp.texture_tile.cms & G_TX_MIRROR);
    const bool mirror_v = (rdp.texture_tile.cmt & G_TX_MIRROR);
#endif

    const float inv_tex_width = 1.f / (float)tex_width;
    const float inv_tex_height = 1.f / (float)tex_height;

    const bool z_is_from_0_to_1 = gfx_rapi->z_is_from_0_to_1();

    const bool solid_texture = use_texture && !comb->tex_decal && (num_inputs < 2);
#endif

#ifdef TARGET_PS2
    if (!ps2_gfx_flat_shading) {
        uint32_t *st_dst = NULL;
        int st_col_mode = 0;
        int st_mode = gfx_ps2_stream_begin_tri(&st_dst, &st_col_mode, u_scale, v_scale, u_bias, v_bias);
        if (st_mode < 0) return; /* missing texture */
        if (st_mode > 0) {
            s_ps2_batch_tris++;
            float *f = (float *)st_dst;
            for (int i = 0; i < 3; i++) {
                const struct LoadedVertex *lv = v_arr[i];
                uint32_t rgba;
                if (st_col_mode == 1) {
                    rgba = 0x80808080u;
                } else {
                    switch (bcol_mode) {
                        case PS2_BCOL_CONST:
                            rgba = batch_rgba;
                            break;
                        case PS2_BCOL_SHADE_SOLID_A:
                            rgba = ((lv->color.rgba & 0x00FEFEFEu) >> 1) | batch_a_mask;
                            break;
                        case PS2_BCOL_SHADE_FULL_A:
                            rgba = (lv->color.rgba & 0x00FFFFFFu) | batch_a_mask;
                            break;
                        case PS2_BCOL_SHADE_SOLID_VA:
                            rgba = ((lv->color.rgba & 0x00FEFEFEu) >> 1) | (GFX_ALPHA_CONV(lv->color.a) << 24);
                            break;
                        case PS2_BCOL_SHADE_FULL_VA:
                            rgba = (lv->color.rgba & 0x00FFFFFFu) | (GFX_ALPHA_CONV(lv->color.a) << 24);
                            break;
                        default:
                            rgba = ps2_resolve_rgba_generic(lv, v1, comb, num_inputs, use_alpha, use_fog, solid_texture);
                            break;
                    }
                    if (st_col_mode == 2) {
                        rgba = (rgba & 0xFF000000u) | 0x00808080u;
                    } else if (st_col_mode == 3) {
                        rgba = (rgba & 0x00FFFFFFu) | 0x80000000u;
                    }
                }

                if (st_mode <= 2) {
                    /* Textured (3 qwords/vert): [raw_u, raw_v, inv_w, 0], [RGBA], [clip_xyz, fog] */
                    f[0] = lv->u;
                    f[1] = lv->v;
                    f[2] = lv->inv_w;
                    f[3] = 0.0f;
                    ps2_store_rgba_mmi(st_dst + 4, rgba);
                    f[8] = lv->x;
                    f[9] = lv->y;
                    f[10] = lv->z;
                    f[11] = (st_mode == 2) ? (255.0f - (float)lv->color.a) : 0.0f;
                    st_dst += 12;
                    f += 12;
                } else if (st_mode == 3) {
                    /* Untextured (2 qwords/vert): [RGBA], [clip_xyz, inv_w] */
                    ps2_store_rgba_mmi(st_dst, rgba);
                    f[4] = lv->x;
                    f[5] = lv->y;
                    f[6] = lv->z;
                    f[7] = lv->inv_w;
                    st_dst += 8;
                    f += 8;
                } else {
                    /* Untextured + fog (2 qwords/vert): [RGBA], [ndc_xyz, fog] */
                    const float q = lv->inv_w;
                    ps2_store_rgba_mmi(st_dst, rgba);
                    f[4] = lv->x * q;
                    f[5] = lv->y * q;
                    f[6] = lv->z * q;
                    f[7] = 255.0f - (float)lv->color.a;
                    st_dst += 8;
                    f += 8;
                }
            }
            return;
        }
    }
    float *vbo_out = &buf_vbo[buf_vbo_len];
#endif
    for (int i = 0; i < 3; i++) {
        const float w = v_arr[i]->w;
#ifdef GFX_W_PREMULT
#ifdef TARGET_PS2
        const float inv_w = v_arr[i]->inv_w;
#else
        const float inv_w = 1.f / w;
#endif
#endif

#ifdef TARGET_PS2
        /* VU1 performs perspective projection (xyz * inv_w, uv * inv_w) and
         * absorbs z_ndc = 0.5*(z*inv_w) + 0.5 directly into viewport scale/bias. */
        *vbo_out++ = v_arr[i]->x;
        *vbo_out++ = v_arr[i]->y;
        *vbo_out++ = v_arr[i]->z;
        *vbo_out++ = inv_w;
#else
        float z = v_arr[i]->z;
        if (z_is_from_0_to_1) z = (z + w) * 0.5f;

        buf_vbo[buf_vbo_len++] = GFX_OUT_COORD(v_arr[i]->x);
        buf_vbo[buf_vbo_len++] = GFX_OUT_COORD(v_arr[i]->y);
        buf_vbo[buf_vbo_len++] = GFX_OUT_COORD(z);
#ifdef GFX_W_PREMULT
        buf_vbo[buf_vbo_len++] = inv_w;
#else
        buf_vbo[buf_vbo_len++] = w;
#endif
#endif

        if (use_texture) {
#ifdef TARGET_PS2
            *vbo_out++ = v_arr[i]->u * u_scale + u_bias;
            *vbo_out++ = v_arr[i]->v * v_scale + v_bias;
#else
            float u = (v_arr[i]->u - rdp.texture_tile.uls * 8) / 32.0f;
            float v = (v_arr[i]->v - rdp.texture_tile.ult * 8) / 32.0f;
            if ((rdp.other_mode_h & (3U << G_MDSFT_TEXTFILT)) != G_TF_POINT) {
                // Linear filter adds 0.5f to the coordinates
                u += 0.5f;
                v += 0.5f;
            }
            u *= inv_tex_width;
            v *= inv_tex_height;
#ifdef GFX_NO_MIRRORED_REPEAT
            // quads with mirror textures on them usually go (-1, +1)
            if (mirror_u) u *= 0.5f;
            if (mirror_v) v *= 0.5f;
#endif
            buf_vbo[buf_vbo_len++] = GFX_OUT_COORD(u);
            buf_vbo[buf_vbo_len++] = GFX_OUT_COORD(v);
#endif
        }

        if (use_fog) {
#ifdef TARGET_PS2
            *vbo_out++ = 255.f - (float)v_arr[i]->color.a; // fog factor (not alpha)
#elif defined(GFX_FOG_INTENSITY_ONLY)
            buf_vbo[buf_vbo_len++] = 255.f - (float)v_arr[i]->color.a; // fog factor (not alpha)
#else
            buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(rdp.fog_color.r);
            buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(rdp.fog_color.g);
            buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(rdp.fog_color.b);
            buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(v_arr[i]->color.a); // fog factor (not alpha)
#endif
        }

        for (int j = 0; j < num_inputs; j++) {
            const union RGBA *color;
            union RGBA tmp;
#ifdef GFX_PACK_COLORS
            union RGBA out = (union RGBA) { { 0x80, 0x80, 0x80, GFX_ALPHA_ONE } };
#endif
            for (int k = 0; k < 1 + (use_alpha ? 1 : 0); k++) {
                uint8_t src = comb->shader_input_mapping[k][j];
#ifdef TARGET_PS2
                /* [port] PS2: For alpha (k == 1), if slot j has no alpha source
                 * mapped (e.g. DRAW_TEX0_COL0_COL1 reads slot j=1 while alpha
                 * was mapped to j=0), fall back to slot 0's alpha source so
                 * PRIM/ENV/SHADE alpha isn't lost. If NO slot has an alpha
                 * color input (alpha comes from TEXEL0 or constant 1), leave
                 * out.a = GFX_ALPHA_ONE instead of clobbering it to 0. */
                if (k == 1 && src == 0) {
                    if (j > 0 && comb->shader_input_mapping[1][0] != 0) {
                        src = comb->shader_input_mapping[1][0];
                    } else {
                        out.a = GFX_ALPHA_ONE;
                        continue;
                    }
                }
#endif
                switch (src) {
                    case CC_PRIM:
#ifdef TARGET_PS2
                        /* [port] PS2: BK often leaves PRIM black and carries the
                         * real colour in the vertex shade (2-cycle combiner
                         * folded to 1-cycle). Prefer shade for RGB (k == 0)
                         * when PRIM is black, but NEVER for alpha (k == 1) so
                         * PRIM.a == 0 invisible objects stay truly invisible. */
                        if (k == 0 &&
                            rdp.prim_color.r == 0 && rdp.prim_color.g == 0 && rdp.prim_color.b == 0 &&
                            (v_arr[i]->color.r || v_arr[i]->color.g || v_arr[i]->color.b)) {
                            color = &v_arr[i]->color;
                            break;
                        }
#endif
                        color = &rdp.prim_color;
                        break;
                    case CC_SHADE:
#ifdef TARGET_PS2
                        if (comb->ps2_fold_k) {
                            /* 2-cycle fold: colour = SHADE * K, K = (1 - PRIM) * ENV + PRIM */
                            static union RGBA k_color;
                            const uint32_t kr = rdp.prim_color.r + rdp.env_color.r - ((rdp.prim_color.r * rdp.env_color.r) >> 8);
                            const uint32_t kg = rdp.prim_color.g + rdp.env_color.g - ((rdp.prim_color.g * rdp.env_color.g) >> 8);
                            const uint32_t kb = rdp.prim_color.b + rdp.env_color.b - ((rdp.prim_color.b * rdp.env_color.b) >> 8);
                            k_color.r = (uint8_t) ((v_arr[i]->color.r * kr) >> 8);
                            k_color.g = (uint8_t) ((v_arr[i]->color.g * kg) >> 8);
                            k_color.b = (uint8_t) ((v_arr[i]->color.b * kb) >> 8);
                            k_color.a = v_arr[i]->color.a;
                            color = &k_color;
                            break;
                        }
#endif
                        color = &v_arr[i]->color;
                        break;
                    case CC_ENV:
                        color = &rdp.env_color;
                        break;
#ifdef TARGET_PS2
                    /* [port] PS2 flat shading: with no texture, a texel source
                     * has to come from somewhere. BK drives most model colour
                     * through PRIM (per-mesh tint) and ENV; the shaded vertex
                     * colour is only valid when lighting ran. Prefer PRIM,
                     * fall back to ENV, then SHADE (the fully-black case is
                     * caught by the grey substitute further down). */
                    case CC_TEXEL0:
                    case CC_TEXEL1:
                        if (rdp.prim_color.r || rdp.prim_color.g || rdp.prim_color.b) {
                            color = &rdp.prim_color;
                        } else if (rdp.env_color.r || rdp.env_color.g || rdp.env_color.b) {
                            color = &rdp.env_color;
                        } else {
                            color = &v_arr[i]->color;
                        }
                        break;
#endif
                    case CC_LOD:
                    {
                        float distance_frac = (v1->w - 3000.0f) / 3000.0f;
                        if (distance_frac < 0.0f) distance_frac = 0.0f;
                        if (distance_frac > 1.0f) distance_frac = 1.0f;
                        tmp.r = tmp.g = tmp.b = tmp.a = distance_frac * 255.0f;
                        color = &tmp;
                        break;
                    }
                    default:
                        memset(&tmp, 0, sizeof(tmp));
                        color = &tmp;
                        break;
                }
#ifndef GFX_PACK_COLORS
                if (k == 0) {
#ifdef TARGET_PS2
                    /* [port] PS2 flat-shading milestone: lighting inputs are
                     * not converted yet, so lit geometry resolves to pure
                     * black. Substitute a mid grey ONLY when the shade is
                     * exactly black, so silhouettes are visible; real colours
                     * pass through untouched. Remove with the lighting/colour
                     * conversion. */
                    if (ps2_gfx_flat_shading && color->r == 0 && color->g == 0 && color->b == 0) {
                        buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(0x60);
                        buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(0x60);
                        buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(0x60);
                    } else {
                        buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(color->r);
                        buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(color->g);
                        buf_vbo[buf_vbo_len++] = GFX_COLOR_CONV(color->b);
                    }
#endif
                } else {
                    if (use_fog && color == &v_arr[i]->color) {
                        // Shade alpha is 100% for fog
                        buf_vbo[buf_vbo_len++] = 1.f;
                    } else {
                        buf_vbo[buf_vbo_len++] = GFX_ALPHA_CONV(color->a);
                    }
                }
            }
#else
                if (k == 0) {
                    // only halve colors if we're going full modulate
                    if (solid_texture) {
                        out.r = GFX_COLOR_CONV(color->r);
                        out.g = GFX_COLOR_CONV(color->g);
                        out.b = GFX_COLOR_CONV(color->b);
                    } else {
                        out.r = color->r;
                        out.g = color->g;
                        out.b = color->b;
                    }
                } else {
                    if (use_fog && color == &v_arr[i]->color)
                        // Shade alpha is 100% for fog
                        out.a = GFX_ALPHA_ONE;
                    else
                        out.a = GFX_ALPHA_CONV(color->a);
                }
            }
#ifdef TARGET_PS2
            if (use_alpha && comb->ps2_fold_env_a) {
                out.a = (uint8_t)(((uint32_t)out.a * (uint32_t)rdp.env_color.a) >> 8);
            }
            /* [port] PS2 flat-shading milestone: lighting/colour inputs are not
             * converted yet, so lit geometry resolves to (0,0,0,0). With alpha
             * blending that leaves the destination untouched — the prim is
             * emitted but invisible (verified: skipping the frame clear still
             * showed nothing). Substitute an opaque mid grey ONLY for a fully
             * transparent black shade so silhouettes are visible; real colours
             * pass through untouched. Remove with the colour conversion. */
            {   /* [port] PS2: applies to the FLAT and TEXTURED paths alike — BK's
                 * vertex alpha is normally 0 (the combiner takes alpha from the
                 * texture), so without this every prim blends to nothing. */
                if (ps2_gfx_flat_shading && out.a == 0) {
                    /* BK's vertex alpha is often 0 in the source data: the
                     * combiner supplies alpha from the texture. With textures
                     * off that makes every prim fully transparent (opaque
                     * draw, invisible result). Force opaque for the flat
                     * milestone only — never on textured/blended draws, or
                     * alpha=0 invisible objects pop back to solid opaque. */
                    out.a = GFX_ALPHA_ONE;
                }
            }
#endif
#ifdef TARGET_PS2
            *(uint32_t *)vbo_out++ = out.rgba;
#else
            ((uint32_t *)buf_vbo)[buf_vbo_len++] = out.rgba;
#endif
#endif
        }
        /*union RGBA *color = &v_arr[i]->color;
        buf_vbo[buf_vbo_len++] = color->r / 255.0f;
        buf_vbo[buf_vbo_len++] = color->g / 255.0f;
        buf_vbo[buf_vbo_len++] = color->b / 255.0f;
        buf_vbo[buf_vbo_len++] = color->a / 255.0f;*/
    }
#ifdef TARGET_PS2
    buf_vbo_len = (size_t)(vbo_out - buf_vbo);
#endif
    if (++buf_vbo_num_tris == MAX_BUFFERED) {
        gfx_flush();
    }
}

#ifdef GFX_MANUAL_CLIPPING
static inline float flerp(const float v0, const float v1, const float t) {
    return v0 + t * (v1 - v0);
}

static inline union RGBA rgba_lerp(const union RGBA c0, const union RGBA c1, const float t) {
    return (union RGBA){{
        c0.r + (c1.r - c0.r) * t,
        c0.g + (c1.g - c0.g) * t,
        c0.b + (c1.b - c0.b) * t,
        c0.a + (c1.a - c0.a) * t,
    }};
}

static inline bool gfx_clip_triangle(struct LoadedVertex *v1, struct LoadedVertex *v2, struct LoadedVertex *v3, const uint8_t clip_and) {
    static const float c_planes[][4] = {
        {  0.0f,  0.0f, -1.0f,  1.0f }, // near
        {  0.0f,  0.0f,  1.0f,  1.0f }, // far
        {  0.0f, -1.0f,  0.0f,  1.0f }, // top
        {  0.0f,  1.0f,  0.0f,  1.0f }, // bottom
        { -1.0f,  0.0f,  0.0f,  1.0f }, // left
        {  1.0f,  0.0f,  0.0f,  1.0f }, // right
    };

    const uint8_t clip_or = v1->clip_rej | v2->clip_rej | v3->clip_rej;

    if (!clip_or) return false; // triangle fully in frustum
#ifdef TARGET_PS2
    /* PS2 GS 4096x4096 coordinate space provides a ~5x NDC guard band around
     * the 640x448 viewport. Skip CPU polygon clipping when all 3 vertices are
     * between near/far and within the guard band — GS scissor clips for free. */
    if (!(clip_or & (CLIP_NEAR | CLIP_FAR | CLIP_GUARD))) return false;
#endif

    struct LoadedVertex v_buf[2][12];
    v_buf[0][0] = *v1;
    v_buf[0][1] = *v2;
    v_buf[0][2] = *v3;
    int v_num[2] = { 3, 0 };
    int v_idx = 0;

    uint8_t plane_idx = 0;
#ifdef TARGET_PS2
    const uint8_t clip_planes = (clip_or & (CLIP_NEAR | CLIP_FAR)) ? CLIP_ALL : (clip_or & CLIP_ALL);
#else
    const uint8_t clip_planes = clip_or;
#endif
    for (uint8_t clip_mask = 1; clip_mask < 64; clip_mask <<= 1, ++plane_idx) {
        if (!(clip_planes & clip_mask)) continue;

        const int num_verts = v_num[v_idx];
        const int outidx = !v_idx;
        const struct LoadedVertex *v_in = v_buf[v_idx];
        struct LoadedVertex *v_out = v_buf[outidx];
        const float *plane = c_planes[plane_idx];

        for (int i = 0; i < num_verts; ++i) {
            const struct LoadedVertex *vthis = &v_in[i];
            const struct LoadedVertex *vnext = &v_in[(i + 1) % num_verts];
            const float d1 = plane[0] * vthis->x + plane[1] * vthis->y + plane[2] * vthis->z + vthis->w;
            const float d2 = plane[0] * vnext->x + plane[1] * vnext->y + plane[2] * vnext->z + vnext->w;
            const bool this_in = d1 > 0.0f;
            const bool next_in = d2 > 0.0f;
            // current is inside clipping plane, push it into output
            if (this_in) v_out[v_num[outidx]++] = *vthis;
            // one of the vertices is outside, clip the edge and push intersection
            if (this_in ^ next_in) {
                struct LoadedVertex *xv = &v_out[v_num[outidx]++];
                if (this_in) {
                    const float t = d1 / (d1 - d2);
                    xv->x = flerp(vthis->x, vnext->x, t);
                    xv->y = flerp(vthis->y, vnext->y, t);
                    xv->z = flerp(vthis->z, vnext->z, t);
                    xv->w = flerp(vthis->w, vnext->w, t);
#ifdef TARGET_PS2
                    xv->inv_w = (xv->w != 0.0f) ? (1.0f / xv->w) : 0.0f;
#endif
                    xv->u = flerp(vthis->u, vnext->u, t);
                    xv->v = flerp(vthis->v, vnext->v, t);
                    xv->color = rgba_lerp(vthis->color, vnext->color, t);
                    xv->clip_rej = 0;
                } else {
                    const float t = d2 / (d2 - d1);
                    xv->x = flerp(vnext->x, vthis->x, t);
                    xv->y = flerp(vnext->y, vthis->y, t);
                    xv->z = flerp(vnext->z, vthis->z, t);
                    xv->w = flerp(vnext->w, vthis->w, t);
#ifdef TARGET_PS2
                    xv->inv_w = (xv->w != 0.0f) ? (1.0f / xv->w) : 0.0f;
#endif
                    xv->u = flerp(vnext->u, vthis->u, t);
                    xv->v = flerp(vnext->v, vthis->v, t);
                    xv->color = rgba_lerp(vnext->color, vthis->color, t);
                }
            }
        }

        if (v_num[outidx] < 3) return true; // not enough for a triangle

        v_idx = outidx;
        v_num[!v_idx] = 0;
    }

    // make a triangle fan
    const int n = v_num[v_idx] - 1;
    const struct LoadedVertex *in = v_buf[v_idx];
#ifdef TARGET_PS2
    for (int i = 0; i <= n; ++i) {
        if (in[i].w <= 0.0001f) return true;
    }
#endif
    for (int i = 1; i < n; ++i)
        gfx_push_triangle(in + 0, in + i, in + i + 1);

    return true;
}
#endif // GFX_MANUAL_CLIPPING

#ifdef TARGET_PS2
unsigned int g_dbg_tri_calls, g_dbg_tri_clip, g_dbg_tri_cull;
#endif
static void gfx_sp_tri1(uint8_t vtx1_idx, uint8_t vtx2_idx, uint8_t vtx3_idx) {
    struct LoadedVertex *v1 = &rsp.loaded_vertices[vtx1_idx];
    struct LoadedVertex *v2 = &rsp.loaded_vertices[vtx2_idx];
    struct LoadedVertex *v3 = &rsp.loaded_vertices[vtx3_idx];

    //if (rand()%2) return;

    const uint8_t clip_and = (v1->clip_rej & v2->clip_rej & v3->clip_rej) & CLIP_ALL;
#ifdef TARGET_PS2
    g_dbg_tri_calls++;
#endif
    if (clip_and) {
#ifdef TARGET_PS2
        g_dbg_tri_clip++;
#endif
        // The whole triangle lies outside the visible area
        return;
    }

    if ((rsp.geometry_mode & G_CULL_BOTH) != 0) {
#ifdef TARGET_PS2
        float dx1 = v1->x_ndc - v2->x_ndc;
        float dy1 = v1->y_ndc - v2->y_ndc;
        float dx2 = v3->x_ndc - v2->x_ndc;
        float dy2 = v3->y_ndc - v2->y_ndc;
#else
        float dx1 = v1->x / (v1->w) - v2->x / (v2->w);
        float dy1 = v1->y / (v1->w) - v2->y / (v2->w);
        float dx2 = v3->x / (v3->w) - v2->x / (v2->w);
        float dy2 = v3->y / (v3->w) - v2->y / (v2->w);
#endif
        float cross = dx1 * dy2 - dy1 * dx2;

        if ((v1->w < 0) ^ (v2->w < 0) ^ (v3->w < 0)) {
            // If one vertex lies behind the eye, negating cross will give the correct result.
            // If all vertices lie behind the eye, the triangle will be rejected anyway.
            cross = -cross;
        }

        switch (rsp.geometry_mode & G_CULL_BOTH) {
            case G_CULL_FRONT:
                if (cross <= 0) return;
                break;
            case G_CULL_BACK:
                if (cross >= 0) return;
                break;
            case G_CULL_BOTH:
                // Why is this even an option?
                return;
        }
    }

#ifdef GFX_MANUAL_CLIPPING
    // clip the triangle and put the resulting triangles into the buffer
    // otherwise put the current triangle
    if (!gfx_clip_triangle(v1, v2, v3, clip_and))
#endif

    gfx_push_triangle(v1, v2, v3);
}

static void gfx_sp_geometry_mode(uint32_t clear, uint32_t set) {
    rsp.geometry_mode &= ~clear;
    rsp.geometry_mode |= set;
}

static void gfx_calc_and_set_viewport(const Vp_t *viewport) {
    // 2 bits fraction
    float width = 2.0f * viewport->vscale[0] / 4.0f;
    float height = 2.0f * viewport->vscale[1] / 4.0f;
    float x = (viewport->vtrans[0] / 4.0f) - width / 2.0f;
    float y = SCREEN_HEIGHT - ((viewport->vtrans[1] / 4.0f) + height / 2.0f);
    
    width *= RATIO_X;
    height *= RATIO_Y;
    x *= RATIO_X;
    y *= RATIO_Y;
    
    rdp.viewport.x = x;
    rdp.viewport.y = y;
    rdp.viewport.width = width;
    rdp.viewport.height = height;
    
    rdp.viewport_or_scissor_changed = true;
}

static void gfx_sp_movemem(uint8_t index, uint8_t offset, const void* data) {
    switch (index) {
        case G_MV_VIEWPORT:
            gfx_calc_and_set_viewport((const Vp_t *) data);
            break;
#if 0
        case G_MV_LOOKATY:
        case G_MV_LOOKATX:
            memcpy(rsp.current_lookat + (index - G_MV_LOOKATY) / 2, data, sizeof(Light_t));
            //rsp.lights_changed = 1;
            break;
#endif
#ifdef F3DEX_GBI_2
        case G_MV_LIGHT: {
            int lightidx = offset / 24 - 2;
            if (lightidx >= 0 && lightidx <= MAX_LIGHTS) { // skip lookat
                // NOTE: reads out of bounds if it is an ambient light
                memcpy(rsp.current_lights + lightidx, data, sizeof(Light_t));
            }
            break;
        }
#else
        case G_MV_L0:
        case G_MV_L1:
        case G_MV_L2:
            // NOTE: reads out of bounds if it is an ambient light
            memcpy(rsp.current_lights + (index - G_MV_L0) / 2, data, sizeof(Light_t));
            break;
#endif
    }
}

#ifdef TARGET_PS2
/* [port] PS2: BK display lists keep N64-style segment references. The ucode
 * address rule is: < 16 MiB is a plain pointer; otherwise seg = top nibble,
 * address = segment_base + (addr & 0xFFFFFF). Segment bases are raw PS2
 * pointers (osVirtualToPhysical is identity), set by gSPSegment ->
 * gMoveWd(G_MW_SEGMENT, seg*4, base).
 *
 * Fail visible, never fault: an unset segment or an address outside EE RAM
 * resolves to NULL and prints (rate limited), so a bad DL cannot take the
 * game down with an unmapped read. */
#define PS2_SEG_COUNT 16
static uintptr_t g_seg_base[PS2_SEG_COUNT]; /* 0 = unset */

static void gfx_seg_bad(const char *why, uintptr_t w1, uint32_t seg, uintptr_t addr) {
    static int printed;
    if (printed < 16) {
        printed++;
        printf("[seg] %s w1=%08x seg=%u base=%08x -> %08x\n",
               why, (unsigned) w1, (unsigned) seg, (unsigned) g_seg_base[seg & 0xF], (unsigned) addr);
        if (printed == 16) printf("[seg] further messages suppressed\n");
    }
}

static inline void *seg_addr(uintptr_t w1) {
    uint32_t seg, off;
    uintptr_t base, addr;

    if (w1 < 0x01000000) {
        return (void *) w1;               /* plain pointer */
    }
    seg = (uint32_t) (w1 >> 24) & 0xF;
    off = (uint32_t) (w1 & 0xFFFFFF);
    base = g_seg_base[seg];
    if (base == 0) {
        gfx_seg_bad("unset segment", w1, seg, 0);
        return NULL;
    }
    addr = base + off;
    if (addr < base || addr >= 0x02000000) {   /* 32 MiB EE RAM */
        gfx_seg_bad("out of range", w1, seg, addr);
        return NULL;
    }
    return (void *) addr;
}
#else
static inline void *seg_addr(uintptr_t w1) {
    return (void *) w1;
}
#endif

static void gfx_sp_moveword(uint8_t index, uint16_t offset, uint32_t data) {
    switch (index) {
        case G_MW_NUMLIGHT:
#ifdef F3DEX_GBI_2
            rsp.current_num_lights = data / 24 + 1; // add ambient light
#else
            // Ambient light is included
            // The 31th bit is a flag that lights should be recalculated
            rsp.current_num_lights = (data - 0x80000000U) / 32;
#endif
            rsp.lights_changed = 1;
            break;
        case G_MW_FOG:
            rsp.fog_mul = (int16_t)(data >> 16);
            rsp.fog_offset = (int16_t)data;
            break;
#ifdef TARGET_PS2
        case G_MW_SEGMENT: {
            /* [port] PS2: gSPSegment(pkt, seg, base) -> offset = seg * 4 */
            uint8_t seg = (uint8_t) (offset / 4);
            if (seg < PS2_SEG_COUNT) {
                g_seg_base[seg] = (uintptr_t) data;
            }
            break;
        }
#endif
    }
}

static void gfx_sp_texture(uint16_t sc, uint16_t tc, uint8_t level, uint8_t tile, uint8_t on) {
    rsp.texture_scaling_factor.s = sc;
    rsp.texture_scaling_factor.t = tc;
#ifdef TARGET_PS2
    if (on) {
        rsp.render_tile = tile & 7;
        memcpy(&rdp.texture_tile, &rdp.tiles[rsp.render_tile], sizeof(rdp.texture_tile));
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
#endif
}

static void gfx_dp_set_scissor(uint32_t mode, uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry) {
    float x = ulx / 4.0f * RATIO_X;
    float y = (SCREEN_HEIGHT - lry / 4.0f) * RATIO_Y;
    float width = (lrx - ulx) / 4.0f * RATIO_X;
    float height = (lry - uly) / 4.0f * RATIO_Y;
    
    rdp.scissor.x = x;
    rdp.scissor.y = y;
    rdp.scissor.width = width;
    rdp.scissor.height = height;
    
    rdp.viewport_or_scissor_changed = true;
}

static void gfx_dp_set_texture_image(uint32_t format, uint32_t size, uint32_t width, const void* addr) {
    rdp.texture_to_load.addr = addr;
    rdp.texture_to_load.siz = size;
#ifdef TARGET_PS2
    rdp.texture_to_load.img_width = width + 1;
#endif
}

static void gfx_dp_set_tile(uint8_t fmt, uint32_t siz, uint32_t line, uint32_t tmem, uint8_t tile, uint32_t palette, uint32_t cmt, uint32_t maskt, uint32_t shiftt, uint32_t cms, uint32_t masks, uint32_t shifts) {
#ifdef TARGET_PS2
    uint8_t tid = tile & 7;
    rdp.tiles[tid].fmt = fmt;
    rdp.tiles[tid].siz = siz;
    rdp.tiles[tid].palette = palette;
    /* [port] PS2: on N64 RDP, G_TX_NOMASK (masks/maskt == 0) disables wrapping
     * and clamps to the tile bounds even when G_TX_CLAMP isn't explicitly set.
     * Without this, GS_CMODE_REPEAT wraps the opposite edge into bilinear taps,
     * creating 1-pixel horizontal/vertical seam lines across tiled sprites. */
    rdp.tiles[tid].cms = (masks == 0) ? (cms | G_TX_CLAMP) : cms;
    rdp.tiles[tid].cmt = (maskt == 0) ? (cmt | G_TX_CLAMP) : cmt;
    rdp.tiles[tid].line_size_bytes = line * 8;
    if (tid == rsp.render_tile) {
        memcpy(&rdp.texture_tile, &rdp.tiles[tid], sizeof(rdp.texture_tile));
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
    if (tile == G_TX_LOADTILE) {
        rdp.texture_to_load.tile_number = (tmem / 256) & 1;
        rdp.texture_to_load.line_size_bytes = line * 8;
    }
#else
    if (tile == G_TX_RENDERTILE) {
        rdp.texture_tile.fmt = fmt;
        rdp.texture_tile.siz = siz;
        rdp.texture_tile.palette = palette;
        rdp.texture_tile.cms = cms;
        rdp.texture_tile.cmt = cmt;
        rdp.texture_tile.line_size_bytes = line * 8;
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
    
    if (tile == G_TX_LOADTILE || tile == 6) {
        rdp.texture_to_load.tile_number = (tmem / 256) & 1;
        rdp.texture_to_load.line_size_bytes = line * 8;
    }
#endif
}

static void gfx_dp_set_tile_size(uint8_t tile, uint16_t uls, uint16_t ult, uint16_t lrs, uint16_t lrt) {
#ifdef TARGET_PS2
    uint8_t tid = tile & 7;
    rdp.tiles[tid].uls = uls;
    rdp.tiles[tid].ult = ult;
    rdp.tiles[tid].lrs = lrs;
    rdp.tiles[tid].lrt = lrt;
    if (tid == rsp.render_tile) {
        memcpy(&rdp.texture_tile, &rdp.tiles[tid], sizeof(rdp.texture_tile));
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
#else
    if (tile == G_TX_RENDERTILE) {
        rdp.texture_tile.uls = uls;
        rdp.texture_tile.ult = ult;
        rdp.texture_tile.lrs = lrs;
        rdp.texture_tile.lrt = lrt;
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
#endif
}

static void gfx_dp_load_tlut(uint8_t tile, uint32_t high_index) {
    SUPPORT_CHECK(tile == G_TX_LOADTILE);
    SUPPORT_CHECK(rdp.texture_to_load.siz == G_IM_SIZ_16b);
    rdp.palette = rdp.texture_to_load.addr;
    rdp.tlut_count = (uint16_t)(high_index + 1);
    rdp.textures_changed[0] = true;
    rdp.textures_changed[1] = true;
}

static void gfx_dp_load_block(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t dxt) {
    if (tile == 1) return;
    SUPPORT_CHECK(tile == G_TX_LOADTILE);
    SUPPORT_CHECK(uls == 0);
    SUPPORT_CHECK(ult == 0);
    
    // The lrs field rather seems to be number of pixels to load
    uint32_t word_size_shift;
    switch (rdp.texture_to_load.siz) {
        case G_IM_SIZ_4b:
            word_size_shift = 0; // Or -1? It's unused in SM64 anyway.
            break;
        case G_IM_SIZ_8b:
            word_size_shift = 0;
            break;
        case G_IM_SIZ_16b:
            word_size_shift = 1;
            break;
        case G_IM_SIZ_32b:
            word_size_shift = 2;
            break;
    }
    uint32_t size_bytes = (lrs + 1) << word_size_shift;
    rdp.loaded_texture[rdp.texture_to_load.tile_number].size_bytes = size_bytes;
    assert(size_bytes <= 4096 && "bug: too big texture");
    rdp.loaded_texture[rdp.texture_to_load.tile_number].addr = rdp.texture_to_load.addr;
#ifdef TARGET_PS2
    rdp.loaded_texture[rdp.texture_to_load.tile_number].cache_addr = rdp.texture_to_load.addr;
    rdp.loaded_texture[rdp.texture_to_load.tile_number].load_key = 0;
    rdp.loaded_texture[rdp.texture_to_load.tile_number].repack_needed = false;
#endif
    
    rdp.textures_changed[rdp.texture_to_load.tile_number] = true;
}

static void gfx_dp_load_tile(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t lrt) {
    if (tile == 1) return;
    SUPPORT_CHECK(tile == G_TX_LOADTILE);
#ifndef TARGET_PS2
    SUPPORT_CHECK(uls == 0);
    SUPPORT_CHECK(ult == 0);
#endif

    uint32_t nrows = ((lrt - ult) >> G_TEXTURE_IMAGE_FRAC) + 1;
    uint32_t npix = (((lrs - uls) >> G_TEXTURE_IMAGE_FRAC) + 1) * nrows;
    uint32_t size_bytes;
    if (rdp.texture_to_load.line_size_bytes > 0) {
        size_bytes = nrows * rdp.texture_to_load.line_size_bytes;
#ifdef TARGET_PS2
        /* On N64, G_IM_SIZ_32b sets line in TMEM half-lines (w*2 bytes, not w*4).
         * import_texture_rgba32 expects full byte count (nrows * w * 4). */
        if (rdp.texture_to_load.siz == G_IM_SIZ_32b) {
            size_bytes <<= 1;
        }
#endif
    } else {
        switch (rdp.texture_to_load.siz) {
            case G_IM_SIZ_4b:
                size_bytes = (npix + 1) >> 1;
                break;
            case G_IM_SIZ_8b:
                size_bytes = npix;
                break;
            case G_IM_SIZ_16b:
                size_bytes = npix << 1;
                break;
            case G_IM_SIZ_32b:
                size_bytes = npix << 2;
                break;
            default:
                size_bytes = npix;
                break;
        }
    }
    if (size_bytes > 4096) size_bytes = 4096;
    rdp.loaded_texture[rdp.texture_to_load.tile_number].size_bytes = size_bytes;

    assert(size_bytes <= 4096 && "bug: too big texture");
#ifdef TARGET_PS2
    {
        /* [port] PS2: G_LOADTILE copies rows from DRAM (stride = G_SETTIMG width)
         * into TMEM (stride = line * 8 bytes). When DRAM width != TMEM stride
         * (e.g. HUD digits/font glyphs like 20x24 or 12x24) or (uls, ult) != (0,0),
         * record the strided repack parameters and defer the actual row copy to
         * import_texture() on a texture-cache miss (zero copy on cache hits!). */
        uint8_t tnum = rdp.texture_to_load.tile_number;
        const uint8_t *src = rdp.texture_to_load.addr;
        uint32_t tmem_stride = rdp.texture_to_load.line_size_bytes;
        if (rdp.texture_to_load.siz == G_IM_SIZ_32b) tmem_stride <<= 1;
        uint32_t img_w = rdp.texture_to_load.img_width;
        uint32_t uls_px = uls >> G_TEXTURE_IMAGE_FRAC;
        uint32_t ult_px = ult >> G_TEXTURE_IMAGE_FRAC;
        uint32_t tile_w_px = ((lrs - uls) >> G_TEXTURE_IMAGE_FRAC) + 1;
        uint32_t dram_stride, uls_bytes, tile_row_bytes;
        switch (rdp.texture_to_load.siz) {
            case G_IM_SIZ_4b:
                dram_stride = (img_w + 1) >> 1;
                uls_bytes = uls_px >> 1;
                tile_row_bytes = (tile_w_px + 1) >> 1;
                break;
            case G_IM_SIZ_8b:
                dram_stride = img_w;
                uls_bytes = uls_px;
                tile_row_bytes = tile_w_px;
                break;
            case G_IM_SIZ_16b:
                dram_stride = img_w << 1;
                uls_bytes = uls_px << 1;
                tile_row_bytes = tile_w_px << 1;
                break;
            case G_IM_SIZ_32b:
                dram_stride = img_w << 2;
                uls_bytes = uls_px << 2;
                tile_row_bytes = tile_w_px << 2;
                break;
            default:
                dram_stride = img_w;
                uls_bytes = uls_px;
                tile_row_bytes = tile_w_px;
                break;
        }
        if (src != NULL && tmem_stride > 0 && dram_stride > 0 &&
            (dram_stride != tmem_stride || uls_px != 0 || ult_px != 0)) {
            uint32_t copy_bytes = tile_row_bytes;
            if (copy_bytes > tmem_stride) copy_bytes = tmem_stride;
            if (uls_bytes < dram_stride) {
                if (uls_bytes + copy_bytes > dram_stride) copy_bytes = dram_stride - uls_bytes;
            } else {
                copy_bytes = 0;
            }
            uint32_t max_rows = 4096u / tmem_stride;
            uint32_t rows = (nrows <= max_rows) ? nrows : max_rows;
            rdp.loaded_texture[tnum].addr = src;
            rdp.loaded_texture[tnum].cache_addr = src;
            rdp.loaded_texture[tnum].load_key = (img_w & 0x3FFu)
                                              | ((uls_px & 0x3FFu) << 10)
                                              | ((ult_px & 0x3FFu) << 20)
                                              | (1u << 30);
            rdp.loaded_texture[tnum].repack_needed = true;
            rdp.loaded_texture[tnum].repack_odd_ci4 = (rdp.texture_to_load.siz == G_IM_SIZ_4b) && ((uls_px & 1u) != 0);
            rdp.loaded_texture[tnum].repack_dram_stride = (uint16_t)dram_stride;
            rdp.loaded_texture[tnum].repack_tmem_stride = (uint16_t)tmem_stride;
            rdp.loaded_texture[tnum].repack_uls_bytes = (uint16_t)uls_bytes;
            rdp.loaded_texture[tnum].repack_ult_px = (uint16_t)ult_px;
            rdp.loaded_texture[tnum].repack_copy_bytes = (uint16_t)copy_bytes;
            rdp.loaded_texture[tnum].repack_rows = (uint16_t)rows;
        } else {
            rdp.loaded_texture[tnum].addr = src;
            rdp.loaded_texture[tnum].cache_addr = src;
            rdp.loaded_texture[tnum].load_key = 0;
            rdp.loaded_texture[tnum].repack_needed = false;
        }
    }
#else
    rdp.loaded_texture[rdp.texture_to_load.tile_number].addr = rdp.texture_to_load.addr;
#endif
#ifdef TARGET_PS2
    if (rdp.texture_to_load.tile_number == 0) {
        rdp.texture_tile.uls = uls;
        rdp.texture_tile.ult = ult;
        rdp.texture_tile.lrs = lrs;
        rdp.texture_tile.lrt = lrt;
    }
#else
    rdp.texture_tile.uls = uls;
    rdp.texture_tile.ult = ult;
    rdp.texture_tile.lrs = lrs;
    rdp.texture_tile.lrt = lrt;
#endif

    rdp.textures_changed[rdp.texture_to_load.tile_number] = true;
}


static uint8_t color_comb_component(uint32_t v) {
    switch (v) {
        case G_CCMUX_TEXEL0:
            return CC_TEXEL0;
        case G_CCMUX_TEXEL1:
            return CC_TEXEL1;
        case G_CCMUX_PRIMITIVE:
            return CC_PRIM;
        case G_CCMUX_SHADE:
            return CC_SHADE;
        case G_CCMUX_ENVIRONMENT:
            return CC_ENV;
        case G_CCMUX_TEXEL0_ALPHA:
            return CC_TEXEL0A;
        case G_CCMUX_LOD_FRACTION:
            return CC_LOD;
        default:
            return CC_0;
    }
}

static inline uint32_t color_comb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return color_comb_component(a) |
           (color_comb_component(b) << 3) |
           (color_comb_component(c) << 6) |
           (color_comb_component(d) << 9);
}

static void gfx_dp_set_combine_mode(uint32_t rgb, uint32_t alpha) {
    rdp.combine_mode = rgb | (alpha << 12);
}

static void gfx_dp_set_env_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    rdp.env_color.r = r;
    rdp.env_color.g = g;
    rdp.env_color.b = b;
    rdp.env_color.a = a;
}

static void gfx_dp_set_prim_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    rdp.prim_color.r = r;
    rdp.prim_color.g = g;
    rdp.prim_color.b = b;
    rdp.prim_color.a = a;
}

static void gfx_dp_set_blend_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    /* [port] PS2: BK's F3DEX emits G_SETBLENDCOLOR; SM64's ucode did not, so
     * this renderer had no state for it. Record it so the command is mapped
     * and visible in state, and flag that no backend consumes it yet. */
    rdp.blend_color.r = r;
    rdp.blend_color.g = g;
    rdp.blend_color.b = b;
    rdp.blend_color.a = a;
}

static void gfx_dp_set_fog_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    rdp.fog_color.r = r;
    rdp.fog_color.g = g;
    rdp.fog_color.b = b;
    rdp.fog_color.a = a;
    if (gfx_rapi->set_fog_color)
        gfx_rapi->set_fog_color(r, g, b);
}

static void gfx_dp_set_fill_color(uint32_t packed_color) {
    uint16_t col16 = (uint16_t)packed_color;
    uint32_t r = col16 >> 11;
    uint32_t g = (col16 >> 6) & 0x1f;
    uint32_t b = (col16 >> 1) & 0x1f;
    uint32_t a = col16 & 1;
    rdp.fill_color.r = SCALE_5_8(r);
    rdp.fill_color.g = SCALE_5_8(g);
    rdp.fill_color.b = SCALE_5_8(b);
    rdp.fill_color.a = a * 255;
}

static void gfx_draw_rectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry) {
    uint32_t saved_other_mode_h = rdp.other_mode_h;
    uint32_t cycle_type = (rdp.other_mode_h & (3U << G_MDSFT_CYCLETYPE));
    
    if (cycle_type == G_CYC_COPY) {
        rdp.other_mode_h = (rdp.other_mode_h & ~(3U << G_MDSFT_TEXTFILT)) | G_TF_POINT;
    }
    
    // U10.2 coordinates
    float ulxf = ulx;
    float ulyf = uly;
    float lrxf = lrx;
    float lryf = lry;
    
    ulxf = ulxf / (4.0f * HALF_SCREEN_WIDTH) - 1.0f;
    ulyf = -(ulyf / (4.0f * HALF_SCREEN_HEIGHT)) + 1.0f;
    lrxf = lrxf / (4.0f * HALF_SCREEN_WIDTH) - 1.0f;
    lryf = -(lryf / (4.0f * HALF_SCREEN_HEIGHT)) + 1.0f;
    
    ulxf = gfx_adjust_x_for_aspect_ratio(ulxf);
    lrxf = gfx_adjust_x_for_aspect_ratio(lrxf);
    
    struct LoadedVertex* ul = &rsp.loaded_vertices[MAX_VERTICES + 0];
    struct LoadedVertex* ll = &rsp.loaded_vertices[MAX_VERTICES + 1];
    struct LoadedVertex* lr = &rsp.loaded_vertices[MAX_VERTICES + 2];
    struct LoadedVertex* ur = &rsp.loaded_vertices[MAX_VERTICES + 3];
    
    ul->x = ulxf;
    ul->y = ulyf;
    ul->z = -1.0f;
    ul->w = 1.0f;
    
    ll->x = ulxf;
    ll->y = lryf;
    ll->z = -1.0f;
    ll->w = 1.0f;
    
    lr->x = lrxf;
    lr->y = lryf;
    lr->z = -1.0f;
    lr->w = 1.0f;
    
    ur->x = lrxf;
    ur->y = ulyf;
    ur->z = -1.0f;
    ur->w = 1.0f;
#ifdef TARGET_PS2
    ul->inv_w = ll->inv_w = lr->inv_w = ur->inv_w = 1.0f;
    ul->x_ndc = ulxf; ul->y_ndc = ulyf;
    ll->x_ndc = ulxf; ll->y_ndc = lryf;
    lr->x_ndc = lrxf; lr->y_ndc = lryf;
    ur->x_ndc = lrxf; ur->y_ndc = ulyf;
#endif
    
    // The coordinates for texture rectangle shall bypass the viewport setting
    struct XYWidthHeight default_viewport = {0, 0, gfx_current_dimensions.width, gfx_current_dimensions.height};
    struct XYWidthHeight viewport_saved = rdp.viewport;
    uint32_t geometry_mode_saved = rsp.geometry_mode;
    
    rdp.viewport = default_viewport;
    rdp.viewport_or_scissor_changed = true;
    rsp.geometry_mode = 0;
    
    gfx_sp_tri1(MAX_VERTICES + 0, MAX_VERTICES + 1, MAX_VERTICES + 3);
    gfx_sp_tri1(MAX_VERTICES + 1, MAX_VERTICES + 2, MAX_VERTICES + 3);
    
    rsp.geometry_mode = geometry_mode_saved;
    rdp.viewport = viewport_saved;
    rdp.viewport_or_scissor_changed = true;
    
    if (cycle_type == G_CYC_COPY) {
        rdp.other_mode_h = saved_other_mode_h;
    }
}

static void gfx_dp_texture_rectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry, uint8_t tile, int16_t uls, int16_t ult, int16_t dsdx, int16_t dtdy, bool flip) {
#ifdef TARGET_PS2
    uint8_t saved_render_tile = rsp.render_tile;
    if ((tile & 7) != rsp.render_tile) {
        rsp.render_tile = tile & 7;
        memcpy(&rdp.texture_tile, &rdp.tiles[rsp.render_tile], sizeof(rdp.texture_tile));
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
#endif
    uint32_t saved_combine_mode = rdp.combine_mode;
    if ((rdp.other_mode_h & (3U << G_MDSFT_CYCLETYPE)) == G_CYC_COPY) {
        // Per RDP Command Summary Set Tile's shift s and this dsdx should be set to 4 texels
        // Divide by 4 to get 1 instead
        dsdx >>= 2;
        
        // Color combiner is turned off in copy mode
        gfx_dp_set_combine_mode(color_comb(0, 0, 0, G_CCMUX_TEXEL0), color_comb(0, 0, 0, G_ACMUX_TEXEL0));
        
        // Per documentation one extra pixel is added in this modes to each edge
        lrx += 1 << 2;
        lry += 1 << 2;
    }
    
    // uls and ult are S10.5
    // dsdx and dtdy are S5.10
    // lrx, lry, ulx, uly are U10.2
    // lrs, lrt are S10.5
    if (flip) {
        dsdx = -dsdx;
        dtdy = -dtdy;
    }
    int16_t width = !flip ? lrx - ulx : lry - uly;
    int16_t height = !flip ? lry - uly : lrx - ulx;
    float lrs = ((uls << 7) + dsdx * width) >> 7;
    float lrt = ((ult << 7) + dtdy * height) >> 7;
    
    struct LoadedVertex* ul = &rsp.loaded_vertices[MAX_VERTICES + 0];
    struct LoadedVertex* ll = &rsp.loaded_vertices[MAX_VERTICES + 1];
    struct LoadedVertex* lr = &rsp.loaded_vertices[MAX_VERTICES + 2];
    struct LoadedVertex* ur = &rsp.loaded_vertices[MAX_VERTICES + 3];
    ul->u = uls;
    ul->v = ult;
    lr->u = lrs;
    lr->v = lrt;
    if (!flip) {
        ll->u = uls;
        ll->v = lrt;
        ur->u = lrs;
        ur->v = ult;
    } else {
        ll->u = lrs;
        ll->v = ult;
        ur->u = uls;
        ur->v = lrt;
    }
    
    gfx_draw_rectangle(ulx, uly, lrx, lry);
    rdp.combine_mode = saved_combine_mode;
#ifdef TARGET_PS2
    if (saved_render_tile != rsp.render_tile) {
        rsp.render_tile = saved_render_tile;
        memcpy(&rdp.texture_tile, &rdp.tiles[rsp.render_tile], sizeof(rdp.texture_tile));
        rdp.textures_changed[0] = true;
        rdp.textures_changed[1] = true;
    }
#endif
}

static void gfx_dp_fill_rectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry) {
    if (rdp.color_image_address == rdp.z_buf_address) {
        // Don't clear Z buffer here since we already did it with glClear
        return;
    }
    uint32_t mode = (rdp.other_mode_h & (3U << G_MDSFT_CYCLETYPE));
    
    if (mode == G_CYC_COPY || mode == G_CYC_FILL) {
        // Per documentation one extra pixel is added in this modes to each edge
        lrx += 1 << 2;
        lry += 1 << 2;
    }
    
    for (int i = MAX_VERTICES; i < MAX_VERTICES + 4; i++) {
        struct LoadedVertex* v = &rsp.loaded_vertices[i];
        v->color = rdp.fill_color;
    }
    
    uint32_t saved_combine_mode = rdp.combine_mode;
    gfx_dp_set_combine_mode(color_comb(0, 0, 0, G_CCMUX_SHADE), color_comb(0, 0, 0, G_ACMUX_SHADE));
    gfx_draw_rectangle(ulx, uly, lrx, lry);
    rdp.combine_mode = saved_combine_mode;
}

static void gfx_dp_set_z_image(void *z_buf_address) {
    rdp.z_buf_address = z_buf_address;
}

static void gfx_dp_set_color_image(uint32_t format, uint32_t size, uint32_t width, void* address) {
    rdp.color_image_address = address;
}

static void gfx_sp_set_other_mode(uint32_t shift, uint32_t num_bits, uint64_t mode) {
    uint64_t mask = (((uint64_t)1 << num_bits) - 1) << shift;
    uint64_t om = rdp.other_mode_l | ((uint64_t)rdp.other_mode_h << 32);
    om = (om & ~mask) | mode;
    rdp.other_mode_l = (uint32_t)om;
    rdp.other_mode_h = (uint32_t)(om >> 32);
}


#define C0(pos, width) ((cmd->words.w0 >> (pos)) & ((1U << width) - 1))
#define C1(pos, width) ((cmd->words.w1 >> (pos)) & ((1U << width) - 1))

#ifdef TARGET_PS2
/* [triage] opcode histogram over the WHOLE DL tree (child DLs included),
 * printed once per frame from gfx_run. */
static unsigned int g_dbg_op[256];
unsigned int ps2_gfx_op_count(unsigned int op) { return g_dbg_op[op & 0xFF]; }
void ps2_gfx_op_reset(void) { memset(g_dbg_op, 0, sizeof g_dbg_op); }
#endif

#ifdef TARGET_PS2
/* [port] PS2: fold BK's 2-cycle combine modes into the single (a-b)*c+d the
 * interpreter can evaluate.
 *
 * The RDP runs pass 1 first; its output is COMBINED in pass 2. gfx_run_dl only
 * decoded pass 1 and treated COMBINED as 0, so a mode whose pass 2 is
 * "COMBINED * SHADE" collapsed to black — which is why the vertex-coloured
 * gradient background rendered black.
 *
 * Mux layout for this GBI (gbi.h GCCc0/GCCc1), raw from the command words:
 *   w0: a0[23:20] c0[19:15] Aa0[14:12] Ac0[11:9] a1[8:5] c1[4:0]
 *   w1: b0[31:28] d0[17:15] Ab0[14:12] Ad0[11:9] b1[27:24] Aa1[23:21] Ac1[20:18] d1[8:6] Ab1[5:3] Ad1[2:0]
 * Both intro modes are the same family:
 *   pass 1 rgb = (M - PRIM)*ENV + PRIM, alpha = pass-1 expression
 *   pass 2 rgb = COMBINED * SHADE,  alpha = COMBINED * ENV_A
 * with M = TEXEL0 (textured) or M = 1 (G_CCMUX_1 == 6: plain vertex colour).
 * Result: rgb = M' * SHADE, where M' is TEXEL0, or a constant K = (1-PRIM)*ENV+PRIM
 * applied to the vertex colour on the CPU (ps2_fold_k), so it tracks later
 * SetPrim/SetEnv. The alpha's "* ENV_A" is dropped (assumed opaque). */
#define PS2_CC_FOLD_K    (1u << 28)
#define PS2_CC_FOLD_ENVA (1u << 29)
static void ps2_fold_combine(Gfx *cmd) {
    uint32_t w0 = cmd->words.w0, w1 = cmd->words.w1;
    uint32_t a0 = (w0 >> 20) & 0xF, c0 = (w0 >> 15) & 0x1F, Aa0 = (w0 >> 12) & 7, Ac0 = (w0 >> 9) & 7;
    uint32_t a1 = (w0 >> 5) & 0xF, c1 = w0 & 0x1F;
    uint32_t b0 = (w1 >> 28) & 0xF, d0 = (w1 >> 15) & 7, Ab0 = (w1 >> 12) & 7, Ad0 = (w1 >> 9) & 7;
    uint32_t b1 = (w1 >> 24) & 0xF, Aa1 = (w1 >> 21) & 7, Ac1 = (w1 >> 18) & 7;
    uint32_t d1 = (w1 >> 6) & 7, Ab1 = (w1 >> 3) & 7, Ad1 = w1 & 7;
    uint32_t rgb, alpha;
    uint32_t env_a_flag = 0;

    rdp.ps2_fold_ok = false;
    /* Check if pass 2 alpha multiplies COMBINED by ENV_A: (COMBINED - 0) * ENV + 0 */
    if (Aa1 == 0 && Ab1 == 7 && Ad1 == 7 && Ac1 == G_ACMUX_ENVIRONMENT) {
        env_a_flag = PS2_CC_FOLD_ENVA;
    }

    /* pass 2: rgb = (COMBINED - 0) * SHADE + 0 */
    if (a1 == 0 && b1 == 0xF && d1 == 7 && c1 == G_CCMUX_SHADE) {
        if (b0 == G_CCMUX_PRIMITIVE && c0 == G_CCMUX_ENVIRONMENT && d0 == G_CCMUX_PRIMITIVE) {
            if (a0 == G_CCMUX_TEXEL0) {
                /* TEXEL0 * SHADE: the backend's textured-modulate path */
                rgb = color_comb(G_CCMUX_TEXEL0, 0, G_CCMUX_SHADE, 0);
            } else if (a0 == G_CCMUX_1) {
                /* K * SHADE with K = (1 - PRIM) * ENV + PRIM */
                rgb = color_comb(0, 0, 0, G_CCMUX_SHADE) | PS2_CC_FOLD_K;
            } else {
                return;
            }
            alpha = color_comb(Aa0, Ab0, Ac0, Ad0);
            rdp.ps2_cc_folded = rgb | (alpha << 12) | env_a_flag;
            rdp.ps2_fold_ok = true;
            return;
        }
        /* G_CC_TRILERP in pass 1: (TEXEL1 - TEXEL0) * LOD_FRACTION + TEXEL0
         * Collapse to base mip level TEXEL0 * SHADE + pass-2 ENV_A so it doesn't
         * fall through to the broken 2-pass DRAW_TEX0_TEX1_COL0 path. */
        if (a0 == G_CCMUX_TEXEL1 && b0 == G_CCMUX_TEXEL0 &&
            c0 == G_CCMUX_LOD_FRACTION && d0 == G_CCMUX_TEXEL0) {
            rgb = color_comb(G_CCMUX_TEXEL0, 0, G_CCMUX_SHADE, 0);
            alpha = color_comb(Aa0, Ab0, Ac0, Ad0);
            rdp.ps2_cc_folded = rgb | (alpha << 12) | env_a_flag;
            rdp.ps2_fold_ok = true;
            return;
        }
    }

    /* pass 2 RGB is identity (0-0)*0 + COMBINED, with pass 2 alpha = COMBINED * ENV_A */
    if (env_a_flag && d1 == 0 && (c1 == 0x1F || a1 == b1)) {
        rgb = color_comb(a0, b0, c0, d0);
        alpha = color_comb(Aa0, Ab0, Ac0, Ad0);
        rdp.ps2_cc_folded = rgb | (alpha << 12) | env_a_flag;
        rdp.ps2_fold_ok = true;
        return;
    }
}
#endif

static void gfx_run_dl(Gfx* cmd) {
    int dummy = 0;
#ifdef TARGET_PS2
    {   /* [triage] first 12 commands of the first DL, one printf (thread-safe) */
        static int dumped;
        if (!dumped) {
            dumped = 1;
            printf("[dldump] ptr=%p opcodes: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                   (void *) cmd,
                   (unsigned) (cmd[0].words.w0 >> 24), (unsigned) (cmd[1].words.w0 >> 24),
                   (unsigned) (cmd[2].words.w0 >> 24), (unsigned) (cmd[3].words.w0 >> 24),
                   (unsigned) (cmd[4].words.w0 >> 24), (unsigned) (cmd[5].words.w0 >> 24),
                   (unsigned) (cmd[6].words.w0 >> 24), (unsigned) (cmd[7].words.w0 >> 24),
                   (unsigned) (cmd[8].words.w0 >> 24), (unsigned) (cmd[9].words.w0 >> 24),
                   (unsigned) (cmd[10].words.w0 >> 24), (unsigned) (cmd[11].words.w0 >> 24),
                   (unsigned) (cmd[12].words.w0 >> 24), (unsigned) (cmd[13].words.w0 >> 24),
                   (unsigned) (cmd[14].words.w0 >> 24), (unsigned) (cmd[15].words.w0 >> 24),
                   (unsigned) (cmd[16].words.w0 >> 24), (unsigned) (cmd[17].words.w0 >> 24),
                   (unsigned) (cmd[18].words.w0 >> 24), (unsigned) (cmd[19].words.w0 >> 24));
        }
    }
#endif
    for (;;) {
#ifdef TARGET_PS2
        if (((uintptr_t)cmd & 0x38u) == 0) {
            asm __volatile__ ("pref 0, 64(%0)" : : "r" (cmd));
        }
#endif
        uint32_t opcode = cmd->words.w0 >> 24;
#ifdef TARGET_PS2
        g_dbg_op[opcode]++;
#endif
        
        switch (opcode) {
            // RSP commands:
            case G_MTX:
#ifdef F3DEX_GBI_2
                gfx_sp_matrix(C0(0, 8) ^ G_MTX_PUSH, (const int32_t *) seg_addr(cmd->words.w1));
#else
                gfx_sp_matrix(C0(16, 8), (const int32_t *) seg_addr(cmd->words.w1));
#endif
                break;
            case (uint8_t)G_POPMTX:
#ifdef F3DEX_GBI_2
                gfx_sp_pop_matrix(cmd->words.w1 / 64);
#else
                gfx_sp_pop_matrix(1);
#endif
                break;
            case G_MOVEMEM:
#ifdef F3DEX_GBI_2
                gfx_sp_movemem(C0(0, 8), C0(8, 8) * 8, seg_addr(cmd->words.w1));
#else
                gfx_sp_movemem(C0(16, 8), 0, seg_addr(cmd->words.w1));
#endif
                break;
            case (uint8_t)G_MOVEWORD:
#ifdef F3DEX_GBI_2
                gfx_sp_moveword(C0(16, 8), C0(0, 16), cmd->words.w1);
#else
                gfx_sp_moveword(C0(0, 8), C0(8, 16), cmd->words.w1);
#endif
                break;
            case (uint8_t)G_TEXTURE:
#ifdef F3DEX_GBI_2
                gfx_sp_texture(C1(16, 16), C1(0, 16), C0(11, 3), C0(8, 3), C0(1, 7));
#else
                gfx_sp_texture(C1(16, 16), C1(0, 16), C0(11, 3), C0(8, 3), C0(0, 8));
#endif
                break;
            case G_VTX:
#ifdef F3DEX_GBI_2
                gfx_sp_vertex(C0(12, 8), C0(1, 7) - C0(12, 8), seg_addr(cmd->words.w1));
#elif defined(F3DEX_GBI) || defined(F3DLP_GBI)
                gfx_sp_vertex(C0(10, 6), C0(16, 8) / 2, seg_addr(cmd->words.w1));
#else
                gfx_sp_vertex((C0(0, 16)) / sizeof(Vtx), C0(16, 4), seg_addr(cmd->words.w1));
#endif
                break;
            case G_DL: {
                Gfx *sub = (Gfx *)seg_addr(cmd->words.w1);
                if (C0(16, 1) == 0) {
                    // Push return address
                    if (sub != NULL) gfx_run_dl(sub);
                } else {
                    if (sub == NULL) return;
                    cmd = sub;
                    --cmd; // increase after break
                }
                break;
            }
            case (uint8_t)G_ENDDL:
                return;
            case G_RDPPIPESYNC:  /* [port] PS2: RDP syncs only order GS state
                                  * changes; this renderer applies them in DL
                                  * order, so they are implicit no-ops. BK's
                                  * F3DEX emits them; SM64's ucode did not. */
            case G_RDPTILESYNC:
            case G_RDPLOADSYNC:
            case G_RDPFULLSYNC:  /* [port] PS2: nothing to wait for — the
                                  * renderer is synchronous. */
                break;
#ifdef F3DEX_GBI_2
            case G_GEOMETRYMODE:
                gfx_sp_geometry_mode(~C0(0, 24), cmd->words.w1);
                break;
#else
            case (uint8_t)G_SETGEOMETRYMODE:
                gfx_sp_geometry_mode(0, cmd->words.w1);
                break;
            case (uint8_t)G_CLEARGEOMETRYMODE:
                gfx_sp_geometry_mode(cmd->words.w1, 0);
                break;
#endif
            case (uint8_t)G_TRI1:
#ifdef F3DEX_GBI_2
                gfx_sp_tri1(C0(16, 8) / 2, C0(8, 8) / 2, C0(0, 8) / 2);
#elif defined(F3DEX_GBI) || defined(F3DLP_GBI)
                gfx_sp_tri1(C1(16, 8) / 2, C1(8, 8) / 2, C1(0, 8) / 2);
#else
                gfx_sp_tri1(C1(16, 8) / 10, C1(8, 8) / 10, C1(0, 8) / 10);
#endif
                break;
#if defined(F3DEX_GBI) || defined(F3DLP_GBI)
            case (uint8_t)G_TRI2:
                gfx_sp_tri1(C0(16, 8) / 2, C0(8, 8) / 2, C0(0, 8) / 2);
                gfx_sp_tri1(C1(16, 8) / 2, C1(8, 8) / 2, C1(0, 8) / 2);
                break;
#endif
            case (uint8_t)G_SETOTHERMODE_L:
#ifdef F3DEX_GBI_2
                gfx_sp_set_other_mode(31 - C0(8, 8) - C0(0, 8), C0(0, 8) + 1, cmd->words.w1);
#else
                gfx_sp_set_other_mode(C0(8, 8), C0(0, 8), cmd->words.w1);
#endif
                break;
            case (uint8_t)G_SETOTHERMODE_H:
#ifdef F3DEX_GBI_2
                gfx_sp_set_other_mode(63 - C0(8, 8) - C0(0, 8), C0(0, 8) + 1, (uint64_t) cmd->words.w1 << 32);
#else
                gfx_sp_set_other_mode(C0(8, 8) + 32, C0(0, 8), (uint64_t) cmd->words.w1 << 32);
#endif
                break;
            
            // RDP Commands:
            case G_SETTIMG:
                gfx_dp_set_texture_image(C0(21, 3), C0(19, 2), C0(0, 10), seg_addr(cmd->words.w1));
                break;
            case G_LOADBLOCK:
                gfx_dp_load_block(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
                break;
            case G_LOADTILE:
                gfx_dp_load_tile(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
                break;
            case G_SETTILE:
                gfx_dp_set_tile(C0(21, 3), C0(19, 2), C0(9, 9), C0(0, 9), C1(24, 3), C1(20, 4), C1(18, 2), C1(14, 4), C1(10, 4), C1(8, 2), C1(4, 4), C1(0, 4));
                break;
            case G_SETTILESIZE:
                gfx_dp_set_tile_size(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
                break;
            case G_LOADTLUT:
                gfx_dp_load_tlut(C1(24, 3), C1(14, 10));
                break;
            case G_SETENVCOLOR:
                gfx_dp_set_env_color(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
                break;
            case G_SETPRIMCOLOR:
                gfx_dp_set_prim_color(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
                break;
            case G_SETFOGCOLOR:
                gfx_dp_set_fog_color(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
                break;
            case G_SETFILLCOLOR:
                gfx_dp_set_fill_color(cmd->words.w1);
                break;
            case G_SETBLENDCOLOR:
                gfx_dp_set_blend_color(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
                break;
            case G_SETCOMBINE:
#ifdef TARGET_PS2
                ps2_fold_combine(cmd);
#endif
                gfx_dp_set_combine_mode(
                    color_comb(C0(20, 4), C1(28, 4), C0(15, 5), C1(15, 3)),
                    color_comb(C0(12, 3), C1(12, 3), C0(9, 3), C1(9, 3)));
                    /*color_comb(C0(5, 4), C1(24, 4), C0(0, 5), C1(6, 3)),
                    color_comb(C1(21, 3), C1(3, 3), C1(18, 3), C1(0, 3)));*/
                break;
            // G_SETPRIMCOLOR, G_CCMUX_PRIMITIVE, G_ACMUX_PRIMITIVE, is used by Goddard
            // G_CCMUX_TEXEL1, LOD_FRACTION is used in Bowser room 1
            case G_TEXRECT:
            case G_TEXRECTFLIP:
            {
                int32_t lrx, lry, tile, ulx, uly;
                uint32_t uls, ult, dsdx, dtdy;
#ifdef F3DEX_GBI_2E
                lrx = (int32_t)(C0(0, 24) << 8) >> 8;
                lry = (int32_t)(C1(0, 24) << 8) >> 8;
                ++cmd;
                ulx = (int32_t)(C0(0, 24) << 8) >> 8;
                uly = (int32_t)(C1(0, 24) << 8) >> 8;
                ++cmd;
                uls = C0(16, 16);
                ult = C0(0, 16);
                dsdx = C1(16, 16);
                dtdy = C1(0, 16);
#else
                lrx = C0(12, 12);
                lry = C0(0, 12);
                tile = C1(24, 3);
                ulx = C1(12, 12);
                uly = C1(0, 12);
                ++cmd;
                uls = C1(16, 16);
                ult = C1(0, 16);
                ++cmd;
                dsdx = C1(16, 16);
                dtdy = C1(0, 16);
#endif
                gfx_dp_texture_rectangle(ulx, uly, lrx, lry, tile, uls, ult, dsdx, dtdy, opcode == G_TEXRECTFLIP);
                break;
            }
            case G_FILLRECT:
#ifdef F3DEX_GBI_2E
            {
                int32_t lrx, lry, ulx, uly;
                lrx = (int32_t)(C0(0, 24) << 8) >> 8;
                lry = (int32_t)(C1(0, 24) << 8) >> 8;
                ++cmd;
                ulx = (int32_t)(C0(0, 24) << 8) >> 8;
                uly = (int32_t)(C1(0, 24) << 8) >> 8;
                gfx_dp_fill_rectangle(ulx, uly, lrx, lry);
                break;
            }
#else
                gfx_dp_fill_rectangle(C1(12, 12), C1(0, 12), C0(12, 12), C0(0, 12));
                break;
#endif
            case G_SETSCISSOR:
                gfx_dp_set_scissor(C1(24, 2), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
                break;
            case G_SETZIMG:
                gfx_dp_set_z_image(seg_addr(cmd->words.w1));
                break;
            case G_SETCIMG:
                gfx_dp_set_color_image(C0(21, 3), C0(19, 2), C0(0, 11), seg_addr(cmd->words.w1));
                break;
            default:
                /* [port] PS2: every opcode the DL builder emits must be mapped;
                 * an unknown one is a real gap, so say so (rate limited) instead
                 * of silently skipping 8 bytes and desyncing the stream. */
                {
                    static unsigned int unknown_count;
                    static unsigned int unknown_seen[256];
                    if (unknown_count < 24 || (unknown_count & 0x3FF) == 0) {
                        printf("[dl] unknown opcode %02X count=%u w0=%08x w1=%08x\n",
                               (unsigned) opcode, unknown_count + 1,
                               (unsigned) cmd->words.w0, (unsigned) cmd->words.w1);
                    }
                    if (unknown_seen[opcode]++ == 0) {
                        printf("[dl] first sighting of opcode %02X at %p\n", (unsigned) opcode, (void *) cmd);
                    }
                    unknown_count++;
                    if (opcode == 0 && cmd->words.w0 == 0 && cmd->words.w1 == 0) {
                        return;
                    }
                }
                break;
        }
        ++cmd;
    }
}

static void gfx_sp_reset() {
    rsp.modelview_matrix_stack_size = 1;
    rsp.current_num_lights = 2;
    rsp.lights_changed = true;
#ifdef TARGET_PS2
    /* [port] PS2: the modelview stack was never identity-initialised, so
     * anything drawn before the game issues its first gSPMatrix was
     * transformed by an all-zero matrix (measured: MP = 0 for the first few
     * batches of the process). The game does load one before drawing, so this
     * is latent, but the buffer is uninitialised memory and must not be read
     * that way. */
    memset(rsp.modelview_matrix_stack[0], 0, sizeof(rsp.modelview_matrix_stack[0]));
    rsp.modelview_matrix_stack[0][0][0] = 1.0f;
    rsp.modelview_matrix_stack[0][1][1] = 1.0f;
    rsp.modelview_matrix_stack[0][2][2] = 1.0f;
    rsp.modelview_matrix_stack[0][3][3] = 1.0f;
#endif
}

void gfx_get_dimensions(uint32_t *width, uint32_t *height) {
    gfx_wapi->get_dimensions(width, height);
}

void gfx_init(struct GfxWindowManagerAPI *wapi, struct GfxRenderingAPI *rapi, const char *game_name, bool start_in_fullscreen) {
    gfx_wapi = wapi;
    gfx_rapi = rapi;
    gfx_wapi->init(game_name, start_in_fullscreen);
    gfx_rapi->init();
    
    // Used in the 120 star TAS
    static uint32_t precomp_shaders[] = {
        0x01200200,
        0x00000045,
        0x00000200,
        0x01200a00,
        0x00000a00,
        0x01a00045,
        0x00000551,
        0x01045045,
        0x05a00a00,
        0x01200045,
        0x05045045,
        0x01045a00,
        0x01a00a00,
        0x0000038d,
        0x01081081,
        0x0120038d,
        0x03200045,
        0x03200a00,
        0x01a00a6f,
        0x01141045,
        0x07a00a00,
        0x05200200,
        0x03200200,
        0x09200200,
        0x0920038d,
        0x09200045
    };
    for (size_t i = 0; i < sizeof(precomp_shaders) / sizeof(uint32_t); i++) {
        gfx_lookup_or_create_shader_program(precomp_shaders[i]);
    }
}

struct GfxRenderingAPI *gfx_get_current_rendering_api(void) {
    return gfx_rapi;
}

void gfx_start_frame(void) {
    gfx_wapi->handle_events();
    gfx_wapi->get_dimensions(&gfx_current_dimensions.width, &gfx_current_dimensions.height);
    if (gfx_current_dimensions.height == 0) {
        // Avoid division by zero
        gfx_current_dimensions.height = 1;
    }
    gfx_current_dimensions.aspect_ratio = (float)gfx_current_dimensions.width / (float)gfx_current_dimensions.height;
}

void gfx_run(Gfx *commands) {
#ifdef TARGET_PS2
    if (s_pending_tex_cache_clear) {
        s_pending_tex_cache_clear = 0;
        gfx_texture_cache_clear_now();
    }
#endif
    gfx_sp_reset();
    
    //puts("New frame");
    
    if (!gfx_wapi->start_frame()) {
        dropped_frame = true;
        return;
    }
    dropped_frame = false;
    
    double t0 = gfx_wapi->get_time();
    gfx_rapi->start_frame();
    gfx_run_dl(commands);
    gfx_flush();
    double t1 = gfx_wapi->get_time();
    //printf("Process %f %f\n", t1, t1 - t0);
    gfx_rapi->end_frame();
    gfx_wapi->swap_buffers_begin();
}

void gfx_end_frame(void) {
    if (!dropped_frame) {
        gfx_rapi->finish_render();
        gfx_wapi->swap_buffers_end();
    }
}
