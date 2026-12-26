/* PS2 shim: time functions + the osSetTimer event queue.
 *
 * Shim files include ONLY ps2sdk headers (no <ultra64.h> — see os_mesg.c note)
 * and declare os* functions with stdint types (ABI-compatible on the EE).
 *
 * Timer semantics (libultra os_time.h): after `countdown` ticks osSetTimer
 * posts `msg` to `mq`; if `interval` != 0 it re-arms and repeats. osStopTimer
 * cancels. A dedicated thread walks the timer list and posts messages.
 */
#include "os_shim_layout.h"

#ifdef HOST_TEST
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

static unsigned long long host_time_origin_us;
#define LIST_LOCK() ((void) 0)
#define LIST_UNLOCK() ((void) 0)

void os_time_host_init(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    host_time_origin_us = (unsigned long long) ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000;
}

unsigned long long osGetTime(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    unsigned long long us = (unsigned long long) ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000;
    return (us - host_time_origin_us) * 46875ULL / 1000ULL; /* 46.875 MHz ticks */
}

#define TIMER_SLEEP_MS 1
static void timer_sleep(void) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); }

#else /* TARGET_PS2 */
#include <stdio.h>
#include <kernel.h>
#include <timer.h>
#include <delaythread.h>

/* [triage] list mutations are guarded with DIntr/EIntr on the EE */
#define LIST_LOCK()   int _intr = DIntr()
#define LIST_UNLOCK() if (_intr) EIntr()

void os_time_host_init(void) {}

unsigned long long osGetTime(void) {
    /* N64's counter runs at 46.875 MHz; GetTimerSystemTime() returns BUSCLK
     * ticks at 147.456 MHz (ps2sdk ee/kernel/src/timer.c: "BUSCLK units"),
     * so the ratio is 46875/147456 = 15625/49152. */
    return GetTimerSystemTime() * 15625ULL / 49152ULL;
}

#define TIMER_SLEEP_MS 1
static void timer_sleep(void) { DelayThread(TIMER_SLEEP_MS * 1000); }

static char g_timer_thread_obj_shim[256];
static unsigned char g_timer_stack_shim[8 * 1024] __attribute__((aligned(16)));
#endif

unsigned int osGetCount(void) {
    return (unsigned int) (osGetTime() & 0xFFFFFFFFu);
}

/* ---- timer list ---- */
struct timer_shim {
    unsigned long long expire; /* absolute osGetTime tick */
    unsigned long long interval;
    struct OSMesgQueue_s *mq;
    OSMesg msg;
    int active;
    void *key; /* the game's OSTimer* (osStopTimer looks it up) */
};

#define SHIM_MAX_TIMERS 8
static struct timer_shim g_timers[SHIM_MAX_TIMERS];
static int g_timer_thread_started;

static void *timer_thread(void *arg) {
    (void) arg;
    for (;;) {
        timer_sleep();
        unsigned long long now = osGetTime();
        LIST_LOCK();
        for (int i = 0; i < SHIM_MAX_TIMERS; i++) {
            struct timer_shim *t = &g_timers[i];
            if (!t->active || now < t->expire) continue;
            OSMesg m = t->msg;
            if (t->interval) {
                t->expire += t->interval;
                if (t->expire <= now) t->expire = now + t->interval; /* don't stampede */
            } else {
                t->active = 0;
            }
            if (t->mq) {
                if (osSendMesg(t->mq, m, OS_MESG_NOBLOCK) != 0) {
                    /* fail-visible: real libultra would block; we drop rather
                     * than stall the timer thread. */
#ifdef TARGET_PS2
                    printf("ps2time: timer mesg dropped (queue full)\n");
#endif
                }
#ifdef TARGET_PS2
#if PS2_TRACE
            {   /* [triage] timer fire census */
                static int fires;
                if (++fires <= 6 || fires % 1000 == 0)
                    printf("[time] fire #%d slot=%d mq=%p msg=%p\n", fires, i,
                           (void *) t->mq, m);
            }
#endif
#endif
            }
        }
        LIST_UNLOCK();
    }
    return 0;
}

static void ensure_timer_thread(void) {
    if (g_timer_thread_started) return;
    g_timer_thread_started = 1;
#ifdef HOST_TEST
    pthread_t th;
    pthread_create(&th, NULL, timer_thread, NULL);
    pthread_detach(th);
#else
    osCreateThread(g_timer_thread_obj_shim, 99, timer_thread, NULL,
                   g_timer_stack_shim + sizeof(g_timer_stack_shim), 100);
    osStartThread(g_timer_thread_obj_shim);
#endif
}

unsigned long long osSetTimer(void *t, unsigned long long countdown,
                              unsigned long long interval, void *mq, void *msg) {
    (void) t; /* the game's OSTimer* is a key we don't dereference */
    ensure_timer_thread();
    if (countdown == 0) countdown = interval; /* ultralib settimer.c semantics */
    LIST_LOCK();
    for (int i = 0; i < SHIM_MAX_TIMERS; i++) {
        if (!g_timers[i].active) {
            g_timers[i].expire = osGetTime() + countdown;
            g_timers[i].interval = interval;
            g_timers[i].mq = (struct OSMesgQueue_s *) mq;
            g_timers[i].msg = msg;
            g_timers[i].key = t;
            g_timers[i].active = 1;
            LIST_UNLOCK();
            return 0;
        }
    }
    LIST_UNLOCK();
#ifdef TARGET_PS2
    printf("ps2time: out of timer slots\n");
#endif
    return 0;
}

int osStopTimer(void *t) {
    /* cancel every armed timer registered with this OSTimer* key */
    int found = 0;
    LIST_LOCK();
    for (int i = 0; i < SHIM_MAX_TIMERS; i++) {
        if (g_timers[i].active && g_timers[i].key == t) {
            g_timers[i].active = 0;
            found++;
        }
    }
    LIST_UNLOCK();
    return found;
}
