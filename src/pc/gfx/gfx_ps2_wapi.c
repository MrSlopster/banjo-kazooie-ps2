#ifdef TARGET_PS2

#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <malloc.h>

#include <kernel.h>
#include <gsKit.h>
#include <dmaKit.h>

#include "gfx_window_manager_api.h"
#include "gfx_screen_config.h"
#include "gfx_ps2.h"

struct VidMode {
    const char *name;
    s16 mode;
    s16 interlace;
    s16 field;
    int max_width;
    int max_height;
    int width;
    int height;
    int vck;
    int x_off;
    int y_off;
};

static const struct VidMode vid_modes[] = {
    // NTSC
    { "480i", GS_MODE_NTSC,      GS_INTERLACED,    GS_FIELD,  640,  448,  640,  448, 4, 0, 0 },
    { "480p", GS_MODE_DTV_480P,  GS_NONINTERLACED, GS_FRAME,  640,  448,  640,  448, 2, 0, 0 },
    // PAL
    { "576i", GS_MODE_PAL,       GS_INTERLACED,    GS_FIELD,  640,  512,  640,  512, 4, 0, 0 },
    { "576p", GS_MODE_DTV_576P,  GS_NONINTERLACED, GS_FRAME,  640,  512,  640,  512, 2, 0, 0 },
    // HDTV
    { "720p", GS_MODE_DTV_720P,  GS_NONINTERLACED, GS_FRAME, 1280,  720, 1280,  698, 1, 0, 0 },
    {"1080i", GS_MODE_DTV_1080I, GS_INTERLACED,    GS_FIELD, 1920, 1080, 1920, 1080, 1, 0, 0 },
};

GSGLOBAL *gs_global;

static int vsync_sema_id = -1;
static int s_gfx_sema_id = -1;
static volatile int s_vsync_ready = 0;
static volatile int s_pending_dispfb = -1;
static volatile int s_vi_black = 0;
static volatile int s_vi_black_applied = 0;
static int s_dispfb_w = 0;
static int s_dispfb_psm = 0;

void ps2_vi_set_black(int black) {
    s_vi_black = black ? 1 : 0;
}

void ps2_gfx_lock(void) {
    if (s_gfx_sema_id >= 0) {
        WaitSema(s_gfx_sema_id);
    }
}

void ps2_gfx_unlock(void) {
    if (s_gfx_sema_id >= 0) {
        SignalSema(s_gfx_sema_id);
    }
}

/* Clean GS Local-to-Host strip readback via VIF1 D1 DMA.
 * Avoids ps2sdk's ps2_screenshot() whose u128 store to VIF1_FIFO gets split by
 * GCC 15 into two 64-bit `sd` instructions, stalling VIF1 on real PS2 hardware.
 * Returns 1 on success, 0 on timeout. */
static int ps2_gs_read_strip(void *dst, unsigned int vram_sbp,
                             unsigned int x, unsigned int y,
                             unsigned int w, unsigned int h,
                             unsigned int psm) {
    static u32 s_l2h_setup[28] __attribute__((aligned(64)));
    volatile u32 *d1_chcr   = (volatile u32 *)0x10009000u;
    volatile u32 *d1_madr   = (volatile u32 *)0x10009010u;
    volatile u32 *d1_qwc    = (volatile u32 *)0x10009020u;
    volatile u32 *vif1_stat = (volatile u32 *)0x10003C00u;
    volatile u64 *gs_csr    = (volatile u64 *)0x12001000u;
    volatile u64 *gs_busdir = (volatile u64 *)0x12001040u;
    u64 *p64 = (u64 *)(s_l2h_setup + 4);
    u64 prev_imr;
    u32 qwc, prev_chcr, spins;
    int ok = 1, step = 0;

    qwc = (w * h * 2u) / 16u; /* GS_PSM_CT16 = 2 bytes/pixel */

    s_l2h_setup[0] = 0x00000000u; /* VIF1_NOP */
    s_l2h_setup[1] = 0x00000000u; /* VIF1_NOP (PATH3 already idle under ps2_gfx_lock) */
    s_l2h_setup[2] = 0x13000000u; /* VIF1_FLUSHA */
    s_l2h_setup[3] = 0x50000006u; /* VIF1_DIRECT(6) */

    p64[0]  = 5ULL | (1ULL << 15) | (1ULL << 60); /* GIFTAG: NLOOP=5, EOP=1, PACKED, NREG=1 */
    p64[1]  = 0x0EULL;                            /* A+D */
    p64[2]  = (u64)vram_sbp | ((u64)(w / 64u) << 16) | ((u64)psm << 24) | ((u64)psm << 56);
    p64[3]  = 0x50ULL; /* BITBLTBUF */
    p64[4]  = (u64)x | ((u64)y << 16);
    p64[5]  = 0x51ULL; /* TRXPOS */
    p64[6]  = (u64)w | ((u64)h << 32);
    p64[7]  = 0x52ULL; /* TRXREG */
    p64[8]  = 0ULL;
    p64[9]  = 0x61ULL; /* FINISH */
    p64[10] = 1ULL;
    p64[11] = 0x53ULL; /* TRXDIR = 1 (Local -> Host) */

    SyncDCache(s_l2h_setup, (u8 *)s_l2h_setup + sizeof(s_l2h_setup) - 1);

    if (*d1_chcr & 0x0100u) {
        return 0;
    }

    prev_imr  = GsGetIMR();
    GsPutIMR(prev_imr | 0x0200ULL);
    prev_chcr = *d1_chcr;
    *gs_csr   = 2ULL; /* clear FINISH */

    *d1_qwc  = 7u;
    *d1_madr = (u32)((uintptr_t)s_l2h_setup & 0x0FFFFFFFu);
    __asm__ __volatile__("sync.l");
    *d1_chcr = 0x101u; /* DIR=1 (from memory), Normal, STR=1 */
    __asm__ __volatile__("sync.l");

    for (spins = 0; (*d1_chcr & 0x0100u) && spins < 1000000u; spins++) {}
    if (*d1_chcr & 0x0100u) { ok = 0; step = 1; goto cleanup; }

    for (spins = 0; ((*gs_csr & 2ULL) == 0ULL) && spins < 1000000u; spins++) {}
    if ((*gs_csr & 2ULL) == 0ULL) { ok = 0; step = 2; goto cleanup; }

    for (spins = 0; (*vif1_stat & 0x1F000000u) && spins < 1000000u; spins++) {}
    if (*vif1_stat & 0x1F000000u) { ok = 0; step = 3; goto cleanup; }

    *vif1_stat = (1u << 23); /* FDR = 1 (VIF1 FIFO reverse) */
    *gs_busdir = 1ULL;       /* Local -> Host */
    __asm__ __volatile__("sync.l");

    *d1_qwc  = qwc;
    *d1_madr = (u32)((uintptr_t)dst & 0x0FFFFFFFu);
    __asm__ __volatile__("sync.l");
    *d1_chcr = 0x100u; /* DIR=0 (to memory), Normal, STR=1 */
    __asm__ __volatile__("sync.l");

    for (spins = 0; (*d1_chcr & 0x0100u) && spins < 2000000u; spins++) {}
    if (*d1_chcr & 0x0100u) { ok = 0; step = 4; }

cleanup:
    *d1_chcr = prev_chcr & ~0x0100u;
    __asm__ __volatile__("sync.l");
    *vif1_stat = 0u;
    *gs_busdir = 0ULL;
    __asm__ __volatile__("sync.l");
    GsPutIMR(prev_imr);

    if (!ok) {
        printf("[fbcap] timeout step=%d y=%u d1=%08x vif1=%08x csr=%08x\n",
               step, y, (unsigned)*d1_chcr, (unsigned)*vif1_stat, (unsigned)(*gs_csr & 0xFFFFFFFFu));
    }
    return ok;
}

/* Read the current GS draw buffer (ScreenBuffer[ActiveBuffer & 1]) from VRAM
 * via Local-to-Host DMA, downsample to dst_w x dst_h, and write N64 big-endian
 * RGBA5551 (alpha=1) pixels so model_copyFramebufferToTextures() populates the
 * jigsaw transition pieces with the real rendered frame.
 * Returns 1 on success, 0 on failure. */
int ps2_capture_framebuffer_n64(u16 *dst, int dst_w, int dst_h) {
    static u16 s_fb_strip[640 * 16] __attribute__((aligned(64)));
    u16 sx_lut[320];
    int fb_w, fb_h, dy, dx, sy0;
    unsigned int vram_sbp;
    int ok = 1;

    if (!gs_global || !dst || dst_w <= 0 || dst_h <= 0 || dst_w > 320) {
        return 0;
    }

    fb_w = gs_global->Width;
    fb_h = gs_global->Height;
    if (fb_w <= 0 || fb_h <= 0 || fb_w > 640 || gs_global->PSM != GS_PSM_CT16) {
        return 0;
    }

    for (dx = 0; dx < dst_w; dx++) {
        sx_lut[dx] = (u16)((dx * fb_w) / dst_w);
    }

    ps2_gfx_lock();
    dmaKit_wait(DMA_CHANNEL_VIF1, 0);
    dmaKit_wait(DMA_CHANNEL_GIF, 0);

    /* Ensure no dirty cache lines remain in s_fb_strip before DMA writes.
     * Note: ps2sdk SyncDCache/InvalidDCache are inclusive of the cache line
     * containing `end`, so pass `end - 1` to avoid touching adjacent .bss. */
    SyncDCache(s_fb_strip, (u8 *)s_fb_strip + sizeof(s_fb_strip) - 1);

    vram_sbp = (unsigned int)(gs_global->ScreenBuffer[gs_global->ActiveBuffer & 1] / 256);

    dy = 0;
    for (sy0 = 0; sy0 < fb_h && dy < dst_h; sy0 += 16) {
        int sh = (fb_h - sy0 < 16) ? (fb_h - sy0) : 16;
        if (!ps2_gs_read_strip(s_fb_strip, vram_sbp, 0, (unsigned int)sy0,
                               (unsigned int)fb_w, (unsigned int)sh, (unsigned int)gs_global->PSM)) {
            ok = 0;
            break;
        }
        /* Invalidate D-cache (not just writeback) so CPU reads fresh DMA pixels. */
        InvalidDCache(s_fb_strip, (u8 *)s_fb_strip + (size_t)fb_w * (size_t)sh * 2 - 1);

        while (dy < dst_h) {
            int sy = (dy * fb_h) / dst_h;
            const u16 *src_row;
            u16 *dst_row;
            if (sy >= sy0 + sh) {
                break;
            }
            src_row = &s_fb_strip[(sy - sy0) * fb_w];
            dst_row = &dst[dy * dst_w];
            for (dx = 0; dx < dst_w; dx++) {
                u16 p = src_row[sx_lut[dx]];
                u16 r = p & 0x1Fu;
                u16 g = (p >> 5) & 0x1Fu;
                u16 b = (p >> 10) & 0x1Fu;
                u16 n64 = (u16)((r << 11) | (g << 6) | (b << 1) | 1u);
                dst_row[dx] = (u16)((n64 >> 8) | (n64 << 8));
            }
            dy++;
        }
    }

    /* Explicitly deactivate GS transfer mode (TRXDIR=3), flush texture cache,
     * and trigger a fresh GS_FINISH so GS_CSR.FINISH=1 (required by
     * gsKit_finish() on the next gsKit_queue_exec() call). Only submit if D1
     * is quiescent so we never reprogram an active DMA channel after a timeout. */
    if ((*(volatile u32 *)0x10009000u & 0x0100u) == 0u) {
        static u32 s_l2h_done[20] __attribute__((aligned(64))); /* 5 QWs = 80 bytes */
        volatile u32 *d1_chcr = (volatile u32 *)0x10009000u;
        volatile u64 *gs_csr  = (volatile u64 *)0x12001000u;
        u64 *p64 = (u64 *)(s_l2h_done + 4);
        u64 prev_imr;
        u32 spins;

        s_l2h_done[0] = 0x00000000u; /* VIF1_NOP */
        s_l2h_done[1] = 0x00000000u; /* VIF1_NOP */
        s_l2h_done[2] = 0x13000000u; /* VIF1_FLUSHA */
        s_l2h_done[3] = 0x50000004u; /* VIF1_DIRECT(4) */
        p64[0] = 3ULL | (1ULL << 15) | (1ULL << 60); /* GIFTAG: NLOOP=3, EOP=1, A+D */
        p64[1] = 0x0EULL;
        p64[2] = 3ULL;    /* TRXDIR = 3 (deactivated) */
        p64[3] = 0x53ULL; /* GS_TRXDIR */
        p64[4] = 0ULL;
        p64[5] = 0x3FULL; /* GS_TEXFLUSH */
        p64[6] = 0ULL;
        p64[7] = 0x61ULL; /* GS_FINISH -> leaves GS_CSR.FINISH=1 for gsKit_finish() */
        SyncDCache(s_l2h_done, (u8 *)s_l2h_done + sizeof(s_l2h_done) - 1);

        prev_imr = GsGetIMR();
        GsPutIMR(prev_imr | 0x0200ULL);
        *gs_csr = 2ULL; /* clear stale FINISH so the wait below confirms execution */

        *(volatile u32 *)0x10009020u = 5u;
        *(volatile u32 *)0x10009010u = (u32)((uintptr_t)s_l2h_done & 0x0FFFFFFFu);
        __asm__ __volatile__("sync.l");
        *d1_chcr = 0x101u;
        __asm__ __volatile__("sync.l");

        for (spins = 0; (*d1_chcr & 0x0100u) && spins < 1000000u; spins++) {}
        if (*d1_chcr & 0x0100u) {
            ok = 0;
        } else {
            for (spins = 0; ((*gs_csr & 2ULL) == 0ULL) && spins < 1000000u; spins++) {}
            if ((*gs_csr & 2ULL) == 0ULL) {
                ok = 0;
            }
        }
        GsPutIMR(prev_imr);
    } else {
        ok = 0;
    }

    ps2_gfx_unlock();
    return ok && (dy == dst_h);
}

static const struct VidMode *vid_mode;

/* Hardware GS VSync wait exported for os_vi.c's 60Hz retrace thread.
 * Returns 1 if waited on hardware VSync, 0 if GS is not initialized yet. */
int ps2_vsync_wait(void)
{
    if (!s_vsync_ready || vsync_sema_id < 0) {
        return 0;
    }
    WaitSema(vsync_sema_id);
    return 1;
}

/* Queue DISPFB2 flip for the next hardware GS VBlank ISR (tear-free on CRT,
 * zero CPU stall inside osSpTaskStartGo). */
static void gsKit_flip(GSGLOBAL *gsGlobal)
{
   if (!gsGlobal->FirstFrame)
   {
      if (gsGlobal->DoubleBuffering == GS_SETTING_ON)
      {
         s_pending_dispfb = (int)(gsGlobal->ScreenBuffer[gsGlobal->ActiveBuffer & 1] / 8192);
         gsGlobal->ActiveBuffer ^= 1;
      }

   }

   gsKit_setactive(gsGlobal);
}

/* PRIVATE METHODS */
static int vsync_handler(int cause)
{
   (void)cause;
   if (s_pending_dispfb >= 0) {
       GS_SET_DISPFB2(s_pending_dispfb, s_dispfb_w, s_dispfb_psm, 0, 0);
       s_pending_dispfb = -1;
   }
   if (s_vi_black != s_vi_black_applied) {
       s_vi_black_applied = s_vi_black;
       if (s_vi_black) {
           GS_SET_PMODE(0, 0, 1, 1, 0, 0);   /* EN1=0, EN2=0: blank CRTC to black */
       } else {
           GS_SET_PMODE(0, 1, 1, 1, 0, 255); /* EN2=1: normal display */
       }
   }
   if (vsync_sema_id >= 0) {
       iSignalSema(vsync_sema_id);
   }
   ExitHandler();
   return 0;
}

static void prepare_sema(void) {
    ee_sema_t sema;
    sema.init_count = 0;
    sema.max_count = 2;
    sema.option = 0;
    vsync_sema_id = CreateSema(&sema);

    sema.init_count = 1;
    sema.max_count = 1;
    sema.option = 0;
    s_gfx_sema_id = CreateSema(&sema);
}

static void gfx_ps2_init(const char *game_name, bool start_in_fullscreen) {
    gs_global = gsKit_init_global();

    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
                D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);

    dmaKit_chan_init(DMA_CHANNEL_GIF);

#if defined(VERSION_EU)
    vid_mode = &vid_modes[2]; // PAL
#else
    vid_mode = &vid_modes[0]; // NTSC
#endif

    gs_global->Mode = vid_mode->mode;
    gs_global->Width = vid_mode->width;
    gs_global->Height = vid_mode->height;
    gs_global->Interlace = vid_mode->interlace;
    gs_global->Field = vid_mode->field;
    gs_global->ZBuffering = GS_SETTING_ON;
    gs_global->DoubleBuffering = GS_SETTING_ON;
    gs_global->PrimAAEnable = GS_SETTING_OFF;
    gs_global->Dithering = GS_SETTING_ON;
    gs_global->PSM = GS_PSM_CT16; /* 16-bit RGB5551 + dither: 64x64 pages */
    gs_global->PSMZ = GS_PSMZ_16; /* Must match CT16 64x64 page layout (+1.64 MiB VRAM -> 2.36 MiB tex) */

    gsKit_init_screen(gs_global);

    s_dispfb_w = gs_global->Width / 64;
    s_dispfb_psm = gs_global->PSM;
    s_pending_dispfb = -1;
    prepare_sema();
    gsKit_add_vsync_handler(vsync_handler);
    s_vsync_ready = 1;
}

static void gfx_ps2_set_fullscreen_changed_callback(void (*on_fullscreen_changed)(bool is_now_fullscreen)) {

}

static void gfx_ps2_set_fullscreen(bool enable) {

}

static void gfx_ps2_set_keyboard_callbacks(bool (*on_key_down)(int scancode), bool (*on_key_up)(int scancode), void (*on_all_keys_up)(void)) {

}

static void gfx_ps2_main_loop(void (*run_one_game_iter)(void)) {
    run_one_game_iter();
}

static void gfx_ps2_get_dimensions(uint32_t *width, uint32_t *height) {
    *width = gs_global->Width;
    *height = gs_global->Height;
}

static void gfx_ps2_handle_events(void) {

}

static bool gfx_ps2_start_frame(void) {
    return 1;
}

static void gfx_ps2_swap_buffers_begin(void) {
}

static void gfx_ps2_swap_buffers_end(void) {
    /* Banjo-Kazooie's viMgr already paces the game to 30fps via 60Hz VI
     * retraces driven by vsync_handler -> ps2_vsync_wait(). Do NOT block
     * here for 2 VSyncs inside osSpTaskStartGo(), which double-stalled the
     * frame loop and starved M_AUDTASK audio synthesis. */
    gsKit_queue_exec(gs_global);
    gsKit_queue_reset(gs_global->Os_Queue);
    dmaKit_wait(DMA_CHANNEL_GIF, 0);

    gsKit_flip(gs_global);
    gsKit_queue_exec(gs_global);
    gsKit_queue_reset(gs_global->Os_Queue);
}

static double gfx_ps2_get_time(void) {
    return 0.0;
}

struct GfxWindowManagerAPI gfx_ps2_wapi = {
    gfx_ps2_init,
    gfx_ps2_set_keyboard_callbacks,
    gfx_ps2_set_fullscreen_changed_callback,
    gfx_ps2_set_fullscreen,
    gfx_ps2_main_loop,
    gfx_ps2_get_dimensions,
    gfx_ps2_handle_events,
    gfx_ps2_start_frame,
    gfx_ps2_swap_buffers_begin,
    gfx_ps2_swap_buffers_end,
    gfx_ps2_get_time
};

#endif // TARGET_PS2
