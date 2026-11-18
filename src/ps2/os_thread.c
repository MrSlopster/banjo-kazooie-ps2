/* PS2 shim: OSThread on ps2sdk kernel threads.
 *
 * Side table keyed by the game's OSThread* — we never dereference the game's
 * struct (layout comes from ultralib and we must not include <ultra64.h>).
 * osCreateThread records the request; osStartThread creates + starts the
 * kernel thread with our own stack (the N64 sp is ignored; game threads get
 * a fixed 32 KiB PS2 stack).
 *
 * Priority mapping: N64 higher value = higher priority; PS2 lower value =
 * higher priority. ps2pri = 128 - ospri clamped to [1,127] (app threads are
 * 0..OS_PRIORITY_APPMAX=127 on N64; VI/PIMGR-style priorities 150-254 would
 * clamp to PS2 1 — acceptable: only the game's own threads run here).
 *
 * osStopThread: Phase-1 approximation — SleepThread for the current thread,
 * terminate others (logged). The decomp's scheduler tolerates the simpler
 * model; revisit if triage shows otherwise.
 */
#ifdef TARGET_PS2
#include <kernel.h>
#include <stdio.h>
#include <malloc.h> /* AllocSysMemory, ALLOC_FIRST */

#define SHIM_MAX_THREADS 16
#define SHIM_STACK_SIZE  (32 * 1024)

struct ShimThread {
    void  *os_thread;      /* game's OSThread* key */
    int    tid;            /* PS2 kernel thread id, -1 = not started */
    void (*entry)(void *);
    void  *arg;
    int    pri;            /* PS2 priority */
    int    suspended;      /* osStopThread'd (WakeupThread won't resume) */
};

static struct ShimThread g_threads[SHIM_MAX_THREADS];
static int g_thread_count = 0;

static struct ShimThread *find(void *os_thread) {
    for (int i = 0; i < g_thread_count; i++) {
        if (g_threads[i].os_thread == os_thread) return &g_threads[i];
    }
    return NULL;
}

static void thread_trampoline(unsigned int arg, void *func /* unused */) {
    (void) func;
    struct ShimThread *t = (struct ShimThread *) (unsigned long) arg;
    t->entry(t->arg);
    /* N64 threads loop forever; if entry returns, exit cleanly. */
#ifdef TARGET_PS2
    printf("[tramp] entry returned, exiting tid=%d\n", GetThreadId());
#endif
    /* [port] PS2: ExitDeleteThread left a status-0 zombie that kept getting
     * scheduled at its old priority (starving everything below pri 1).
     * ExitThread sets DORMANT — never scheduled again. Verified 2026-11-19. */
    ExitThread();
    for (;;) SleepThread(); /* unreachable if ExitThread worked */
}

static unsigned char g_stackspace[SHIM_MAX_THREADS][SHIM_STACK_SIZE]
    __attribute__((aligned(16)));
static unsigned long g_main_gp; /* main's $gp, needed by -G0 global access */

__attribute__((constructor)) static void capture_gp(void) {
    __asm__ volatile("move %0, $gp" : "=r"(g_main_gp));
}

void osCreateThread(void *t, int id, void (*entry)(void *), void *arg, void *sp, int pri) {
    (void) sp; /* PS2 kernel gets its own stack */
    struct ShimThread *st = find(t);
    if (!st) {
        if (g_thread_count >= SHIM_MAX_THREADS) {
            printf("ps2shim: out of thread slots\n");
            return;
        }
        st = &g_threads[g_thread_count++];
        st->tid = -1;
    }
    st->os_thread = t;
    st->entry = entry;
    st->arg = arg;
    st->pri = 128 - pri;
    if (st->pri < 1) st->pri = 1;
    if (st->pri > 127) st->pri = 127;
    (void) id; /* debug id, unused */
}

/* [triage] dump all created shim threads' kernel state (deadlock evidence) */
static const char *ths_name(int s) {
    switch (s & 0x1f) {
    case THS_RUN:         return "RUN";
    case THS_READY:       return "READY";
    case THS_WAIT:        return "WAIT";
    case THS_SUSPEND:     return "SUSP";
    case THS_WAITSUSPEND: return "WAITSUSP";
    case THS_DORMANT:     return "DORMANT";
    default:              return "?";
    }
}

extern const char *ps2_sema_tag(int id);

void ps2_dump_threads(void) {
    extern volatile int g_t5_stage;
    for (int i = 0; i < g_thread_count; i++) {
        struct ShimThread *st = &g_threads[i];
        if (st->tid < 0) { printf("[threads] slot %d NOT STARTED (entry=%p)\n", i, st->entry); continue; }
        ee_thread_status_t stt;
        int r = ReferThreadStatus(st->tid, &stt);
        if (r < 0) { printf("[threads] slot %d tid=%d refer err %d\n", i, st->tid, r); continue; }
        const char *tag = ps2_sema_tag((int) stt.waitId);
        printf("[threads] slot %d tid=%d st=0x%x(%s) pri=%d/%d waitType=0x%x waitId=%d (%s) t5stage=%d\n",
               i, st->tid, stt.status, ths_name(stt.status), stt.current_priority, stt.initial_priority,
               stt.waitType, stt.waitId, tag ? tag : "-", g_t5_stage);
    }
}

void osStartThread(void *t) {
    struct ShimThread *st = find(t);
    if (!st) return;
    if (st->tid >= 0) {
        if (st->suspended) {
            /* N64 osStartThread resumes a stopped thread — on the EE that is
             * ResumeThread, NOT WakeupThread (which only clears sleep counts) */
            st->suspended = 0;
            ResumeThread(st->tid);
        } else {
            WakeupThread(st->tid);
        }
        return;
    }
    ee_thread_t p;
    int slot = g_thread_count - 1; /* last created == this one in practice */
    for (int i = 0; i < g_thread_count; i++) {
        if (g_threads[i].os_thread == t) { slot = i; break; }
    }
    p.status = 0;
    p.func = (void *) thread_trampoline;
    p.stack = g_stackspace[slot]; /* ps2sdk takes the BASE; kernel adds stack_size (see ee/kernel/src/thread.c) */
    p.stack_size = SHIM_STACK_SIZE;
    p.gp_reg = (void *) g_main_gp; /* -G0 globals are $gp-relative; new
                                      threads need main's GP */
    p.initial_priority = st->pri;
    p.current_priority = st->pri;
    p.attr = 0;
    p.option = 0;
    st->tid = CreateThread(&p);
    printf("[shim] CreateThread -> %d (pri %d)\n", st->tid, st->pri);
    StartThread(st->tid, (void *) (unsigned long) st);
    printf("[shim] StartThread returned\n");
}

void osStopThread(void *t) {
    if (t == NULL) { SleepThread(); return; }
    struct ShimThread *st = find(t);
    if (st && st->tid >= 0) {
        SuspendThread(st->tid);
        st->suspended = 1;
    }
}

void osDestroyThread(void *t) {
    struct ShimThread *st = find(t);
    if (st && st->tid >= 0) {
        TerminateThread(st->tid);
        st->tid = -1;
    } else if (t == NULL) {
        ExitDeleteThread();
    }
}

void osSetThreadPri(void *t, int pri) {
    int p = 128 - pri;
    if (p < 1) p = 1;
    if (p > 127) p = 127;
    if (t == NULL) {
        ChangeThreadPriority(GetThreadId(), p);
        return;
    }
    struct ShimThread *st = find(t);
    if (st && st->tid >= 0) ChangeThreadPriority(st->tid, p);
}

int osGetThreadPri(void *t) {
    if (t == NULL) return 0;
    struct ShimThread *st = find(t);
    return st ? (128 - st->pri) : 0;
}
#endif
