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
void *ps2_get_main_gp(void) { return (void *) g_main_gp; } /* [triage] */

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

/* ---- [triage] TLB fault capture (pixels plan Task 2) ----
 * The kernel dispatches exceptions through a per-cause handler table; the
 * ps2sdk getter (getkernel.c) locates it via GetSyscallHandler(13). We save
 * the TLBL/TLBS entries, point them at a minimal k0/k1-only asm stub that
 * snapshots EPC/BadVAddr/sp/ra + a few GPRs into a static frame, then
 * tail-jumps to the saved handler so default recovery keeps working. The
 * retrace thread (user context) polls the frame and prints it — printf from
 * the stub itself would clobber the faulting context. */
volatile unsigned long long ps2_fault_frame_buf[10];
volatile int g_fault_count = 0;

__asm__(
    ".text\n"
    ".globl ps2_fault_stub\n"
    "ps2_fault_stub:\n"
    "    .set noat\n"
    "    la    $26, ps2_fault_frame_buf\n"   /* k0 = frame buffer */
    "    mfc0  $27, $14\n"                    /* k1 = EPC (faulting pc) */
    "    sd    $27, 0($26)\n"
    "    mfc0  $27, $8\n"                     /* k1 = BadVAddr */
    "    sd    $27, 8($26)\n"
    "    sd    $29, 16($26)\n"                /* sp */
    "    sd    $31, 24($26)\n"                /* ra */
    "    sd    $2, 32($26)\n"                 /* v0 */
    "    sd    $4, 40($26)\n"                 /* a0 */
    "    sd    $8, 48($26)\n"                 /* t0 */
    "    sd    $9, 56($26)\n"                 /* t1 */
    "    sd    $13, 64($26)\n"                /* t5 */
    "    mfc0  $27, $13\n"                    /* k1 = Cause */
    "    sd    $27, 72($26)\n"
    "    la    $26, g_fault_count\n"
    "    lw    $27, 0($26)\n"
    "    addiu $27, $27, 1\n"
    "    sw    $27, 0($26)\n"
    "    mfc0  $27, $13\n"                    /* excCode = Cause bits 7:2 */
    "    srl   $27, $27, 2\n"
    "    andi  $27, $27, 0x1f\n"
    "    addiu $27, $27, -3\n"
    "    beq   $27, $0, chain_tlbs\n"        /* R1 I1: no $at use in exception context */
    "    nop\n"
    "    la    $26, ps2_fault_saved_tlbl\n"
    "    j     chain_go\n"
    "    nop\n"
    "chain_tlbs:\n"
    "    la    $26, ps2_fault_saved_tlbs\n"
    "chain_go:\n"
    "    lw    $26, 0($26)\n"
    "    jr    $26\n"
    "    nop\n"
    ".set at\n"
);
void ps2_fault_stub(void);
volatile unsigned long ps2_fault_saved_tlbl;
volatile unsigned long ps2_fault_saved_tlbs;
volatile unsigned long long ps2_huff_sig_last = 0xdeadbeef;
volatile unsigned long long ps2_huff_sig_t = 0;

static const char *thread_role(int tid) {
    static const char *names[] = {"boot", "init", "main", "retrace", "viMgr",
                                  "thread5", "joy", "timer", "audio"};
    for (int i = 0; i < g_thread_count; i++) {
        if (g_threads[i].tid == tid) {
            return (i < (int)(sizeof(names) / sizeof(names[0]))) ? names[i] : "shim";
        }
    }
    return "kernel-or-crt0";
}

/* per-thread stack ranges for the fault report */
void ps2_dump_thread_stacks(void) {
    for (int i = 0; i < g_thread_count; i++) {
        if (g_threads[i].tid < 0) continue;
        ee_thread_status_t st;
        if (ReferThreadStatus(g_threads[i].tid, &st) >= 0) {
            printf("[fault] slot %d tid %d role=%s stack %p..%p\n", i, g_threads[i].tid,
                   thread_role(g_threads[i].tid), st.stack,
                   (char *) st.stack + st.stack_size);
        }
    }
}

void ps2_fault_capture_install(void) {
    /* [port] PS2: disabled — dereferencing GetSyscallHandler(13) (KSEG0
     * 0x800009C0) from user mode raises AdEL on real PS2 hardware, and
     * ps2link already provides a full on-screen exception handler. */
}

#if 0
void ps2_fault_capture_install_legacy(void) {
    /* same table harvest as ps2sdk's GetExceptionHandler (getkernel.c):
       syscall 13 = SetVTLBRefillHandler, whose code embeds the table address */
    u32 addr = (u32) GetSyscallHandler(13);
    u16 lo16 = ((vu32 *) addr)[0x20 / 4];
    u16 hi16 = ((vu32 *) addr)[0x14 / 4];
    u32 table_addr = ((u32) hi16 << 16) | lo16;
    volatile u32 *table = (volatile u32 *) table_addr;
    ps2_fault_saved_tlbl = table[2]; /* excCode 2 = TLBL */
    ps2_fault_saved_tlbs = table[3]; /* excCode 3 = TLBS */
    DIntr();
    table[2] = (u32) (unsigned long) &ps2_fault_stub;
    table[3] = (u32) (unsigned long) &ps2_fault_stub;
    EIntr();
    printf("[fault] capture installed (table %p, saved tlbl=%p tlbs=%p)\n",
           (void *) table_addr, (void *) ps2_fault_saved_tlbl, (void *) ps2_fault_saved_tlbs);
}
#endif

void ps2_fault_report_if_any(void) {
    static int printed = 0;
    if (!g_fault_count || printed) return;
    printed = 1;
    printf("[fault] FIRST FAULT: pc=%llx badva=%llx sp=%llx ra=%llx v0=%llx a0=%llx t0=%llx t1=%llx t5=%llx cause=%llx entries=%d\n",
           ps2_fault_frame_buf[0], ps2_fault_frame_buf[1], ps2_fault_frame_buf[2],
           ps2_fault_frame_buf[3], ps2_fault_frame_buf[4], ps2_fault_frame_buf[5],
           ps2_fault_frame_buf[6], ps2_fault_frame_buf[7], ps2_fault_frame_buf[8],
           ps2_fault_frame_buf[9], g_fault_count);
    printf("[fault] faulting thread tid=%d role=%s\n", GetThreadId(), thread_role(GetThreadId()));
    ps2_dump_thread_stacks();
}

/* ---- end TLB fault capture ---- */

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
        ee_thread_status_t st;
        int tid = GetThreadId();
        int cur = (ReferThreadStatus(tid, &st) >= 0) ? st.current_priority : p;
        if (p > cur) {
            /* [port] STOPGAP: lowering the CURRENT thread's priority wedges the
             * EE ready queue (thread lands READY and is never scheduled again;
             * observed with both ChangeThreadPriority and its i-variant).
             * Keep the higher priority: main blocks on the frame handshake
             * every frame, so lower-priority threads still get the CPU. */
            static int warned;
            if (!warned++) printf("[sp] self lower %d->%d ignored (EE ready-queue wedge)\n", cur, p);
            return;
        }
        iChangeThreadPriority(tid, p);
        return;
    }
    struct ShimThread *st = find(t);
    if (st && st->tid >= 0) {
        printf("[sp] other tid %d -> ps2 %d\n", st->tid, p);
        int r = ChangeThreadPriority(st->tid, p);
        printf("[sp] other done r=%d\n", r);
    }
}

int osGetThreadPri(void *t) {
    if (t == NULL) return 0;
    struct ShimThread *st = find(t);
    return st ? (128 - st->pri) : 0;
}
#endif
