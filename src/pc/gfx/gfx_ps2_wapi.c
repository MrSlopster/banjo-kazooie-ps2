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
static volatile int s_vsync_ready = 0;
static volatile int s_pending_dispfb = -1;
static volatile int s_vi_black = 0;
static volatile int s_vi_black_applied = 0;
static int s_dispfb_w = 0;
static int s_dispfb_psm = 0;

void ps2_vi_set_black(int black) {
    s_vi_black = black ? 1 : 0;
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
