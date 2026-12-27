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
#include "ps2_prof.h"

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
void ps2_fire_event_noblock(int event);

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

/* Software HLE n_audio RSP Acmd interpreter -> src/port/Audio/mixer.c */
extern void aClearBufferImpl(uint16_t addr, int nbytes);
extern void aLoadADPCMImpl(int num_entries_times_16, const int16_t *book_source_addr);
extern void aDMEMMoveImpl(uint16_t in_addr, uint16_t out_addr, int nbytes);
extern void aSetLoopImpl(void *adpcm_loop_state);
extern void aADPCMdecImpl(uint8_t flags, void *state, int nbytes, uint16_t inofs, uint16_t outofs);
extern void aResampleImpl(uint8_t flags, uint16_t pitch, void *state, uint16_t inofs, uint8_t outflag);
extern void aLoadBufferImpl(const void *source_addr, uint16_t dest_addr, uint16_t nbytes);
extern void aSaveBufferImpl(uint16_t source_addr, int16_t *dest_addr, uint16_t nbytes);
extern void aInterleaveImpl(void);
extern void aMixImpl(uint8_t flags, int16_t gain, uint16_t in_addr, uint16_t out_addr);
extern void aEnvMixerImpl(uint8_t flags, void *state, int16_t some_vol);
extern void aSetVolumeImpl(uint8_t flags, int16_t v, int16_t t, int16_t r);
extern void aPoleFilterImpl(uint8_t flags, uint16_t gain, uint8_t dmem_shift, void *state);

static inline int ps2_aud_ptr_ok(uint32_t addr) {
    return addr >= 0x00100000u && addr < 0x02000000u;
}

static void run_audio_acmd_list(struct OSTask_t_shim *t) {
    if (!t->data_ptr || t->data_size == 0) return;
    /* core1/code_8C50.c sets t->data_size = num_acmds * 8 (bytes) */
    uint32_t count = t->data_size / 8;
    if (count > 8192) count = 8192;
    const uint32_t *w = (const uint32_t *)t->data_ptr;
    for (uint32_t i = 0; i < count; i++, w += 2) {
        uint32_t w0 = w[0];
        uint32_t w1 = w[1];
        uint32_t op = w0 >> 24;
        switch (op) {
            case 1: { /* A_ADPCM (n_aADPCMdec) */
                uint32_t s = w0 & 0x00FFFFFFu;
                if (ps2_aud_ptr_ok(s)) {
                    aADPCMdecImpl((uint8_t)((w1 >> 28) & 0xFu), (void *)(uintptr_t)s,
                                  (int)((w1 >> 16) & 0xFFFu), (uint16_t)((w1 >> 12) & 0xFu),
                                  (uint16_t)(w1 & 0xFFFu));
                }
                break;
            }
            case 2: /* A_CLEARBUFF */
                aClearBufferImpl((uint16_t)(w0 & 0xFFFFu), (int)(w1 & 0xFFFFu));
                break;
            case 3: /* A_ENVMIXER (n_aEnvMixer) */
                if (ps2_aud_ptr_ok(w1)) {
                    aEnvMixerImpl((uint8_t)((w0 >> 16) & 0xFFu), (void *)(uintptr_t)w1,
                                  (int16_t)(w0 & 0xFFFFu));
                }
                break;
            case 4: /* A_LOADBUFF (n_aLoadBuffer) */
                if (ps2_aud_ptr_ok(w1)) {
                    aLoadBufferImpl((const void *)(uintptr_t)w1,
                                    (uint16_t)(w0 & 0xFFFu), (uint16_t)((w0 >> 12) & 0xFFFu));
                }
                break;
            case 5: { /* A_RESAMPLE (n_aResample) */
                uint32_t s = w0 & 0x00FFFFFFu;
                if (ps2_aud_ptr_ok(s)) {
                    aResampleImpl((uint8_t)((w1 >> 30) & 3u), (uint16_t)((w1 >> 14) & 0xFFFFu),
                                  (void *)(uintptr_t)s, (uint16_t)((w1 >> 2) & 0xFFFu),
                                  (uint8_t)(w1 & 3u));
                }
                break;
            }
            case 6: /* A_SAVEBUFF (n_aSaveBuffer) */
                if (ps2_aud_ptr_ok(w1)) {
                    aSaveBufferImpl((uint16_t)(w0 & 0xFFFu), (int16_t *)(uintptr_t)w1,
                                    (uint16_t)((w0 >> 12) & 0xFFFu));
                }
                break;
            case 9: /* A_SETVOL (n_aSetVolume) */
                aSetVolumeImpl((uint8_t)((w0 >> 16) & 0xFFu), (int16_t)(w0 & 0xFFFFu),
                               (int16_t)((w1 >> 16) & 0xFFFFu), (int16_t)(w1 & 0xFFFFu));
                break;
            case 10: /* A_DMEMMOVE */
                aDMEMMoveImpl((uint16_t)(w0 & 0xFFFFu), (uint16_t)((w1 >> 16) & 0xFFFFu),
                              (int)(w1 & 0xFFFFu));
                break;
            case 11: /* A_LOADADPCM (n_aLoadADPCM) */
                if (ps2_aud_ptr_ok(w1)) {
                    aLoadADPCMImpl((int)(w0 & 0x00FFFFFFu), (const int16_t *)(uintptr_t)w1);
                }
                break;
            case 12: /* A_MIXER (aMix) */
                aMixImpl((uint8_t)((w0 >> 16) & 0xFFu), (int16_t)(w0 & 0xFFFFu),
                         (uint16_t)((w1 >> 16) & 0xFFFFu), (uint16_t)(w1 & 0xFFFFu));
                break;
            case 13: /* A_INTERLEAVE */
                aInterleaveImpl();
                break;
            case 14: { /* A_POLEF (n_aPoleFilter) */
                uint32_t s = w1 & 0x00FFFFFFu;
                if (ps2_aud_ptr_ok(s)) {
                    aPoleFilterImpl((uint8_t)((w0 >> 16) & 0xFFu), (uint16_t)(w0 & 0xFFFFu),
                                    (uint8_t)((w1 >> 24) & 0xFFu), (void *)(uintptr_t)s);
                }
                break;
            }
            case 15: /* A_SETLOOP */
                if (ps2_aud_ptr_ok(w1)) {
                    aSetLoopImpl((void *)(uintptr_t)w1);
                }
                break;
            default:
                break;
        }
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
            extern void ps2_gfx_lock(void);
            extern void ps2_gfx_unlock(void);
            extern unsigned int ps2_gfx_take_tris(unsigned int *draws);
            ps2_prof_push(PS2_PROF_GFX);
            ps2_gfx_lock();
            gfx_start_frame();
            gfx_run((void *) t->data_ptr);
            gfx_end_frame();
            ps2_gfx_unlock();
            ps2_prof_pop();
            {
                unsigned int draws = 0;
                unsigned int tris = ps2_gfx_take_tris(&draws);
                ps2_prof_frame(tris, draws);
            }
#if PS2_TRACE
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
#endif
        }
#if PS2_TRACE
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
#endif
        /* Enqueue SP/DP completions immediately into thread5's message queue
         * (thread5 is the caller and sole consumer, so it will set sUnkFlag1
         * before dequeuing these messages — no race, and zero 16.67ms VSync
         * delay on GFX/AUDIO task handoff). */
        ps2_fire_event_noblock(4); /* OS_EVENT_SP */
        ps2_fire_event_noblock(9); /* OS_EVENT_DP */
    } else if (t->type == M_AUDTASK) {
        g_aud_tasks++;
        ps2_prof_note_aud_task();
        ps2_prof_push(PS2_PROF_AUD);
        run_audio_acmd_list(t);
        ps2_prof_pop();
#if PS2_TRACE
        if (g_aud_tasks == 1 || (g_aud_tasks % 300) == 0) {
            printf("ps2sp: audio task #%d, acmds=%u (mixed via n_audio HLE)\n",
                   g_aud_tasks, t->data_size / 8);
        }
#endif
        ps2_fire_event_noblock(4); /* OS_EVENT_SP */
    } else {
        printf("ps2sp: UNKNOWN task type %u (data_size=%u)\n", t->type, t->data_size << 3);
        ps2_fire_event_noblock(4);
    }
}

void osSpTaskLoad(void *task) { (void) task; /* synchronous model: nothing to load */ }

int osSpTaskYield(void *task) { (void) task; return 0; }
unsigned int osSpTaskYielded(void *task) { (void) task; return 0; /* OS_TASK_NOT_YIELDED */ }
#endif
