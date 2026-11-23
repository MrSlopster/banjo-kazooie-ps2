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
    /* [port] PS2 pixels plan Task 5: GBI commands are 8 bytes (two u32 words,
     * w0 then w1). DLs are built at runtime in PS2-native little-endian, so
     * w0 is the low u32 of the u64 and the opcode is its TOP byte.
     * data_size is in BYTES (core1/code_8C50.c: (end - start) << 3). */
    unsigned int *w = (unsigned int *) t->data_ptr;
    unsigned int *end = (unsigned int *) ((unsigned char *) t->data_ptr + (t->data_size & ~7));
    for (; w < end; w += 2) {
        unsigned int op = w[0] >> 24;
        g_dl_opcodes[op]++;
        g_dl_words_total += 1;
    }
}

void osSpTaskStartGo(void *task) {
    struct OSTask_t_shim *t = (struct OSTask_t_shim *) task;
    if (t->type == M_GFXTASK) {
        g_gfx_tasks++;
        /* [port] PS2: pixels plan Task 10 — dispatch through the vendored
         * renderer. DLs are runtime-built, PS2-native LE (never swapped);
         * gfx_pc's segment addressing (Task 7) resolves BK's banked refs.
         * gfx_run_dl stops at G_ENDDL, so the task's data_size is not the
         * loop bound (walk_gfx_dl still counts it, for diagnostics only). */
        {
            extern void gfx_start_frame(void);
            extern void gfx_run(void *commands);
            extern void gfx_end_frame(void);
            gfx_start_frame();
            gfx_run((void *) t->data_ptr);
            gfx_end_frame();
            {   /* [triage] geometry actually reaching the backend? */
                extern unsigned int ps2_gfx_take_tris(unsigned int *draws);
                static unsigned int n;
                unsigned int draws;
                unsigned int tris = ps2_gfx_take_tris(&draws);
                if ((n++ & 0x1F) == 0) {
                    extern unsigned int ps2_gfx_op_count(unsigned int op);
                    unsigned int i;
                    (void) i;
                    printf("[gfx] task=%u tris=%u draws=%u mtx=%u vtx=%u tri1=%u tri2=%u texrect=%u tex=%u dl=%u setother=%u\n",
                           n, tris, draws,
                           ps2_gfx_op_count(0x01), ps2_gfx_op_count(0x04),
                           ps2_gfx_op_count(0xBF), ps2_gfx_op_count(0xB1),
                           ps2_gfx_op_count(0xE4) + ps2_gfx_op_count(0xE5),
                           ps2_gfx_op_count(0xD7), ps2_gfx_op_count(0x06),
                           ps2_gfx_op_count(0xE2) + ps2_gfx_op_count(0xE3));
                    {
                        extern unsigned int g_dbg_tri_calls, g_dbg_tri_clip, g_dbg_tri_cull;
                        printf("[tri] calls=%u clip=%u cull=%u\n", g_dbg_tri_calls, g_dbg_tri_clip, g_dbg_tri_cull);
                        g_dbg_tri_calls = g_dbg_tri_clip = g_dbg_tri_cull = 0;
                    }
                }
                if ((n & 0x1F) == 0) { extern void ps2_gfx_op_reset(void); ps2_gfx_op_reset(); }
            }
        }
        {   /* [triage] compare the task's own view of the DL */
            static int wdump;
            if (!wdump) {
                unsigned int *w = (unsigned int *) t->data_ptr;
                wdump = 1;
                printf("[taskdump] ptr=%p size=%u: %08x/%08x %08x/%08x %08x/%08x\n",
                       (void *) t->data_ptr, (unsigned) t->data_size,
                       w[0], w[1], w[2], w[3], w[4], w[5]);
            }
        }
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
