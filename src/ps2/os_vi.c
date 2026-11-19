/* PS2 shim: VI (video interface) over gsKit + event routing.
 *
 * Phase 1: osViSwapBuffer presents a solid-color frame (real framebuffer
 * content comes from the GBI renderer in Phase 2). A retrace thread paces the
 * game: every frame it posts the osViSetEvent message and services the
 * osSetEventMesg table (VI event fires here; SI fires from the pad shim in
 * Task 9; SP/DP fire from the task shim in Task 10).
 */
#ifdef TARGET_PS2
#include <kernel.h>
#include <delaythread.h> /* DelayThread (per cq ku_6807cada: moved out of kernel.h) */
#include <stdio.h>
#include <gsKit.h>
#include <dmaKit.h>
#include "os_shim_layout.h"

static GSGLOBAL *gs_global = 0;
static int g_swap_count = 0;
/* pending/current buffer pointers (REVIEW.md B3: the game detects flips by
 * comparing osViGetCurrentFramebuffer vs GetNext — track the real pointers,
 * promote pending->current on retrace) */
static void *g_vi_pending_fb;
static void *g_vi_current_fb;
static int retrace_count = 0;

/* retrace pacing */
static char g_retrace_thread_obj[256];
static unsigned char g_retrace_stack[16 * 1024] __attribute__((aligned(16)));

#define SHIM_NUM_EVENTS 23
static struct {
    struct OSMesgQueue_s *queue;
    OSMesg msg;
} g_event_table[SHIM_NUM_EVENTS]; /* indexed by OSEvent (OS_EVENT_* 0..22) */

/* osViSetEvent registration */
static struct OSMesgQueue_s *g_vi_event_queue = 0;
static OSMesg g_vi_event_msg = 0;
static int g_vi_event_retrace_count = 1;

void ps2_gfx_init(void) {
    gs_global = gsKit_init_global();
    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
                D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    gs_global->Mode = GS_MODE_NTSC;
    gs_global->Width = 320;
    gs_global->Height = 240;
    gs_global->Interlace = GS_INTERLACED;
    gs_global->Field = GS_FIELD;
    gs_global->ZBuffering = GS_SETTING_OFF;
    gs_global->DoubleBuffering = GS_SETTING_ON;
    gs_global->PrimAAEnable = GS_SETTING_OFF;
    gs_global->PSM = GS_PSM_CT16S;

    gsKit_init_screen(gs_global);
    gsKit_mode_switch(gs_global, GS_PERSISTENT);
    gsKit_clear(gs_global, GS_SETREG_RGBAQ(0x20, 0x20, 0x60, 0x80, 0x00));
    gsKit_queue_exec(gs_global);
    gsKit_queue_reset(gs_global->Os_Queue);
    printf("ps2vi: gsKit screen initialized (%dx%d)\n", gs_global->Width, gs_global->Height);
}

void ps2_gfx_present(unsigned int rgba) {
    if (!gs_global) return;
    gsKit_mode_switch(gs_global, GS_PERSISTENT);
    gsKit_clear(gs_global, GS_SETREG_RGBAQ((rgba >> 0) & 0xFF, (rgba >> 8) & 0xFF,
                                           (rgba >> 16) & 0xFF, (rgba >> 24) & 0xFF, 0x00));
    gsKit_queue_exec(gs_global);
    gsKit_queue_reset(gs_global->Os_Queue);
}

/* ---- retrace thread: one "VI interrupt" per 60 Hz frame ---- */
extern void osSetThreadPri_shim(void *t, int pri); /* unused for now */

static void retrace_entry(void *arg) {
    (void) arg;
    extern unsigned int ps2_memset_blackbox(unsigned int slot);
    extern int g_blackbox_printed;
    int frames = 0;
    for (;;) {
        /* 60 Hz NTSC frame */
        DelayThread(16667);
        retrace_count++;
        if (g_vi_pending_fb != NULL && g_vi_pending_fb != g_vi_current_fb) {
            g_vi_current_fb = g_vi_pending_fb; /* retrace promotes pending -> current */
        }
        if (g_vi_event_queue) {
            osSendMesg(g_vi_event_queue, g_vi_event_msg, OS_MESG_NOBLOCK);
        }
        if (g_event_table[7 /* OS_EVENT_VI */].queue) {
            osSendMesg(g_event_table[7].queue, g_event_table[7].msg, OS_MESG_NOBLOCK);
        }
        {   /* [port] PS2: deliver deferred task-completion events (os_sp.c),
             * one message per completed task */
            extern int ps2_sp_take_pending_sp(void);
            extern int ps2_sp_take_pending_dp(void);
            while (ps2_sp_take_pending_sp()) ps2_fire_event(4);
            while (ps2_sp_take_pending_dp()) ps2_fire_event(9);
        }
        if (retrace_count % 60 == 1) {
            printf("[retrace] frame %d (vi_ev=%p ev7=%p)\n", retrace_count,
                   (void *) g_vi_event_queue, (void *) g_event_table[7].queue);
        }
#ifdef TARGET_PS2
        {   /* [triage] thread-state + queue dump every 120 frames */
            extern void ps2_dump_threads(void);
            extern void ps2_dump_queues(void);
            if (retrace_count % 120 == 0) { ps2_dump_threads(); ps2_dump_queues(); }
        }
        {   /* [triage] pixels plan Task 2: report a captured TLB fault from
             * user context (the stub only snapshots registers) */
            extern void ps2_fault_report_if_any(void);
            ps2_fault_report_if_any();
        }
        {   /* [triage] pixels Task 4: rarezip workspace change-watch.
             * gGlobalHuffTable (0x4000) is rarezip's only scratch; if its
             * first words change OUTSIDE an inflate window, something
             * overruns into it. */
            extern volatile unsigned long long ps2_huff_sig_last;
            extern volatile unsigned long long ps2_huff_sig_t;
            volatile unsigned long long *ws = (volatile unsigned long long *) 0x807180ULL;
            unsigned long long sig = ws[0] ^ ws[1] ^ ws[2] ^ ws[3] ^ ws[0x7FF];
            if (sig != ps2_huff_sig_last) {
                printf("[huff] workspace changed at t=%.2f retrace=%d (sig %llx -> %llx)\n",
                       retrace_count / 60.0, retrace_count, ps2_huff_sig_last, sig);
                ps2_huff_sig_last = sig;
            }
            ps2_huff_sig_t = sig;
        }
#endif
        /* [triage] print memset blackbox once when an out-of-range clear is recorded */
        if (ps2_memset_blackbox(3) == 0xDEADBE01) {
            if (g_blackbox_printed <= 2) {
                g_blackbox_printed++;
                printf("MEMSET BLACKBOX: s=%p n=%u caller=%p\n",
                       (void *) ps2_memset_blackbox(0), ps2_memset_blackbox(1),
                       (void *) ps2_memset_blackbox(2));
            }
        }
        if (++frames >= 60) frames = 0;
    }
}

/* ---- os* API (signatures per lib/ultralib/include/PR/os_vi.h) ---- */

void osCreateViManager(int pri) {
    (void) pri; /* the game creates its own VI thread (vimgr.c); we only
                   provide the retrace source */
    osCreateThread(g_retrace_thread_obj, 100, retrace_entry, NULL,
                   g_retrace_stack + sizeof(g_retrace_stack), 130 /* above OS_PRIORITY_VIMGR */);
    osStartThread(g_retrace_thread_obj);
}

void osViSetMode(void *modep) { (void) modep; /* NTSC gsKit mode already set */ }
void osViBlack(unsigned char onoff) { (void) onoff; }
void osViSetSpecialFeatures(unsigned int func) { (void) func; }

/* pending/current buffer pointers (REVIEW.md B3: the game detects flips by
 * comparing osViGetCurrentFramebuffer vs GetNext — track the real pointers,
 * promote pending->current on retrace) */

void osViSwapBuffer(void *buf) {
    g_vi_pending_fb = buf; /* frame content comes from the renderer in Phase 2 */
    g_swap_count++;
    if (g_swap_count == 1) {
        printf("ps2vi: first osViSwapBuffer (%p), presenting solid frames\n", buf);
    }
    /* alternate two tints so liveness is visible before the renderer lands */
    ps2_gfx_present((g_swap_count & 1) ? 0x30203CFF : 0x2C2040FF);
}

void osViSetEvent(void *mq, OSMesg msg, unsigned int retraceCount) {
    g_vi_event_queue = (struct OSMesgQueue_s *) mq;
    g_vi_event_msg = msg;
    g_vi_event_retrace_count = retraceCount ? (int) retraceCount : 1;
}

void *osViGetCurrentFramebuffer(void) {
    if (g_vi_current_fb == NULL) {
        /* nothing swapped yet: report buffer 0 like the game expects */
        extern unsigned short gFramebuffers[2][292 * 216];
        return (void *) gFramebuffers[0];
    }
    return g_vi_current_fb;
}

void *osViGetNextFramebuffer(void) {
    if (g_vi_pending_fb == NULL) {
        extern unsigned short gFramebuffers[2][292 * 216];
        return (void *) gFramebuffers[1];
    }
    return g_vi_pending_fb;
}

/* ---- osSetEventMesg (os_message.h: void osSetEventMesg(OSEvent, OSMesgQueue*, OSMesg)) ---- */
void osSetEventMesg(int event, void *mq, OSMesg msg) {
    if (event < 0 || event >= SHIM_NUM_EVENTS) {
        printf("ps2vi: unknown event %d\n", event);
        return;
    }
    printf("[shim] SetEventMesg event=%d mq=%p msg=%d\n", event, mq, (int) (long) msg);
    g_event_table[event].queue = (struct OSMesgQueue_s *) mq;
    g_event_table[event].msg = msg;
}

/* fire an event from other shims (Task 9 pads, Task 10 tasks) */
void ps2_fire_event(int event) {
    /* [port] PS2: OS_MESG_BLOCK — the retrace thread (highest priority)
     * delivers SP/DP reliably; thread5 drains its queue every loop, so the
     * block is short backpressure, never a drop (REVIEW round-2). */
    if (event >= 0 && event < SHIM_NUM_EVENTS && g_event_table[event].queue) {
        osSendMesg(g_event_table[event].queue, g_event_table[event].msg, OS_MESG_BLOCK);
    }
}
#endif
