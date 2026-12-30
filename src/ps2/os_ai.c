/* PS2 shim: AI (audio interface) -> PS2 SPU2 via audsrv + libultra globals.
 * Signatures per lib/ultralib/include/PR/os_ai.h.
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdint.h>
#include <delaythread.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <audsrv.h>
#include "ps2_prof.h"

extern unsigned char ps2_libsd_irx[];
extern unsigned char ps2_libsd_irx_end[];
extern unsigned char ps2_audsrv_irx[];
extern unsigned char ps2_audsrv_irx_end[];

extern void ps2_sif_lock(void);
extern int  ps2_sif_trylock(void);
extern void ps2_sif_unlock(void);
#ifdef TARGET_PS2_SPU2
extern int  ps2_spu2_has_failed(void);
#endif

#define AUDSRV_MAX_INIT_ATTEMPTS 5

static int s_audsrv_ready = 0;
static int s_audsrv_inited = 0;
static int s_audsrv_failed = 0;
static int s_audsrv_attempts = 0;
static int s_audsrv_retry_cooldown = 0;
static int s_audsrv_sd_loaded = 0;
static int s_audsrv_as_loaded = 0;
static int s_audsrv_freq = 22050;
static unsigned int s_ai_buffers_sent = 0;

static int ps2_audsrv_snap_freq(unsigned int freq) {
    if (freq <= 11500) return 11025;
    if (freq <= 16000) return 12000;
    if (freq <= 23000) return 22050;
    if (freq <= 28000) return 24000;
    if (freq <= 38000) return 32000;
    if (freq <= 46000) return 44100;
    return 48000;
}

static void ps2_audsrv_schedule_retry_or_latch(int permanent) {
    if (permanent || s_audsrv_attempts >= AUDSRV_MAX_INIT_ATTEMPTS) {
        s_audsrv_failed = 1;
        s_audsrv_retry_cooldown = 0;
    } else {
        /* Exponential backoff in audio-buffer calls: 30, 60, 120, 240 (~0.5s..4s) */
        s_audsrv_retry_cooldown = 30 << (s_audsrv_attempts - 1);
    }
}

static void ps2_audsrv_try_init(unsigned int freq) {
    if (s_audsrv_ready || s_audsrv_failed) return;
    if (s_audsrv_retry_cooldown > 0) {
        s_audsrv_retry_cooldown--;
        return;
    }

    s_audsrv_attempts++;
    SifInitRpc(0);
    SifLoadFileInit();
    sbv_patch_enable_lmb();
    int ret = 0;
    int id_sd = 0;
    int id_as = 0;
    if (!s_audsrv_sd_loaded) {
        id_sd = SifExecModuleBuffer(
            ps2_libsd_irx, (u32)(ps2_libsd_irx_end - ps2_libsd_irx), 0, NULL, &ret);
        if (id_sd >= 0) s_audsrv_sd_loaded = 1;
    }
    if (!s_audsrv_as_loaded) {
        id_as = SifExecModuleBuffer(
            ps2_audsrv_irx, (u32)(ps2_audsrv_irx_end - ps2_audsrv_irx), 0, NULL, &ret);
        if (id_as >= 0) s_audsrv_as_loaded = 1;
    }

    if (!s_audsrv_inited) {
        int err = audsrv_init();
        if (err != 0) {
            int sdk_err = audsrv_get_error();
            /* In ps2sdk libaudsrv, cd0.server is private and cleared only on IOP
             * reboot: if sceSifBindRpc succeeded before CreateSema or AUDSRV_INIT
             * failed, a subsequent audsrv_init() would short-circuit and return 0!
             * Only AUDSRV_ERR_RPC_FAILED (pre-bind failure) is safely retryable. */
            int perm = (sdk_err != AUDSRV_ERR_RPC_FAILED);
            printf("ps2ai: audsrv_init failed (%d, sdk=%d, attempt %d/%d, sd=%d as=%d)\n",
                   err, sdk_err, s_audsrv_attempts, AUDSRV_MAX_INIT_ATTEMPTS, id_sd, id_as);
            ps2_audsrv_schedule_retry_or_latch(perm);
            return;
        }
        s_audsrv_inited = 1;
    }

    struct audsrv_fmt_t fmt;
    fmt.freq = ps2_audsrv_snap_freq(freq);
    fmt.bits = 16;
    fmt.channels = 2;
    int err = audsrv_set_format(&fmt);
    if (err != 0) {
        int perm = (err == AUDSRV_ERR_FORMAT_NOT_SUPPORTED || err == AUDSRV_ERR_ARGS);
        printf("ps2ai: audsrv_set_format(%dHz) failed (%d, attempt %d/%d)\n",
               fmt.freq, err, s_audsrv_attempts, AUDSRV_MAX_INIT_ATTEMPTS);
        ps2_audsrv_schedule_retry_or_latch(perm);
        return;
    }
    audsrv_set_volume(MAX_VOLUME);
    s_audsrv_freq = fmt.freq;
    s_audsrv_ready = 1;
    s_audsrv_retry_cooldown = 0;
    printf("ps2ai: audsrv ready (%dHz 16-bit stereo, sd=%d as=%d)\n",
           s_audsrv_freq, id_sd, id_as);
}

int osAiSetFrequency(unsigned int freq) {
#ifdef TARGET_PS2_SPU2
    s_audsrv_freq = ps2_audsrv_snap_freq(freq);
    printf("ps2ai: osAiSetFrequency(%u) -> %dHz (SPU2 HW synth)\n", freq, s_audsrv_freq);
    return s_audsrv_freq;
#else
    int snapped = ps2_audsrv_snap_freq(freq);
    printf("ps2ai: osAiSetFrequency(%u)\n", freq);
    if (s_audsrv_ready) {
        if (snapped != s_audsrv_freq) {
            struct audsrv_fmt_t fmt;
            fmt.freq = snapped;
            fmt.bits = 16;
            fmt.channels = 2;
            ps2_sif_lock();
            int err = audsrv_set_format(&fmt);
            ps2_sif_unlock();
            if (err == 0) {
                s_audsrv_freq = snapped;
            }
        }
        return s_audsrv_freq;
    }
    s_audsrv_freq = snapped;
    ps2_audsrv_try_init((unsigned int)snapped);
    return s_audsrv_freq;
#endif
}

static void ps2_audsrv_recover_play(const char *buf, int size) {
    /* Reset audsrv stream and write the full buffer without silently dropping
     * any tail bytes if the ring's initial free space is smaller than size. */
    struct audsrv_fmt_t fmt;
    fmt.freq = s_audsrv_freq;
    fmt.bits = 16;
    fmt.channels = 2;
    audsrv_set_format(&fmt);
    if (size <= 3100) {
        /* Prime ~18ms of silence when the full frame still fits in the initial 4700B window */
        static const char s_silence[1600];
        audsrv_play_audio(s_silence, sizeof(s_silence));
    }
    int off = 0;
    for (int tries = 0; off < size && tries < 8; tries++) {
        int sent = audsrv_play_audio(buf + off, size - off);
        if (sent > 0) {
            off += sent;
        } else {
            DelayThread(2000);
        }
    }
}

int osAiSetNextBuffer(void *buf, unsigned int size) {
#ifdef TARGET_PS2_SPU2
    if (!ps2_spu2_has_failed()) {
        (void)buf;
        (void)size;
        return 0;
    }
#endif
    if (!s_audsrv_ready && !s_audsrv_failed) {
        ps2_sif_lock();
        ps2_audsrv_try_init((unsigned int)s_audsrv_freq);
        ps2_sif_unlock();
    }
    if (!s_audsrv_ready || buf == NULL || size == 0) {
        return 0;
    }
    unsigned int t0, t1;
    __asm__ __volatile__("mfc0 %0, $9" : "=r"(t0));
    ps2_sif_lock();
    /* Work around ps2sdk audsrv_available() returning 0 when writepos == readpos
     * (empty underrun), AND audsrv_queued() wrapping to ~9200..9400 on underrun:
     * reset the audsrv stream on both q_before >= 8800 (underrun wrap) and
     * (sent <= 0 && q_before == 0) so sound never drops or stalls. */
    int q_before = audsrv_queued();
    int waited = 0;
    if (q_before >= 8800) {
        ps2_audsrv_recover_play((const char *)buf, (int)size);
        waited = 1;
    } else if (q_before < 6600) {
        int sent = audsrv_play_audio((const char *)buf, (int)size);
        if (sent <= 0 && q_before == 0) {
            ps2_audsrv_recover_play((const char *)buf, (int)size);
            waited = 1;
        } else if (sent > 0 && sent < (int)size) {
            /* Write any remaining tail bytes rather than silently truncating */
            int off = sent;
            for (int tries = 0; off < (int)size && tries < 6; tries++) {
                DelayThread(2000);
                int s2 = audsrv_play_audio((const char *)buf + off, (int)size - off);
                if (s2 > 0) off += s2;
            }
        }
    } else {
        waited = 1; /* count genuine burst overflow drop in telemetry */
    }
    int q = audsrv_queued();
    ps2_sif_unlock();
    __asm__ __volatile__("mfc0 %0, $9" : "=r"(t1));
    ps2_prof_note_ai_send(q, waited, t1 - t0);
    s_ai_buffers_sent++;
#if PS2_TRACE
    if (s_ai_buffers_sent == 1 || (s_ai_buffers_sent % 120) == 0) {
        const int16_t *pcm = (const int16_t *)buf;
        int peak = 0;
        unsigned int n = size / 2;
        for (unsigned int i = 0; i < n; i++) {
            int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
            if (v > peak) peak = v;
        }
        printf("ps2ai: streamed #%u (%u bytes, peak=%d, queued=%d avail=%d)\n",
               s_ai_buffers_sent, size, peak, q, avail);
    }
#endif
    return 0;
}

unsigned int osAiGetLength(void) {
#ifdef TARGET_PS2_SPU2
    if (!ps2_spu2_has_failed()) {
        return 0x380;
    }
#endif
    if (!s_audsrv_ready) {
        return 0x380;
    }
    if (!ps2_sif_trylock()) {
        return 0x380;
    }
    /* Report audsrv's real buffered depth minus a 2200-byte (~25ms) cushion
     * so BK's 312-sample (1248-byte) threshold targets ~3450..4800 bytes in
     * audsrv's ~9400-byte ring buffer. Treat underrun wrap (>=8800) as 0 so
     * BK never shrinks to sMinFrameSize while recovering from an underrun! */
    int raw = audsrv_queued();
    ps2_sif_unlock();
    if (raw >= 8800) return 0;
    int q = raw - 2200;
    return (q > 0) ? (unsigned int)q : 0;
}

/* libultra system data (os_system.h): */
unsigned int osCicId = 2;      /* retail CIC-NUS-6102 */
unsigned long long osClockRate = 46875000ULL; /* 3/4 of 62.5 MHz */
unsigned int osViClock = 15420375; /* NTSC VI dot clock, matches retail */
#endif
