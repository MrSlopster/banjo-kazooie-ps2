/* PS2 shim: SP (RSP) task dispatch.
 *
 * The decomp's scheduler (core1/code_8C50.c) submits OSTask structs and calls
 * osSpTaskLoad + osSpTaskStartGo. On PS2, tasks run SYNCHRONOUSLY here:
 *  - M_GFXTASK  (1): walk the display list, count opcodes (Phase-1 scaffold;
 *                   the real GBI->GS renderer lands in Phase 2).
 *  - M_AUDTASK  (2): log the audio task (naudio mixer wiring lands in
 *                   Phase 3; src/port/Audio/mixer.c is already vendored).
 * osSpTaskYield/Yielded: tasks never yield (synchronous), so Yielded reports
 * OS_TASK_NOT_YIELDED — the decomp's yield state machine tolerates that path.
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdint.h>

/* Layout mirror of lib/ultralib/include/PR/sptask.h OSTask_t (shim TU rule:
 * no <ultra64.h>). Only the fields we read matter; order copied verbatim. */
struct OSTask_t_shim {
    unsigned int type;
    unsigned int flags;
    unsigned long long *ucode_boot;
    unsigned int ucode_boot_size;
    unsigned long long *ucode;
    unsigned int ucode_size;
    unsigned long long *ucode_data;
    unsigned int ucode_data_size;
    unsigned long long *dram_stack;
    unsigned int dram_stack_size;
    unsigned long long *output_buff;
    unsigned long long *output_buff_size;
    unsigned long long *data_ptr;
    unsigned int data_size;
    unsigned long long *yield_data_ptr;
    unsigned int yield_data_size;
};

#define M_GFXTASK 1
#define M_AUDTASK 2

void ps2_fire_event(int event);

/* [port] PS2: the decomp's scheduler expects task-completion events to arrive
 * ASYNCHRONOUSLY (on N64 the RSP finishes after StartGo returns; sUnkFlag1 is
 * set before the event can be observed). Our dispatch is synchronous, so
 * firing SP/DP inline races the caller's sUnkFlag1 bookkeeping. Instead,
 * record the completion here and let the retrace thread (os_vi.c) deliver it
 * on its next frame — async order preserved, no game code touched. */
static int g_pending_sp, g_pending_dp; /* COUNTS: N tasks completed since last flush */

void ps2_sp_pending_sp(void) { g_pending_sp++; }
void ps2_sp_pending_dp(void) { g_pending_dp++; }
int ps2_sp_take_pending_sp(void) { int v = g_pending_sp; if (g_pending_sp) g_pending_sp--; return v; }
int ps2_sp_take_pending_dp(void) { int v = g_pending_dp; if (g_pending_dp) g_pending_dp--; return v; }

/* opcode histogram for the gfx DL walk (Phase-1 signal) */
static unsigned int g_dl_opcodes[256];
static unsigned long long g_dl_words_total;
static int g_gfx_tasks, g_aud_tasks;

static void walk_gfx_dl(struct OSTask_t_shim *t) {
    /* GBI commands are 8 bytes (one u64 each). The staging buffer holds the
     * cart's raw big-endian bytes; read as LE u64, the opcode is the LOW
     * byte of each word. (REVIEW.md F: the old walk misread both.) */
    unsigned long long *w = t->data_ptr;
    unsigned long long *end = (unsigned long long *) ((unsigned char *) t->data_ptr + (t->data_size & ~7));
    for (; w < end; w += 1) {
        unsigned int op = (unsigned int) (w[0] & 0xFF);
        g_dl_opcodes[op]++;
        g_dl_words_total += 1;
    }
}

void osSpTaskStartGo(void *task) {
    struct OSTask_t_shim *t = (struct OSTask_t_shim *) task;
    if (t->type == M_GFXTASK) {
        g_gfx_tasks++;
#ifdef TARGET_PS2
        /* [port] PS2: pixels plan Task 10 — dispatch through the vendored
         * renderer. DLs are runtime-built, PS2-native LE (never swapped).
         * gfx_pc's segment addressing (Task 7) resolves BK's banked refs. */
        {
            static int gfx_ready;
            if (!gfx_ready) {
                extern void gfx_start_frame(void);
                gfx_ready = 1;
            }
        }
#endif
        walk_gfx_dl(t);
        if (g_gfx_tasks % 60 == 0) {
            printf("ps2sp: gfx task #%d, %llu DL words, opcodes:", g_gfx_tasks, g_dl_words_total);
            for (int i = 0; i < 256; i++) {
                if (g_dl_opcodes[i]) printf(" %02X:%u", i, g_dl_opcodes[i]);
            }
            printf("\n");
        }
        ps2_sp_pending_sp();
        ps2_sp_pending_dp(); /* Phase-1 renderer consumes the DL synchronously: RDP sync is immediate */
    } else if (t->type == M_AUDTASK) {
        g_aud_tasks++;
        if (g_aud_tasks % 60 == 0) {
            printf("ps2sp: audio task #%d, data_size=%u (mixer wiring: Phase 3)\n",
                   g_aud_tasks, t->data_size << 3);
        }
        ps2_sp_pending_sp(); /* [port] REVIEW R2-1: audio completion must reach
                                thread5 or sUnkFlag1 stays AUDIO_TASK forever */
    } else {
        printf("ps2sp: UNKNOWN task type %u (data_size=%u)\n", t->type, t->data_size << 3);
        ps2_sp_pending_sp();
    }
}

void osSpTaskLoad(void *task) { (void) task; /* synchronous model: nothing to load */ }

int osSpTaskYield(void *task) { (void) task; return 0; }
unsigned int osSpTaskYielded(void *task) { (void) task; return 0; /* OS_TASK_NOT_YIELDED */ }
#endif
