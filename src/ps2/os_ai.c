/* PS2 shim: AI (audio interface) -> PS2 SPU2 via audsrv + libultra globals.
 * Signatures per lib/ultralib/include/PR/os_ai.h.
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdint.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <audsrv.h>

extern unsigned char ps2_libsd_irx[];
extern unsigned char ps2_libsd_irx_end[];
extern unsigned char ps2_audsrv_irx[];
extern unsigned char ps2_audsrv_irx_end[];

static int s_audsrv_ready = 0;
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

static void ps2_audsrv_init_once(unsigned int freq) {
    if (s_audsrv_ready) return;

    SifInitRpc(0);
    SifLoadFileInit();
    sbv_patch_enable_lmb();
    int ret = 0;
    int id_sd = SifExecModuleBuffer(
        ps2_libsd_irx, (u32)(ps2_libsd_irx_end - ps2_libsd_irx), 0, NULL, &ret);
    int id_as = SifExecModuleBuffer(
        ps2_audsrv_irx, (u32)(ps2_audsrv_irx_end - ps2_audsrv_irx), 0, NULL, &ret);

    int err = audsrv_init();
    if (err != 0) {
        printf("ps2ai: audsrv_init failed (%d, sd=%d as=%d)\n", err, id_sd, id_as);
        return;
    }

    struct audsrv_fmt_t fmt;
    fmt.freq = ps2_audsrv_snap_freq(freq);
    fmt.bits = 16;
    fmt.channels = 2;
    err = audsrv_set_format(&fmt);
    if (err != 0) {
        printf("ps2ai: audsrv_set_format(%dHz) failed (%d)\n", fmt.freq, err);
        return;
    }
    audsrv_set_volume(MAX_VOLUME);
    s_audsrv_freq = fmt.freq;
    s_audsrv_ready = 1;
    printf("ps2ai: audsrv ready (%dHz 16-bit stereo, sd=%d as=%d)\n",
           s_audsrv_freq, id_sd, id_as);
}

int osAiSetFrequency(unsigned int freq) {
    printf("ps2ai: osAiSetFrequency(%u)\n", freq);
    ps2_audsrv_init_once(freq);
    return s_audsrv_freq;
}

int osAiSetNextBuffer(void *buf, unsigned int size) {
    if (!s_audsrv_ready || buf == NULL || size == 0) {
        return 0;
    }
    /* Non-blocking push: drop if audsrv ring buffer is already full so the
     * audio thread never stalls the main game loop. */
    int avail = audsrv_available();
    if (avail >= (int)size) {
        audsrv_play_audio((const char *)buf, (int)size);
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
                   s_ai_buffers_sent, size, peak, audsrv_queued(), avail);
        }
#endif
    }
    return 0;
}

unsigned int osAiGetLength(void) {
    return 0x380; /* steady half-buffer queue depth for N64 frame_samples pacing */
}

/* libultra system data (os_system.h): */
unsigned int osCicId = 2;      /* retail CIC-NUS-6102 */
unsigned long long osClockRate = 46875000ULL; /* 3/4 of 62.5 MHz */
unsigned int osViClock = 15420375; /* NTSC VI dot clock, matches retail */
#endif
