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
#include <dmaKit.h>
#include "os_shim_layout.h"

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

/* [port] PS2 (spec Task 8): the vendored gfx_ps2_wapi owns GS setup; this
 * file no longer touches gsKit. Presentation: thread5's gfx dispatch calls
 * gfx_end_frame() which flips via the wapi; osViSwapBuffer only tracks the
 * pending framebuffer for the game's flip-detection reads. */
void ps2_gfx_present(unsigned int rgba) { (void) rgba; /* superseded by the gfx pipeline */ }

/* ---- retrace thread: one "VI interrupt" per 60 Hz frame ---- */
extern void osSetThreadPri_shim(void *t, int pri); /* unused for now */

static void retrace_entry(void *arg) {
    (void) arg;
    extern unsigned int ps2_memset_blackbox(unsigned int slot);
    extern int g_blackbox_printed;
    int frames = 0;
    for (;;) {
        /* Exact 59.94 Hz NTSC hardware GS VSync once GS is initialized;
         * fall back to 16.67ms software delay during early boot. */
        extern int ps2_vsync_wait(void);
        if (!ps2_vsync_wait()) {
            DelayThread(16667);
        }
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
#if PS2_TRACE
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
#endif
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
extern void ps2_vi_set_black(int black);
void osViBlack(unsigned char onoff) { ps2_vi_set_black(onoff); }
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
    /* [port] PS2: presentation is the gfx pipeline's job now (Task 8) */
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
#if PS2_TRACE
    printf("[shim] SetEventMesg event=%d mq=%p msg=%d\n", event, mq, (int) (long) msg);
#endif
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

void ps2_fire_event_noblock(int event) {
    if (event >= 0 && event < SHIM_NUM_EVENTS && g_event_table[event].queue) {
        osSendMesg(g_event_table[event].queue, g_event_table[event].msg, OS_MESG_NOBLOCK);
    }
}
#endif
