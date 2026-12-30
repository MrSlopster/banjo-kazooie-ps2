/*
 * vadpcm_to_vag.c — Standalone N64 VADPCM / RAW16 -> PS2 Sony VAG ADPCM transcoder
 *
 * Part of n64_spu2 (reusable N64-to-PS2 SPU2 hardware synthesizer).
 * Zero game-specific dependencies.
 *
 * Format summary:
 *   - N64 VADPCM: 9-byte frames -> 16 signed 16-bit PCM samples, 2nd-order
 *     predictor using per-wave ALADPCMBook tables.
 *   - PS2 Sony VAG: 16-byte blocks -> 28 signed 16-bit PCM samples:
 *       byte 0: (filter << 4) | shift   (filter 0..4, shift 0..12)
 *       byte 1: flags (bit 0 = LOOP_END, bit 1 = LOOP, bit 2 = LOOP_START)
 *       bytes 2..15: 28 4-bit signed nibbles (low nibble = even sample, high = odd)
 */
#include "n64_spu2.h"
#include <string.h>

/* Sony VAG flag bits */
#define VAG_FLAG_LOOP_END   0x01u
#define VAG_FLAG_LOOP       0x02u
#define VAG_FLAG_LOOP_START 0x04u

/* Standard Sony PS1/PS2 ADPCM predictor coefficients (fixed-point /64) */
static const int32_t k_vag_f0[5] = { 0,  60, 115,  98, 122 };
static const int32_t k_vag_f1[5] = { 0,   0, -52, -55, -60 };

static inline int16_t clamp_s16(int32_t v) {
    if (v >  32767) return  32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

/* Decode N64 VADPCM raw bytes into signed 16-bit PCM samples.
 * Returns number of decoded samples. */
static uint32_t decode_vadpcm(const uint8_t *in, uint32_t in_bytes,
                              const int16_t *book, int32_t order, int32_t npred,
                              int16_t *pcm_out, uint32_t max_samples)
{
    if (!in || !book || order < 1 || order > 2 || npred < 1) return 0;
    if (npred > 16) npred = 16;

    uint32_t pos = 0;
    uint32_t out_n = 0;
    int32_t prev1 = 0;
    int32_t prev2 = 0;

    while (pos + 9u <= in_bytes && out_n + 16u <= max_samples) {
        uint8_t hdr = in[pos++];
        int shift = (hdr >> 4) & 0x0F;
        int tidx  = hdr & 0x0F;
        if (shift > 12) shift = 12;
        if (tidx >= npred) tidx = 0;

        /* N64 ALADPCMBook layout: for order=2, each predictor table has
         * 2 rows of 8 int16s: row 0 = tbl0[0..7], row 1 = tbl1[0..7]. */
        const int16_t *t0 = book + (tidx * order * 8);
        const int16_t *t1 = (order >= 2) ? (t0 + 8) : t0;

        for (int sub = 0; sub < 2; sub++) {
            int32_t ins[8];
            for (int j = 0; j < 4; j++) {
                uint8_t b = in[pos++];
                int32_t n0 = ((int32_t)(int8_t)b) >> 4;
                int32_t n1 = ((int32_t)(int8_t)(uint8_t)(b << 4)) >> 4;
                ins[j * 2 + 0] = (int32_t)((uint32_t)n0 << shift);
                ins[j * 2 + 1] = (int32_t)((uint32_t)n1 << shift);
            }
            for (int j = 0; j < 8; j++) {
                /* Explicit 32-bit unsigned wrapping avoids signed-overflow UB
                 * on arbitrary full-range ADPCM books while matching N64/SSE. */
                uint32_t acc = ((order >= 2) ? (uint32_t)((int32_t)t0[j] * prev2) : 0u)
                             + (uint32_t)((int32_t)t1[j] * prev1)
                             + ((uint32_t)ins[j] << 11);
                for (int k = 0; k < j; k++) {
                    acc += (uint32_t)((int32_t)t1[(j - k) - 1] * ins[k]);
                }
                pcm_out[out_n + j] = clamp_s16((int32_t)acc >> 11);
            }
            prev2 = pcm_out[out_n + 6];
            prev1 = pcm_out[out_n + 7];
            out_n += 8;
        }
    }
    return out_n;
}

/* Decode big-endian N64 RAW16 into host-endian PCM16. */
static uint32_t decode_raw16(const uint8_t *in, uint32_t in_bytes,
                             int16_t *pcm_out, uint32_t max_samples)
{
    uint32_t n = in_bytes >> 1;
    if (n > max_samples) n = max_samples;
    for (uint32_t i = 0; i < n; i++) {
        pcm_out[i] = (int16_t)(((uint16_t)in[i * 2] << 8) | (uint16_t)in[i * 2 + 1]);
    }
    return n;
}

/* Encode one 28-sample block of PCM16 into a 16-byte Sony VAG block.
 * Maintains exact decoder state (*s1, *s2) across blocks to avoid drift. */
static void encode_vag_block(const int16_t *pcm, uint8_t flags, int max_f,
                             int32_t *s1_io, int32_t *s2_io, uint8_t *dst)
{
    const int32_t orig_s1 = *s1_io;
    const int32_t orig_s2 = *s2_io;

    int best_f = 0;
    int best_shift = 0;
    uint64_t best_err = 0xFFFFFFFFFFFFFFFFULL;
    int8_t best_nib[28];
    int32_t best_s1 = orig_s1;
    int32_t best_s2 = orig_s2;

    /* Evaluate Sony VAG predictor filters (0..max_f-1) and pick lowest squared error */
    for (int f = 0; f < max_f; f++) {
        const int32_t c0 = k_vag_f0[f];
        const int32_t c1 = k_vag_f1[f];

        /* Pass 1: find max residual magnitude to pick optimal shift 0..12 */
        int32_t s1 = orig_s1;
        int32_t s2 = orig_s2;
        int32_t max_abs = 0;
        for (int i = 0; i < 28; i++) {
            int32_t pred = (s1 * c0 + s2 * c1 + 32) >> 6;
            int32_t diff = (int32_t)pcm[i] - pred;
            int32_t ad = (diff < 0) ? -diff : diff;
            if (ad > max_abs) max_abs = ad;
            s2 = s1;
            s1 = (int32_t)pcm[i];
        }

        /* VAG decode: sample = pred + ((nibble << 12) >> shift).
         * Max representable magnitude for shift s is (7 << (12 - s)).
         * Test `base_shift` and up to 2 wider shifts (`base_shift - 1`, `- 2`)
         * because closed-loop quantized (s1, s2) residuals can exceed open-loop
         * residuals on high-Q filters 2..4 and otherwise slope-overload clip. */
        int base_shift = 12;
        while (base_shift > 0 && max_abs > (7 << (12 - base_shift))) {
            base_shift--;
        }

        int min_shift = base_shift - 2;
        if (min_shift < 0) min_shift = 0;

        for (int shift = base_shift; shift >= min_shift; shift--) {
            /* Pass 2: closed-loop quantization using exact SPU2 decoder arithmetic */
            s1 = orig_s1;
            s2 = orig_s2;
            uint64_t err = 0;
            int8_t nib[28];
            int clipped = 0;
            const int32_t half_step = (shift < 12) ? (1 << (11 - shift)) : 0;
            for (int i = 0; i < 28; i++) {
                int32_t pred = (s1 * c0 + s2 * c1 + 32) >> 6;
                int32_t diff = (int32_t)pcm[i] - pred;
                int32_t q;
                if (shift < 12) {
                    q = (diff >= 0) ? ((diff + half_step) >> (12 - shift))
                                    : -((-diff + half_step) >> (12 - shift));
                } else {
                    q = diff;
                }
                if (q >  7) { q =  7; clipped = 1; }
                if (q < -8) { q = -8; clipped = 1; }
                nib[i] = (int8_t)q;

                /* Exact SPU2 reconstruction */
                int32_t delta = (int32_t)(int16_t)((uint16_t)(q & 0xFFFF) << 12) >> shift;
                int32_t recon = pred + delta;
                if (recon >  32767) recon =  32767;
                if (recon < -32768) recon = -32768;

                int64_t e = (int64_t)pcm[i] - (int64_t)recon;
                err += (uint64_t)(e * e);

                s2 = s1;
                s1 = recon;
            }

            if (err < best_err) {
                best_err = err;
                best_f = f;
                best_shift = shift;
                best_s1 = s1;
                best_s2 = s2;
                memcpy(best_nib, nib, 28);
                if (err == 0) break;
            }
            /* If no nibble saturated at this shift, wider shifts cannot reduce clipping */
            if (!clipped) break;
        }
        if (best_err == 0) break;
    }

    dst[0] = (uint8_t)((best_f << 4) | (best_shift & 0x0F));
    dst[1] = flags;
    for (int i = 0; i < 14; i++) {
        uint8_t lo = (uint8_t)(best_nib[i * 2 + 0] & 0x0F);
        uint8_t hi = (uint8_t)(best_nib[i * 2 + 1] & 0x0F);
        dst[2 + i] = lo | (uint8_t)(hi << 4);
    }

    *s1_io = best_s1;
    *s2_io = best_s2;
}

/* Scratch PCM buffer for transcoding (up to 64K samples = 128 KiB, ~3 sec @ 22kHz) */
#define MAX_TRANSCODE_SAMPLES 65536u
static int16_t s_pcm_decode[MAX_TRANSCODE_SAMPLES];
static int16_t s_pcm_aligned[MAX_TRANSCODE_SAMPLES];

uint32_t n64_vadpcm_to_vag(const n64_spu2_wave_t *wave,
                           const uint8_t *raw_in, uint32_t raw_len,
                           uint8_t *vag_out, uint32_t vag_cap,
                           uint32_t *out_loop_offset,
                           float *out_pitch_scale)
{
    if (out_loop_offset) *out_loop_offset = 0;
    if (out_pitch_scale) *out_pitch_scale = 1.0f;
    if (!wave || !raw_in || raw_len == 0 || !vag_out || vag_cap < 64u) return 0;

    uint32_t n_pcm = 0;
    if (wave->type == N64_SPU2_WAVE_ADPCM) {
        n_pcm = decode_vadpcm(raw_in, raw_len, wave->book,
                              wave->book_order, wave->book_npredictors,
                              s_pcm_decode, MAX_TRANSCODE_SAMPLES);
    } else if (wave->type == N64_SPU2_WAVE_RAW16) {
        n_pcm = decode_raw16(raw_in, raw_len, s_pcm_decode, MAX_TRANSCODE_SAMPLES);
    } else {
        return 0;
    }
    if (n_pcm == 0) return 0;

    int has_loop = (wave->loop_count != 0 &&
                    wave->loop_start < n_pcm &&
                    wave->loop_end > wave->loop_start);

    /* Unroll small finite loops (1..16 jump-backs = 2..17 total passes) into an
     * exact one-shot when they fit. Reserve 4 VAG blocks: lead-in + fade-out +
     * zero-settle + silent loop park. */
    if (has_loop && wave->loop_count <= 16u) {
        uint32_t lstart = wave->loop_start;
        uint32_t lend   = (wave->loop_end <= n_pcm) ? wave->loop_end : n_pcm;
        uint32_t llen   = lend - lstart;
        uint32_t tail   = (n_pcm > lend) ? (n_pcm - lend) : 0u;
        uint32_t total_reps = wave->loop_count + 1u;
        uint32_t max_os = ((vag_cap / 16u) > 4u) ? (((vag_cap / 16u) - 4u) * 28u) : 0u;
        if (max_os > MAX_TRANSCODE_SAMPLES - 56u) max_os = MAX_TRANSCODE_SAMPLES - 56u;
        uint64_t expanded = (uint64_t)lstart + (uint64_t)total_reps * (uint64_t)llen + (uint64_t)tail;
        if (llen > 0 && expanded <= (uint64_t)max_os) {
            uint32_t wpos = 0;
            memcpy(s_pcm_aligned + wpos, s_pcm_decode, lstart * sizeof(int16_t));
            wpos += lstart;
            for (uint32_t r = 0; r < total_reps; r++) {
                memcpy(s_pcm_aligned + wpos, s_pcm_decode + lstart, llen * sizeof(int16_t));
                wpos += llen;
            }
            if (tail > 0) {
                memcpy(s_pcm_aligned + wpos, s_pcm_decode + lend, tail * sizeof(int16_t));
                wpos += tail;
            }
            memcpy(s_pcm_decode, s_pcm_aligned, wpos * sizeof(int16_t));
            n_pcm = wpos;
            has_loop = 0;
        }
    }

    uint32_t total_samples = 0;
    uint32_t loop_start_block = 0;

    if (has_loop) {
        uint32_t lstart = wave->loop_start;
        uint32_t lend   = (wave->loop_end <= n_pcm) ? wave->loop_end : n_pcm;
        uint32_t llen   = lend - lstart;

        /* Pad leading zeros so loop_start lands on an exact 28-sample VAG boundary.
         * Reserve 1 block at offset 0 for Sony SPU2's mandatory 16B zero lead-in. */
        uint32_t lead_pad = (28u - (lstart % 28u)) % 28u;
        uint32_t max_vag_blocks = (vag_cap / 16u) - 1u;
        uint32_t max_out_samples = max_vag_blocks * 28u;
        if (max_out_samples > MAX_TRANSCODE_SAMPLES) max_out_samples = MAX_TRANSCODE_SAMPLES;

        /* Pick loop unroll factor k (1..28) that best aligns k*llen to 28 samples.
         * Only unroll k > 1 when (k * llen) <= 3360 samples (~150 ms): for longer
         * loops, 1x phase-continuous resampling to 28 samples shifts pitch by
         * < 0.4% (< 7 cents) while keeping SPU2 Sound RAM usage compact so full
         * SFX + music banks stay resident without mid-song cache eviction. */
        uint32_t best_k = 1;
        uint32_t best_rem = 28;
        for (uint32_t k = 1; k <= 28; k++) {
            if (k > 1 && (k * llen) > 3360u) break;
            uint32_t need = lead_pad + lstart + k * llen;
            if (need + 28u > max_out_samples) break;
            uint32_t rem = (k * llen) % 28u;
            uint32_t dist = (rem <= 14u) ? rem : (28u - rem);
            if (dist < best_rem) {
                best_rem = dist;
                best_k = k;
                if (dist == 0) break;
            }
        }

        uint32_t pre_len = lead_pad + lstart;
        if (pre_len + best_k * llen > max_out_samples) {
            /* Clamp safely if extraordinarily long */
            best_k = 1;
            if (pre_len + llen > max_out_samples) {
                llen = (max_out_samples > pre_len) ? (max_out_samples - pre_len) : 0;
            }
        }
        if (llen == 0) return 0;

        if (lead_pad > 0) memset(s_pcm_aligned, 0, lead_pad * sizeof(int16_t));
        memcpy(s_pcm_aligned + lead_pad, s_pcm_decode, lstart * sizeof(int16_t));

        uint32_t wpos = pre_len;
        uint32_t raw_loop_total = best_k * llen;
        if ((raw_loop_total % 28u) == 0) {
            for (uint32_t k = 0; k < best_k; k++) {
                memcpy(s_pcm_aligned + wpos, s_pcm_decode + lstart, llen * sizeof(int16_t));
                wpos += llen;
            }
        } else {
            /* Phase-continuous linear resample of the unrolled loop to the nearest
             * multiple of 28 samples so loop wrap has zero phase discontinuity. */
            uint32_t target_len = ((raw_loop_total + 14u) / 28u) * 28u;
            if (target_len < 28u) target_len = 28u;
            if (pre_len + target_len > max_out_samples) {
                target_len = ((max_out_samples - pre_len) / 28u) * 28u;
            }
            if (target_len == 0) return 0;
            for (uint32_t i = 0; i < target_len; i++) {
                /* Map i in [0, target_len) -> pos in [0, raw_loop_total) */
                uint64_t num = (uint64_t)i * (uint64_t)raw_loop_total;
                uint32_t idx0 = (uint32_t)(num / target_len);
                uint32_t frac = (uint32_t)(((num % target_len) << 12) / target_len);
                uint32_t s0_idx = lstart + (idx0 % llen);
                uint32_t s1_idx = lstart + ((idx0 + 1u) % llen);
                int32_t a = s_pcm_decode[s0_idx];
                int32_t b = s_pcm_decode[s1_idx];
                s_pcm_aligned[wpos + i] = (int16_t)(a + (((b - a) * (int32_t)frac) >> 12));
            }
            if (out_pitch_scale && raw_loop_total > 0) {
                *out_pitch_scale = (float)target_len / (float)raw_loop_total;
            }
            wpos += target_len;
        }

        total_samples = wpos;
        loop_start_block = pre_len / 28u;

        /* Smoothly blend the last 16 samples of the loop toward the pre-loop
         * boundary samples (pre_len-16 .. pre_len-1) when pre_len >= 16 so both
         * Pass 1 (attack->loop) and Pass 2+ (loop->loop) share matching (s1, s2). */
        if (pre_len >= 16u && (total_samples - pre_len) >= 56u) {
            for (uint32_t i = 0; i < 16u; i++) {
                int32_t loop_s = s_pcm_aligned[total_samples - 16u + i];
                int32_t att_s  = s_pcm_aligned[pre_len - 16u + i];
                int32_t w_att  = (int32_t)(i + 1u); /* 1..16 / 16 */
                s_pcm_aligned[total_samples - 16u + i] =
                    (int16_t)(((16 - w_att) * loop_s + w_att * att_s) >> 4);
            }
        }
    } else {
        /* One-shot sample: smoothly ramp any non-zero tail to 0 over 28 samples
         * BEFORE padding to a 28-sample VAG block boundary, then park in a
         * silent looping end block (flags = 0x07) instead of flags = 0x01
         * (which triggers SPU2's instant ENVX=0 brick-wall mute).
         * Reserve 4 blocks: 16B zero lead-in + tail fade-out + zero-settle + silent loop park. */
        if ((vag_cap / 16u) <= 4u) return 0;
        uint32_t max_vag_blocks = (vag_cap / 16u) - 4u;
        uint32_t max_out_samples = max_vag_blocks * 28u;
        if (max_out_samples > MAX_TRANSCODE_SAMPLES - 56u) {
            max_out_samples = MAX_TRANSCODE_SAMPLES - 56u;
        }

        uint32_t copy_n = (n_pcm <= max_out_samples) ? n_pcm : max_out_samples;
        memcpy(s_pcm_aligned, s_pcm_decode, copy_n * sizeof(int16_t));

        int32_t last_s = (copy_n > 0) ? (int32_t)s_pcm_aligned[copy_n - 1u] : 0;
        if (last_s != 0) {
            for (uint32_t i = 0; i < 28u; i++) {
                s_pcm_aligned[copy_n + i] = (int16_t)((last_s * (int32_t)(27u - i)) / 28);
            }
            copy_n += 28u;
        }

        uint32_t rem = copy_n % 28u;
        if (rem != 0) {
            uint32_t pad = 28u - rem;
            memset(s_pcm_aligned + copy_n, 0, pad * sizeof(int16_t));
            copy_n += pad;
        }
        total_samples = copy_n;
    }

    uint32_t nblocks = total_samples / 28u;
    if (nblocks == 0) return 0;

    int32_t s1 = 0, s2 = 0;
    uint8_t *out_p = vag_out;

    /* Prepend Sony SPU/SPU2 mandatory 16-byte all-zero lead-in block (filter=0,
     * shift=0, flags=0, 28 zero samples). On real PS2 SPU2 silicon, KON does NOT
     * clear the voice's previous ADPCM predictor history (s1, s2) or 4-tap
     * Gaussian interpolator ring (g[-3..-1]); this filter-0 zero block flushes
     * both to exact digital 0 before sample 0 of the waveform is decoded, and
     * ensures LOOP_START is never placed at block 0 (SSA). */
    memset(out_p, 0, 16);
    out_p += 16;

    for (uint32_t b = 0; b < nblocks; b++) {
        uint8_t flags = 0;
        if (has_loop) {
            if (b >= loop_start_block) {
                flags |= VAG_FLAG_LOOP;
            }
            if (b == loop_start_block) {
                flags |= VAG_FLAG_LOOP_START;
            }
            if (b == nblocks - 1u) {
                flags |= VAG_FLAG_LOOP_END;
            }
        }
        /* Force filter 0 (c0=0, c1=0) on every loop_start_block so first-pass
         * decoding (after pre-loop attack) and wrapped decoding (after loop_end)
         * reconstruct bit-identical PCM regardless of prior (s1, s2) history. */
        int max_f = (has_loop && b == loop_start_block) ? 1 : 5;
        encode_vag_block(s_pcm_aligned + b * 28u, flags, max_f, &s1, &s2, out_p);
        out_p += 16;
    }

    if (!has_loop) {
        /* Append 2 silent blocks: 1 filter-0 zero-settle block + 1 silent self-looping
         * park block (flags = LOOP_START | LOOP | LOOP_END = 0x07, filter = 0) so the
         * voice outputs exact digital 0 without triggering SPU2's flags=0x01 hard mute. */
        int16_t zero_pcm[28];
        memset(zero_pcm, 0, sizeof(zero_pcm));
        encode_vag_block(zero_pcm, 0, 1, &s1, &s2, out_p);
        out_p += 16;

        uint32_t park_off = (uint32_t)(out_p - vag_out);
        memset(out_p, 0, 16);
        out_p[1] = VAG_FLAG_LOOP_START | VAG_FLAG_LOOP | VAG_FLAG_LOOP_END;
        out_p += 16;
        if (out_loop_offset) *out_loop_offset = park_off;
    } else if (out_loop_offset) {
        *out_loop_offset = (loop_start_block + 1u) * 16u;
    }

    return (uint32_t)(out_p - vag_out);
}
