/*
 * n64_spu2 — Reusable N64 libultra / n_audio -> PS2 SPU2 Hardware Synthesizer
 *
 * Designed to be drop-in reusable across N64-to-PS2 ports (Banjo-Kazooie,
 * Super Mario 64, Ocarina of Time, etc.) with zero game-specific dependencies.
 * Uses stock ps2sdk libsd.irx + tiny BIOS-safe n64_spu2.irx IOP RPC server.
 *
 * Features:
 *   - Unified 48-voice LRU hardware voice pool across SPU2 Core 0 & Core 1
 *   - On-the-fly N64 VADPCM (9-byte/16-sample, order 1..2) & RAW16 -> Sony VAG
 *     (16-byte/28-sample) transcoder with Sony mandatory 16B zero lead-in,
 *     28-sample loop alignment, and pitch-scale compensation
 *   - 8-bank ring SPU2 Sound RAM VAG cache (~1.77 MiB) with safe bank eviction
 *   - Single-RPC batched register updates per audio frame + 1 kHz IOP ramps
 *     and 48 kHz SPU2 hardware exponential decay sweeps
 *   - Hardware SPU2 Hall Reverb driven by per-voice N64 fxmix (note: SPU2
 *     hardware provides a 1-bit per-voice reverb send switch sharing one
 *     per-core wet return level rather than N64's continuous per-voice mix)
 *
 * Known hardware approximations:
 *   - Waves longer than 65,536 decoded samples (~3.0 s @ 22.05 kHz) are clamped.
 *   - Finite loops exceeding 16 repetitions (or exceeding the sample buffer)
 *     loop continuously until stopped.
 *   - Events are flushed once per audio frame; a voice started and stopped
 *     within the same frame is cancelled without triggering KON.
 */
#ifndef N64_SPU2_H
#define N64_SPU2_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define N64_SPU2_MAX_VOICES 48

/* Wave encoding types matching N64 libultra AL_ADPCM_WAVE / AL_RAW16_WAVE */
#define N64_SPU2_WAVE_ADPCM 0
#define N64_SPU2_WAVE_RAW16 1

/* Game-agnostic descriptor for an N64 wave table entry */
typedef struct n64_spu2_wave_s {
    uint32_t rom_base;       /* ROM offset (or unique address key) of wave data */
    uint32_t byte_len;       /* Byte length of encoded wave data */
    uint8_t  type;           /* N64_SPU2_WAVE_ADPCM or N64_SPU2_WAVE_RAW16 */
    /* ADPCM codebook (only used when type == N64_SPU2_WAVE_ADPCM) */
    int32_t  book_order;     /* Predictor order (typically 2) */
    int32_t  book_npredictors; /* Number of predictor tables (up to 8) */
    const int16_t *book;     /* Host-endian predictor table [npredictors * order * 8] */
    /* Loop info (loop_count == 0 means one-shot, non-zero means looping) */
    uint32_t loop_start;     /* Loop start in samples */
    uint32_t loop_end;       /* Loop end in samples */
    uint32_t loop_count;     /* 0 = no loop, != 0 = loop (typically 0xFFFFFFFF = infinite) */
    const int16_t *loop_state; /* Optional 16-sample ADPCM loop state (may be NULL) */
} n64_spu2_wave_t;

/* Callback to read raw ROM wave bytes (verbatim big-endian N64 ROM order) */
typedef void (*n64_spu2_rom_read_fn)(uint32_t rom_addr, void *dst, uint32_t size);

/* Optional SIF RPC mutex callbacks (e.g. to serialize with libmc/padman) */
typedef void (*n64_spu2_lock_fn)(void);

typedef struct n64_spu2_config_s {
    int sample_rate;                /* N64 output rate in Hz (e.g. 22050 or 32000) */
    int max_voices;                 /* 1..48 (e.g. 24 for BK, 32 for SM64/OoT) */
    int enable_reverb;              /* 1 = enable SPU2 hardware reverb, 0 = dry only */
    int reverb_depth;               /* SPU2 reverb wet level 1..0x7FFF (0 or out-of-range defaults to 0x1600; use enable_reverb=0 for dry-only) */
    n64_spu2_rom_read_fn rom_read;  /* Required: reads raw wave bytes from ROM */
    n64_spu2_lock_fn sif_lock;      /* Optional: lock before SIF DMA/RPC */
    n64_spu2_lock_fn sif_unlock;    /* Optional: unlock after SIF DMA/RPC */
    /* Optional embedded IRX buffers if caller has not already loaded libsd/n64_spu2.irx */
    const void *libsd_irx;
    uint32_t    libsd_irx_size;
    const void *spu2_irx;
    uint32_t    spu2_irx_size;
} n64_spu2_config_t;

/* Initialize SPU2 hardware synth. Returns 0 on success, negative on error. */
int  n64_spu2_init(const n64_spu2_config_t *cfg);
void n64_spu2_shutdown(void);
int  n64_spu2_is_ready(void);

/* Voice control (vid in 0 .. max_voices - 1) */
void n64_spu2_voice_start(int vid, const n64_spu2_wave_t *wave,
                          float pitch, int16_t vol, uint8_t pan, uint8_t fxmix,
                          int32_t ramp_us);
void n64_spu2_voice_stop(int vid);
void n64_spu2_voice_set_vol(int vid, int16_t target_vol, int32_t ramp_us);
void n64_spu2_voice_set_pitch(int vid, float pitch);
void n64_spu2_voice_set_pan(int vid, uint8_t pan);
void n64_spu2_voice_set_fxmix(int vid, uint8_t fxmix);
void n64_spu2_voice_set_unity_pitch(int vid);

/* Advance a single voice's volume envelope by dt_us microseconds.
 * Use when draining timestamped sub-frame N64 ALParam queues so fast
 * sub-frame attack->decay envelopes are not collapsed before frame_update. */
void n64_spu2_voice_step(int vid, int32_t dt_us);

/* Flush all pending voice state & volume ramps to SPU2 in one batched SIF RPC.
 * Pass frame_us > 0 to step all voices by frame_us, or frame_us = 0 if voices
 * were already stepped individually via n64_spu2_voice_step(). */
void n64_spu2_frame_update(int32_t frame_us);

/* Standalone VADPCM / RAW16 -> Sony VAG transcoder (also usable independently).
 * Encodes N64 wave into Sony VAG 16-byte blocks in `vag_out` (capacity `vag_cap` bytes),
 * starting with Sony's mandatory 16-byte all-zero lead-in block at offset 0.
 * Returns encoded byte length (multiple of 16), or 0 on failure.
 * Writes loop start byte offset into *out_loop_offset (0 if non-looping), and
 * writes loop-resampling pitch compensation factor into *out_pitch_scale (1.0f if exact). */
uint32_t n64_vadpcm_to_vag(const n64_spu2_wave_t *wave,
                           const uint8_t *raw_in, uint32_t raw_len,
                           uint8_t *vag_out, uint32_t vag_cap,
                           uint32_t *out_loop_offset,
                           float *out_pitch_scale);

#ifdef __cplusplus
}
#endif

#endif /* N64_SPU2_H */
