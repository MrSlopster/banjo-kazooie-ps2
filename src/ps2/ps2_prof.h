#ifndef PS2_PROF_H
#define PS2_PROF_H

/* Lightweight on-device PS2 telemetry & frame profiler (inspired by snes-ps2).
 * Uses R5900 COP0 Count ($9, 294.912 MHz) + hardware COP0 performance counters
 * (PCCR/PCR0/PCR1) to report per-bucket EE time, FPS, hitch max-ms, audio
 * queue health, and cache miss rates every 60 frames (~2 s) in a single line. */

enum {
    PS2_PROF_GAME = 0, /* game logic, modelRender, everything outside buckets */
    PS2_PROF_GFX,      /* gfx_run_dl (GBI parse, VU0 vtx, tri cull/clip/VBO) */
    PS2_PROF_VU1,      /* gfx_ps2_draw_triangles (VIF1 build + DMA + GS) */
    PS2_PROF_TEX,      /* import_texture (decode + upload) */
    PS2_PROF_AUD,      /* run_audio_acmd_list (n_audio mixer.c) */
    PS2_PROF_IOP,      /* osAiSetNextBuffer / osAiGetLength (audsrv RPC) */
    PS2_PROF_COUNT
};

#ifdef TARGET_PS2
void ps2_prof_init(void);
void ps2_prof_push(int bucket);
void ps2_prof_pop(void);
void ps2_prof_frame(unsigned int tris, unsigned int draws);
void ps2_prof_note_tex_upload(void);
void ps2_prof_note_tex_flush(void);
void ps2_prof_note_aud_task(void);
void ps2_prof_note_ai_send(int queued, int waited, unsigned int cycles);
#else
#define ps2_prof_init()                   ((void)0)
#define ps2_prof_push(b)                  ((void)0)
#define ps2_prof_pop()                    ((void)0)
#define ps2_prof_frame(t, d)              ((void)0)
#define ps2_prof_note_tex_upload()        ((void)0)
#define ps2_prof_note_tex_flush()         ((void)0)
#define ps2_prof_note_aud_task()          ((void)0)
#define ps2_prof_note_ai_send(q, w, c)    ((void)0)
#endif

#endif /* PS2_PROF_H */
