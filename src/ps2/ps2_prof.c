/* Lightweight on-device PS2 telemetry & frame profiler (see ps2_prof.h). */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdint.h>
#include <kernel.h>
#include "ps2_prof.h"

#define EE_HZ         294912000u
#define PROF_WINDOW   60 /* report once every 60 rendered frames (~2 s) */
#define STACK_MAX     16

struct ps2_pmc_set {
    const char *n0, *n1;
    unsigned int ev0, ev1;
};

static const struct ps2_pmc_set s_pmc_sets[] = {
    { "I$m", "D$m", 6, 6 },
    { "BTAC", "BRmp", 4, 3 },
    { "1iss", "2iss", 2, 2 },
};
#define PMC_NUM_SETS ((int)(sizeof(s_pmc_sets) / sizeof(s_pmc_sets[0])))

static int s_prof_inited = 0;
static int s_pmc_idx = 0;

static uint64_t s_acc[PS2_PROF_COUNT];
static uint64_t s_pmc0[PS2_PROF_COUNT];
static uint64_t s_pmc1[PS2_PROF_COUNT];

static int s_stack[STACK_MAX];
static int s_depth = 0;

static uint32_t s_last_mark = 0;
static uint32_t s_last_pc0 = 0;
static uint32_t s_last_pc1 = 0;

static uint32_t s_win_start = 0;
static uint32_t s_frame_start = 0;
static uint32_t s_max_frame_cyc = 0;
static int s_win_frames = 0;

static unsigned int s_win_tris = 0;
static unsigned int s_win_draws = 0;
static unsigned int s_win_tex_up = 0;
static unsigned int s_win_tex_fl = 0;
static unsigned int s_win_aud_tasks = 0;
static unsigned int s_win_ai_sends = 0;
static unsigned int s_win_ai_waits = 0;
static int s_win_ai_qmin = 0x7fffffff;
static int s_win_ai_qmax = -1;

static inline uint32_t ee_count(void) {
    uint32_t c;
    __asm__ __volatile__("mfc0 %0, $9" : "=r"(c));
    return c;
}

static inline uint32_t read_pcr0(void) {
    uint32_t v;
    __asm__ __volatile__("mfpc %0, 0" : "=r"(v));
    return v & 0x7fffffffu;
}

static inline uint32_t read_pcr1(void) {
    uint32_t v;
    __asm__ __volatile__("mfpc %0, 1" : "=r"(v));
    return v & 0x7fffffffu;
}

static void pmc_program(const struct ps2_pmc_set *p) {
    uint32_t pccr = (1u << 31) | (p->ev1 << 15) | (0xFu << 11) | (p->ev0 << 5) | (0xFu << 1);
    __asm__ __volatile__(
        "mtps %0, 0\n\t"
        "mtpc $zero, 0\n\t"
        "mtpc $zero, 1\n\t"
        "sync.p" :: "r"(pccr));
    s_last_pc0 = 0;
    s_last_pc1 = 0;
}

static inline void charge(void) {
    uint32_t now = ee_count();
    int b = s_depth ? s_stack[s_depth - 1] : PS2_PROF_GAME;
    s_acc[b] += (uint32_t)(now - s_last_mark);
    s_last_mark = now;

    uint32_t p0 = read_pcr0();
    uint32_t p1 = read_pcr1();
    s_pmc0[b] += (p0 - s_last_pc0) & 0x7fffffffu;
    s_pmc1[b] += (p1 - s_last_pc1) & 0x7fffffffu;
    s_last_pc0 = p0;
    s_last_pc1 = p1;
}

void ps2_prof_init(void) {
    if (s_prof_inited) return;
    s_prof_inited = 1;
    s_pmc_idx = 0;
    pmc_program(&s_pmc_sets[s_pmc_idx]);
    s_last_mark = s_win_start = s_frame_start = ee_count();
}

void ps2_prof_push(int bucket) {
    if (!s_prof_inited) ps2_prof_init();
    charge();
    if (s_depth < STACK_MAX) {
        s_stack[s_depth++] = bucket;
    }
}

void ps2_prof_pop(void) {
    if (!s_prof_inited) return;
    charge();
    if (s_depth > 0) {
        s_depth--;
    }
}

void ps2_prof_note_tex_upload(void) { s_win_tex_up++; }
void ps2_prof_note_tex_flush(void)  { s_win_tex_fl++; }
void ps2_prof_note_aud_task(void)   { s_win_aud_tasks++; }

void ps2_prof_note_ai_send(int queued, int waited, unsigned int cycles) {
    s_acc[PS2_PROF_IOP] += (uint64_t)cycles;
    s_win_ai_sends++;
    if (waited) s_win_ai_waits++;
    if (queued >= 0) {
        if (queued < s_win_ai_qmin) s_win_ai_qmin = queued;
        if (queued > s_win_ai_qmax) s_win_ai_qmax = queued;
    }
}

static volatile uint32_t s_music_seq = 0;
static uint32_t s_music_printed_seq = 0;
static volatile uint32_t s_music_slot, s_music_chanMask, s_music_valid, s_music_div;
static volatile int32_t  s_music_track, s_music_vol;

void ps2_prof_note_music_load(uint32_t slot, int32_t track, int32_t vol,
                              uint32_t chanMask, uint32_t valid, uint32_t div) {
    s_music_slot = slot;
    s_music_track = track;
    s_music_vol = vol;
    s_music_chanMask = chanMask;
    s_music_valid = valid;
    s_music_div = div;
    s_music_seq++;
}

void ps2_prof_frame(unsigned int tris, unsigned int draws) {
    if (!s_prof_inited) ps2_prof_init();
    charge();

    uint32_t now = s_last_mark;
    uint32_t fcyc = (uint32_t)(now - s_frame_start);
    s_frame_start = now;
    if (s_win_frames > 0 && fcyc > s_max_frame_cyc) {
        s_max_frame_cyc = fcyc;
    }

    s_win_tris += tris;
    s_win_draws += draws;
    s_win_frames++;

    if (s_music_seq != s_music_printed_seq) {
        s_music_printed_seq = s_music_seq;
        printf("[music] load slot=%u track=%d vol=%d chanMask=0x%04x valid=0x%04x div=%u\n",
               (unsigned)s_music_slot, (int)s_music_track, (int)s_music_vol,
               (unsigned)s_music_chanMask, (unsigned)s_music_valid, (unsigned)s_music_div);
    }

    if (s_win_frames < PROF_WINDOW) return;

    {
        extern void ps2_music_diag_get(int32_t *, int32_t *, int32_t *, int32_t *,
                                       uint32_t *, uint32_t *, uint32_t *, uint32_t *,
                                       int32_t *, int32_t *, int32_t *, int32_t *, int32_t *);
        extern void ps2_sif_lock(void);
        extern void ps2_sif_unlock(void);
        int32_t m_tr, m_st, m_sv, m_qv, m_nd, m_us, m_et, m_qa, m_qf;
        uint32_t m_cm, m_vt, m_tk, m_ua;
        ps2_music_diag_get(&m_tr, &m_st, &m_sv, &m_qv, &m_cm, &m_vt, &m_tk, &m_ua,
                           &m_nd, &m_us, &m_et, &m_qa, &m_qf);
        printf("[music] state track=%d st=%d vol=%d/%d mask=0x%04x valid=0x%04x ticks=%u unkA=0x%08x nd=%d uspt=%d ev=%d q=%d/%d\n",
               (int)m_tr, (int)m_st, (int)m_sv, (int)m_qv,
               (unsigned)m_cm, (unsigned)m_vt, (unsigned)m_tk, (unsigned)m_ua,
               (int)m_nd, (int)m_us, (int)m_et, (int)m_qa, (int)m_qf);
        ps2_sif_lock();
        FILE *mf = fopen("host:music.log", "w");
        if (mf) {
            fprintf(mf, "[music] state track=%d st=%d vol=%d/%d mask=0x%04x valid=0x%04x ticks=%u unkA=0x%08x nd=%d uspt=%d ev=%d q=%d/%d\n",
                    (int)m_tr, (int)m_st, (int)m_sv, (int)m_qv,
                    (unsigned)m_cm, (unsigned)m_vt, (unsigned)m_tk, (unsigned)m_ua,
                    (int)m_nd, (int)m_us, (int)m_et, (int)m_qa, (int)m_qf);
            fclose(mf);
        }
        ps2_sif_unlock();
    }

    uint32_t win_cyc = (uint32_t)(now - s_win_start);
    if (win_cyc == 0) win_cyc = 1;

    /* Integer tenths-of-ms & tenths-of-fps to avoid printf float overhead */
    unsigned int fps10 = (unsigned int)(((uint64_t)s_win_frames * (uint64_t)EE_HZ * 10ULL) / win_cyc);
    unsigned int avg_ms10 = (unsigned int)(((uint64_t)win_cyc * 10000ULL) / ((uint64_t)EE_HZ * (uint64_t)s_win_frames));
    unsigned int max_ms10 = (unsigned int)(((uint64_t)s_max_frame_cyc * 10000ULL) / (uint64_t)EE_HZ);

    unsigned int b_ms10[PS2_PROF_COUNT];
    uint64_t tot_p0 = 0, tot_p1 = 0;
    for (int i = 0; i < PS2_PROF_COUNT; i++) {
        b_ms10[i] = (unsigned int)((s_acc[i] * 10000ULL) / ((uint64_t)EE_HZ * (uint64_t)s_win_frames));
        tot_p0 += s_pmc0[i];
        tot_p1 += s_pmc1[i];
        s_acc[i] = 0;
        s_pmc0[i] = 0;
        s_pmc1[i] = 0;
    }

    const struct ps2_pmc_set *ps = &s_pmc_sets[s_pmc_idx];
    unsigned int p0k = (unsigned int)(tot_p0 / ((uint64_t)s_win_frames * 1000ULL));
    unsigned int p1k = (unsigned int)(tot_p1 / ((uint64_t)s_win_frames * 1000ULL));

    printf("[prof] fps=%u.%u avg=%u.%ums max=%u.%ums | game=%u.%u gfx=%u.%u vu1=%u.%u tex=%u.%u aud=%u.%u iop=%u.%u | tri=%u drw=%u tup=%u tfl=%u | audT=%u ai=%u(w=%u q=%d..%d) | %s=%uk %s=%uk\n",
           fps10 / 10, fps10 % 10,
           avg_ms10 / 10, avg_ms10 % 10,
           max_ms10 / 10, max_ms10 % 10,
           b_ms10[PS2_PROF_GAME] / 10, b_ms10[PS2_PROF_GAME] % 10,
           b_ms10[PS2_PROF_GFX]  / 10, b_ms10[PS2_PROF_GFX]  % 10,
           b_ms10[PS2_PROF_VU1]  / 10, b_ms10[PS2_PROF_VU1]  % 10,
           b_ms10[PS2_PROF_TEX]  / 10, b_ms10[PS2_PROF_TEX]  % 10,
           b_ms10[PS2_PROF_AUD]  / 10, b_ms10[PS2_PROF_AUD]  % 10,
           b_ms10[PS2_PROF_IOP]  / 10, b_ms10[PS2_PROF_IOP]  % 10,
           s_win_tris / (unsigned int)s_win_frames,
           s_win_draws / (unsigned int)s_win_frames,
           s_win_tex_up, s_win_tex_fl,
           s_win_aud_tasks, s_win_ai_sends, s_win_ai_waits,
           (s_win_ai_qmax >= 0) ? s_win_ai_qmin : -1, s_win_ai_qmax,
           ps->n0, p0k, ps->n1, p1k);

    s_win_start = ee_count();
    s_last_mark = s_win_start;
    s_max_frame_cyc = 0;
    s_win_frames = 0;
    s_win_tris = 0;
    s_win_draws = 0;
    s_win_tex_up = 0;
    s_win_tex_fl = 0;
    s_win_aud_tasks = 0;
    s_win_ai_sends = 0;
    s_win_ai_waits = 0;
    s_win_ai_qmin = 0x7fffffff;
    s_win_ai_qmax = -1;

    s_pmc_idx = (s_pmc_idx + 1) % PMC_NUM_SETS;
    pmc_program(&s_pmc_sets[s_pmc_idx]);
}
#endif
