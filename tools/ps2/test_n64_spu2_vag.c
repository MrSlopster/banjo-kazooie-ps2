/*
 * Host-side regression test for src/ps2/n64_spu2/vadpcm_to_vag.c
 *
 * Build & run (with ASan + UBSan):
 *   gcc -O2 -Wall -Wextra -fsanitize=address,undefined \
 *       -Isrc/ps2/n64_spu2 tools/ps2/test_n64_spu2_vag.c \
 *       src/ps2/n64_spu2/vadpcm_to_vag.c -lm -o /tmp/test_n64_spu2_vag
 *   /tmp/test_n64_spu2_vag baserom.us.v10.z64
 *
 * Verifies:
 *   1. Every unique wave in BK sound banks 0 & 1 transcodes cleanly.
 *   2. Block 0 is Sony's 16-byte all-zero lead-in, yielding identical output
 *      regardless of dirty prior SPU2 ADPCM (s1, s2) predictor state.
 *   3. Every looped wave (all 71 shipped BK loops) reconstructs bit-identical
 *      PCM on Pass 1 (after attack) vs. Pass 2+ (after loop-end wrap).
 *   4. Extreme full-range ADPCM book coefficients are UBSan-clean.
 *   5. Unsupported predictor orders, finite-loop unrolling, and tight vag_cap
 *      guards behave safely.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "n64_spu2.h"

static int range_ok(size_t off, size_t len, size_t total) {
    return off <= total && len <= total - off;
}

static uint32_t rd32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static const int32_t k_f0[5] = { 0,  60, 115,  98, 122 };
static const int32_t k_f1[5] = { 0,   0, -52, -55, -60 };

static uint32_t decode_vag_stream(const uint8_t *vag, uint32_t vag_len,
                                  int32_t init_s1, int32_t init_s2,
                                  int16_t *out, uint32_t max_out, int max_loops)
{
    int32_t s1 = init_s1, s2 = init_s2;
    uint32_t pos = 0, loop_addr = 0, out_n = 0;
    int loops = 0;
    while (pos + 16u <= vag_len && out_n + 28u <= max_out) {
        uint8_t hdr = vag[pos];
        uint8_t flg = vag[pos + 1];
        int f = (hdr >> 4) & 0x0F;
        int sh = hdr & 0x0F;
        if (f > 4) f = 0;
        if (sh > 12) sh = 9;
        if (flg & 0x04) loop_addr = pos;

        for (int i = 0; i < 28; i++) {
            uint8_t b = vag[pos + 2 + (i >> 1)];
            int nib = (i & 1) ? ((int8_t)(b & 0xF0) >> 4) : ((int8_t)((b & 0x0F) << 4) >> 4);
            int32_t delta = (int32_t)(int16_t)((uint16_t)(nib & 0xFFFF) << 12) >> sh;
            int32_t pred  = (s1 * k_f0[f] + s2 * k_f1[f] + 32) >> 6;
            int32_t s     = pred + delta;
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            out[out_n++] = (int16_t)s;
            s2 = s1;
            s1 = s;
        }
        pos += 16u;
        if (flg & 0x01) {
            if ((flg & 0x02) && loops < max_loops) {
                pos = loop_addr;
                loops++;
            } else {
                break;
            }
        }
    }
    return out_n;
}

typedef struct { uint32_t base, len, lstart, lend, lcnt; } SeenWave;
static SeenWave seen[1024];
static int n_seen = 0;

static int is_seen(uint32_t base, uint32_t len, uint32_t ls, uint32_t le, uint32_t lc) {
    for (int i = 0; i < n_seen; i++) {
        if (seen[i].base == base && seen[i].len == len &&
            seen[i].lstart == ls && seen[i].lend == le && seen[i].lcnt == lc) return 1;
    }
    if (n_seen < 1024) seen[n_seen++] = (SeenWave){base, len, ls, le, lc};
    return 0;
}

int main(int argc, char **argv) {
    const char *rom_path = (argc > 1) ? argv[1] : "baserom.us.v10.z64";
    static uint8_t vag[128 * 1024];
    static int16_t pcm_clean[131072], pcm_d1[131072], pcm_d2[131072];
    static int16_t book_buf[256];
    int failures = 0;

    /* 1. Synthetic unit tests (always run even without ROM) */
    {
        /* Extreme full-range ADPCM book test (must be UBSan-clean) */
        int16_t ext_book[16];
        for (int i = 0; i < 16; i++) ext_book[i] = (i & 1) ? -32768 : 32767;
        uint8_t ext_in[18];
        ext_in[0] = 0xC0;
        memset(ext_in + 1, 0x88, 8);
        ext_in[9] = 0xC0;
        memset(ext_in + 10, 0x77, 8);
        n64_spu2_wave_t ew = {0};
        ew.type = N64_SPU2_WAVE_ADPCM;
        ew.byte_len = sizeof(ext_in);
        ew.book = ext_book;
        ew.book_order = 2;
        ew.book_npredictors = 1;
        if (n64_vadpcm_to_vag(&ew, ext_in, sizeof(ext_in), vag, sizeof(vag), NULL, NULL) == 0) {
            printf("FAIL: extreme ADPCM book wave failed to transcode\n");
            failures++;
        }

        /* Unsupported predictor order=3 rejected */
        n64_spu2_wave_t bad = {0};
        bad.type = N64_SPU2_WAVE_ADPCM;
        bad.book_order = 3;
        bad.book_npredictors = 1;
        bad.book = book_buf;
        bad.byte_len = 18;
        uint8_t dummy[32] = {0};
        if (n64_vadpcm_to_vag(&bad, dummy, 18, vag, sizeof(vag), NULL, NULL) != 0) {
            printf("FAIL: order=3 was not rejected\n");
            failures++;
        }

        /* Finite loop unrolling + one-shot 64-byte vag_cap safety */
        uint8_t raw_be[128];
        for (int i = 0; i < 64; i++) {
            int16_t s = (int16_t)(i * 200);
            raw_be[i * 2] = (uint8_t)(s >> 8);
            raw_be[i * 2 + 1] = (uint8_t)(s & 0xFF);
        }
        n64_spu2_wave_t fin = {0};
        fin.type = N64_SPU2_WAVE_RAW16;
        fin.byte_len = sizeof(raw_be);
        fin.loop_start = 10;
        fin.loop_end = 30;
        fin.loop_count = 3;
        uint32_t flbyte = 0;
        uint32_t fvlen = n64_vadpcm_to_vag(&fin, raw_be, sizeof(raw_be), vag, sizeof(vag), &flbyte, NULL);
        if (fvlen != 144u || flbyte != fvlen - 16u || vag[flbyte + 1] != 0x07) {
            printf("FAIL: finite loop unroll fvlen=%u flbyte=%u flg=0x%02x\n", fvlen, flbyte, vag[flbyte + 1]);
            failures++;
        }
        fin.loop_count = 0;
        if (n64_vadpcm_to_vag(&fin, raw_be, sizeof(raw_be), vag, 64u, &flbyte, NULL) != 0) {
            printf("FAIL: 64-byte one-shot vag_cap did not return 0\n");
            failures++;
        }
    }

    /* 2. Full ROM sound-bank scan (467 unique waves, 71 loops in BK US v1.0) */
    FILE *fp = fopen(rom_path, "rb");
    if (!fp) {
        printf("NOTE: ROM '%s' not found; ran synthetic tests only (failures=%d)\n", rom_path, failures);
        return failures ? 1 : 0;
    }
    fseek(fp, 0, SEEK_END);
    long rsz_l = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (rsz_l <= 0) {
        printf("FAIL: invalid ROM size %ld\n", rsz_l);
        fclose(fp);
        return 1;
    }
    size_t rsz = (size_t)rsz_l;
    uint8_t *rom = (uint8_t *)malloc(rsz);
    if (!rom || fread(rom, 1, rsz, fp) != rsz) {
        perror("read rom");
        fclose(fp);
        free(rom);
        return 1;
    }
    fclose(fp);

    const uint32_t ctls[2] = { 0xD846C0u, 0xEA3EB0u };
    const uint32_t tbls[2] = { 0xD954B0u, 0xEADE60u };

    uint32_t total_vag = 0, bank_vag[2] = {0, 0};
    int total_waves = 0, total_loops = 0, loop_mismatches = 0;
    float max_pdiff = 0.0f;

    for (int b = 0; b < 2; b++) {
        if (!range_ok(ctls[b], 8u, rsz) || !range_ok(tbls[b], 1u, rsz)) {
            printf("FAIL: ROM truncated before bank %d header\n", b);
            failures++;
            continue;
        }
        size_t ctl_base = ctls[b];
        size_t ctl_avail = rsz - ctl_base;
        const uint8_t *ctl = rom + ctl_base;
        uint32_t bank_off = rd32(ctl + 4);
        if (!range_ok(bank_off, 12u, ctl_avail)) {
            printf("FAIL: bank %d offset out of bounds\n", b);
            failures++;
            continue;
        }
        const uint8_t *bank = ctl + bank_off;
        uint16_t inst_cnt = rd16(bank + 0);
        if (!range_ok((size_t)bank_off + 12u, (size_t)inst_cnt * 4u, ctl_avail)) {
            printf("FAIL: bank %d instrument table out of bounds\n", b);
            failures++;
            continue;
        }
        for (uint16_t ii = 0; ii < inst_cnt; ii++) {
            uint32_t ioff = rd32(bank + 12 + ii * 4);
            if (!ioff) continue;
            if (!range_ok(ioff, 16u, ctl_avail)) {
                printf("FAIL: bank %d inst %u offset out of bounds\n", b, ii);
                failures++;
                continue;
            }
            const uint8_t *inst = ctl + ioff;
            uint16_t snd_cnt = rd16(inst + 14);
            if (!range_ok((size_t)ioff + 16u, (size_t)snd_cnt * 4u, ctl_avail)) {
                printf("FAIL: bank %d inst %u sound table out of bounds\n", b, ii);
                failures++;
                continue;
            }
            for (uint16_t si = 0; si < snd_cnt; si++) {
                uint32_t soff = rd32(inst + 16 + si * 4);
                if (!soff) continue;
                if (!range_ok(soff, 12u, ctl_avail)) {
                    printf("FAIL: bank %d snd %u offset out of bounds\n", b, si);
                    failures++;
                    continue;
                }
                const uint8_t *snd = ctl + soff;
                uint32_t woff = rd32(snd + 8);
                if (!woff) continue;
                if (!range_ok(woff, 20u, ctl_avail)) {
                    printf("FAIL: bank %d wave header out of bounds\n", b);
                    failures++;
                    continue;
                }
                const uint8_t *wt = ctl + woff;
                uint32_t wrel  = rd32(wt + 0);
                uint32_t wlen  = rd32(wt + 4);
                if (wrel > rsz || tbls[b] > rsz - wrel || !range_ok((size_t)tbls[b] + wrel, wlen, rsz)) {
                    printf("FAIL: bank %d wave payload out of bounds\n", b);
                    failures++;
                    continue;
                }
                uint32_t wbase = tbls[b] + wrel;
                uint8_t  wtype = wt[8];
                uint32_t loff  = rd32(wt + 12);
                uint32_t boff  = rd32(wt + 16);

                uint32_t ls = 0, le = 0, lc = 0;
                if (loff) {
                    if (!range_ok(loff, 12u, ctl_avail)) {
                        printf("FAIL: wave 0x%x loop header out of bounds\n", wbase);
                        failures++;
                        continue;
                    }
                    const uint8_t *lp = ctl + loff;
                    ls = rd32(lp + 0);
                    le = rd32(lp + 4);
                    lc = rd32(lp + 8);
                }
                if (is_seen(wbase, wlen, ls, le, lc)) continue;
                total_waves++;

                n64_spu2_wave_t w = {0};
                w.rom_base   = wbase;
                w.byte_len   = wlen;
                w.type       = (wtype == 1) ? N64_SPU2_WAVE_RAW16 : N64_SPU2_WAVE_ADPCM;
                w.loop_start = ls;
                w.loop_end   = le;
                w.loop_count = lc;
                if (wtype == 0 && boff) {
                    if (!range_ok(boff, 8u, ctl_avail)) {
                        printf("FAIL: wave 0x%x book header out of bounds\n", wbase);
                        failures++;
                        continue;
                    }
                    const uint8_t *bk = ctl + boff;
                    w.book_order       = (int32_t)rd32(bk + 0);
                    w.book_npredictors = (int32_t)rd32(bk + 4);
                    int n = (w.book_order > 0 && w.book_npredictors > 0)
                            ? (w.book_order * w.book_npredictors * 8) : 0;
                    if (n > 256) n = 256;
                    if (!range_ok((size_t)boff + 8u, (size_t)n * 2u, ctl_avail)) {
                        printf("FAIL: wave 0x%x book payload out of bounds\n", wbase);
                        failures++;
                        continue;
                    }
                    for (int k = 0; k < n; k++) book_buf[k] = (int16_t)rd16(bk + 8 + k * 2);
                    w.book = book_buf;
                }

                uint32_t lbyte = 0;
                float pscale = 1.0f;
                uint32_t vlen = n64_vadpcm_to_vag(&w, rom + wbase, wlen, vag, sizeof(vag), &lbyte, &pscale);
                if (vlen == 0 || (vlen & 15u) != 0) {
                    printf("FAIL: wave 0x%x vlen=%u\n", wbase, vlen);
                    failures++;
                    continue;
                }
                uint32_t aligned = (vlen + 63u) & ~63u;
                total_vag += aligned;
                bank_vag[b] += aligned;
                float pdiff = fabsf(pscale - 1.0f);
                if (pdiff > max_pdiff) max_pdiff = pdiff;

                for (int k = 0; k < 16; k++) {
                    if (vag[k] != 0) {
                        printf("FAIL: wave 0x%x block 0 byte %d = 0x%02x\n", wbase, k, vag[k]);
                        failures++;
                        break;
                    }
                }
                if (lbyte >= vlen || !(vag[lbyte + 1] & 0x04)) {
                    printf("FAIL: wave 0x%x lbyte=%u missing LOOP_START\n", wbase, lbyte);
                    failures++;
                }

                uint32_t n0 = decode_vag_stream(vag, vlen, 0, 0, pcm_clean, 131072, 2);
                uint32_t n1 = decode_vag_stream(vag, vlen, 32767, -32768, pcm_d1, 131072, 2);
                uint32_t n2 = decode_vag_stream(vag, vlen, -32768, 32767, pcm_d2, 131072, 2);
                if (n0 != n1 || n0 != n2 || memcmp(pcm_clean, pcm_d1, n0 * 2) != 0 ||
                    memcmp(pcm_clean, pcm_d2, n0 * 2) != 0) {
                    printf("FAIL: dirty history mismatch on wave 0x%x\n", wbase);
                    failures++;
                }
                for (int k = 0; k < 28; k++) {
                    if (pcm_d1[k] != 0 || pcm_d2[k] != 0) {
                        printf("FAIL: non-zero lead-in sample %d on wave 0x%x\n", k, wbase);
                        failures++;
                        break;
                    }
                }

                if (lc != 0) {
                    total_loops++;
                    uint32_t loop_start_samp = (lbyte / 16u) * 28u;
                    uint32_t loop_body_samps = ((vlen - lbyte) / 16u) * 28u;
                    if (loop_start_samp + 2u * loop_body_samps > n0) {
                        printf("FAIL: loop decode too short on wave 0x%x\n", wbase);
                        failures++;
                    } else {
                        int max_diff = 0;
                        for (uint32_t s = 0; s < loop_body_samps; s++) {
                            int d = abs((int)pcm_clean[loop_start_samp + s] -
                                        (int)pcm_clean[loop_start_samp + loop_body_samps + s]);
                            if (d > max_diff) max_diff = d;
                        }
                        if (max_diff != 0) {
                            printf("FAIL: loop pass-1 vs wrap mismatch on wave 0x%x (max_err=%d)\n",
                                   wbase, max_diff);
                            loop_mismatches++;
                            failures++;
                        }
                    }
                }
            }
        }
    }

    if (total_waves != 467 || total_loops != 71) {
        printf("FAIL: unexpected BK wave/loop count (got %d waves, %d loops; expected 467, 71)\n",
               total_waves, total_loops);
        failures++;
    }

    printf("TESTED %d unique waves (%d loops, %d pass1-vs-wrap diffs): failures=%d, total_vag=%u KiB (bank0=%u KiB, bank1=%u KiB), max_pitch_comp=%.4f%% (%.2f cents)\n",
           total_waves, total_loops, loop_mismatches, failures, total_vag / 1024u, bank_vag[0] / 1024u, bank_vag[1] / 1024u,
           max_pdiff * 100.0f, 1200.0f * log2f(1.0f + max_pdiff));
    free(rom);
    return failures ? 1 : 0;
}
