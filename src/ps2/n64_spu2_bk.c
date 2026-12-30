/*
 * n64_spu2_bk.c — Banjo-Kazooie n_audio bridge to the reusable n64_spu2 library.
 *
 * Hooks n_alAudioFrame() after the ALPlayer (seqplayer/csplayer/sndplayer) loop
 * has queued ALParam updates onto each N_PVoice, drains those params directly
 * into n64_spu2, and skips RSP Acmd generation + software mixing completely.
 */
#if defined(TARGET_PS2) && defined(TARGET_PS2_SPU2)

#include <ultra64.h>
#include "../core1/n_audio/n_synth.h"
#include "n64_spu2/n64_spu2.h"

extern unsigned char ps2_libsd_irx[];
extern unsigned char ps2_libsd_irx_end[];
extern unsigned char ps2_n64_spu2_irx[];
extern unsigned char ps2_n64_spu2_irx_end[];

extern void osPiRawStartDma(int dir, unsigned int devaddr, void *dram_addr, unsigned int size);
extern void ps2_sif_lock(void);
extern void ps2_sif_unlock(void);

static void bk_spu2_rom_read(uint32_t rom_addr, void *dst, uint32_t size) {
    osPiRawStartDma(0, rom_addr, dst, size);
}

/* 0 = not initialized, 1 = active, -1 = permanently failed (fall back to software) */
static int s_spu2_init_state = 0;

int ps2_spu2_is_active(void) {
    return (s_spu2_init_state == 1 && n64_spu2_is_ready()) ? 1 : 0;
}

int ps2_spu2_has_failed(void) {
    return (s_spu2_init_state < 0) ? 1 : 0;
}

static int bk_spu2_ensure_init(void) {
    if (s_spu2_init_state != 0) {
        return (s_spu2_init_state == 1 && n64_spu2_is_ready()) ? 1 : 0;
    }

    n64_spu2_config_t cfg;
    cfg.sample_rate    = (n_syn && n_syn->outputRate > 0) ? (int)n_syn->outputRate : 22050;
    cfg.max_voices     = (n_syn && n_syn->numPVoices > 0 && n_syn->numPVoices <= N64_SPU2_MAX_VOICES)
                         ? (int)n_syn->numPVoices : 24;
    cfg.enable_reverb  = 1;
    cfg.reverb_depth   = 0x1600;
    cfg.rom_read       = bk_spu2_rom_read;
    cfg.sif_lock       = ps2_sif_lock;
    cfg.sif_unlock     = ps2_sif_unlock;
    cfg.libsd_irx      = ps2_libsd_irx;
    cfg.libsd_irx_size = (uint32_t)(ps2_libsd_irx_end - ps2_libsd_irx);
    cfg.spu2_irx       = ps2_n64_spu2_irx;
    cfg.spu2_irx_size  = (uint32_t)(ps2_n64_spu2_irx_end - ps2_n64_spu2_irx);

    if (n64_spu2_init(&cfg) == 0) {
        s_spu2_init_state = 1;
        return 1;
    }
    s_spu2_init_state = -1;
    return 0;
}

static void al_wave_to_spu2(const ALWaveTable *w, n64_spu2_wave_t *out) {
    out->rom_base         = (uint32_t)(uintptr_t)w->base;
    out->byte_len         = (w->len > 0) ? (uint32_t)w->len : 0u;
    out->type             = (w->type == AL_RAW16_WAVE) ? N64_SPU2_WAVE_RAW16 : N64_SPU2_WAVE_ADPCM;
    out->book_order       = 0;
    out->book_npredictors = 0;
    out->book             = NULL;
    out->loop_start       = 0;
    out->loop_end         = 0;
    out->loop_count       = 0;
    out->loop_state       = NULL;

    if (w->type == AL_ADPCM_WAVE) {
        if (w->waveInfo.adpcmWave.book) {
            out->book_order       = w->waveInfo.adpcmWave.book->order;
            out->book_npredictors = w->waveInfo.adpcmWave.book->npredictors;
            out->book             = w->waveInfo.adpcmWave.book->book;
        }
        if (w->waveInfo.adpcmWave.loop) {
            out->loop_start = w->waveInfo.adpcmWave.loop->start;
            out->loop_end   = w->waveInfo.adpcmWave.loop->end;
            out->loop_count = w->waveInfo.adpcmWave.loop->count;
            out->loop_state = w->waveInfo.adpcmWave.loop->state;
        }
    } else if (w->type == AL_RAW16_WAVE) {
        if (w->waveInfo.rawWave.loop) {
            out->loop_start = w->waveInfo.rawWave.loop->start;
            out->loop_end   = w->waveInfo.rawWave.loop->end;
            out->loop_count = w->waveInfo.rawWave.loop->count;
        }
    }
}

static inline int32_t bk_samples_to_us(s32 samples) {
    if (samples <= 0 || !n_syn || n_syn->outputRate <= 0) return 0;
    return (int32_t)(((int64_t)samples * 1000000LL) / (int64_t)n_syn->outputRate);
}

int ps2_spu2_n_audio_frame(s32 outLen) {
    if (!n_syn || !n_syn->auxBus) return 0;
    if (!bk_spu2_ensure_init()) return 0;

    const s32 endSample = n_syn->curSamples + outLen;
    const s32 numV = n_syn->auxBus->sourceCount;

    for (s32 vid = 0; vid < numV; vid++) {
        N_PVoice *pv = n_syn->auxBus->sources[vid];
        if (!pv) continue;

        s32 v_cur = n_syn->curSamples;
        while (pv->em_ctrlList && pv->em_ctrlList->delta < endSample) {
            ALParam *p = pv->em_ctrlList;
            s32 dt_samples = p->delta - v_cur;
            if (dt_samples > 0) {
                n64_spu2_voice_step((int)vid, bk_samples_to_us(dt_samples));
                v_cur = p->delta;
            }
            pv->em_ctrlList = p->next;
            if (!pv->em_ctrlList) {
                pv->em_ctrlTail = NULL;
            }
            p->next = NULL;

            switch (p->type) {
                case AL_FILTER_START_VOICE_ALT: {
                    ALStartParamAlt *sp = (ALStartParamAlt *)p;
                    /* IMPORTANT: Do NOT zero pv->offset here! Matching n_env.c,
                     * pv->offset stays non-zero across a stolen voice's lifetime
                     * until AL_FILTER_FREE_VOICE so all subsequent ALParams on
                     * that stolen voice remain monotonically ordered in em_ctrlList. */
                    pv->em_motion = 1;
                    pv->em_volume = sp->volume;
                    pv->em_pan    = sp->pan;
                    pv->rs_ratio  = sp->pitch;
                    pv->rs_upitch = sp->unity ? 1 : 0;
                    pv->dc_table  = sp->wave;
                    if (sp->wave) {
                        n64_spu2_wave_t wdesc;
                        al_wave_to_spu2(sp->wave, &wdesc);
                        n64_spu2_voice_start((int)vid, &wdesc,
                                             sp->unity ? 1.0f : sp->pitch,
                                             sp->volume, (uint8_t)sp->pan, (uint8_t)sp->fxMix,
                                             bk_samples_to_us(sp->samples));
                        if (sp->unity) n64_spu2_voice_set_unity_pitch((int)vid);
                    }
                    break;
                }
                case AL_FILTER_START_VOICE: {
                    ALStartParam *sp = (ALStartParam *)p;
                    pv->em_motion = 1;
                    pv->rs_upitch = sp->unity ? 1 : 0;
                    pv->dc_table  = sp->wave;
                    if (sp->wave) {
                        n64_spu2_wave_t wdesc;
                        al_wave_to_spu2(sp->wave, &wdesc);
                        n64_spu2_voice_start((int)vid, &wdesc,
                                             sp->unity ? 1.0f : pv->rs_ratio,
                                             pv->em_volume, (uint8_t)pv->em_pan, 0, 0);
                        if (sp->unity) n64_spu2_voice_set_unity_pitch((int)vid);
                    }
                    break;
                }
                case AL_FILTER_STOP_VOICE:
                    pv->em_motion = 0;
                    pv->em_volume = 1;
                    n64_spu2_voice_stop((int)vid);
                    break;

                case AL_FILTER_FREE_VOICE: {
                    ALFreeParam *fp = (ALFreeParam *)p;
                    if (fp->pvoice) {
                        ((N_PVoice *)fp->pvoice)->offset = 0;
                        _n_freePVoice((N_PVoice *)fp->pvoice);
                    }
                    break;
                }

                case AL_FILTER_SET_VOLUME:
                    pv->em_volume = (s16)p->data.i;
                    n64_spu2_voice_set_vol((int)vid, (int16_t)p->data.i,
                                           bk_samples_to_us(p->moredata.i));
                    break;

                case AL_FILTER_SET_PAN:
                    pv->em_pan = (s16)p->data.i;
                    n64_spu2_voice_set_pan((int)vid, (uint8_t)p->data.i);
                    break;

                case AL_FILTER_SET_FXAMT:
                    n64_spu2_voice_set_fxmix((int)vid, (uint8_t)p->data.i);
                    break;

                case AL_FILTER_SET_PITCH: /* 7 */
                    pv->rs_ratio  = p->data.f;
                    pv->rs_upitch = 0;
                    n64_spu2_voice_set_pitch((int)vid, p->data.f);
                    break;

                case AL_FILTER_SET_UNITY_PITCH: /* 8 */
                    pv->rs_upitch = 1;
                    n64_spu2_voice_set_unity_pitch((int)vid);
                    break;

                case AL_FILTER_SET_WAVETABLE:
                    pv->dc_table = (ALWaveTable *)p->data.i;
                    break;

                default:
                    break;
            }

            __n_freeParam(p);
        }
        if (endSample > v_cur) {
            n64_spu2_voice_step((int)vid, bk_samples_to_us(endSample - v_cur));
        }
    }

    n64_spu2_frame_update(0);

    n_syn->curSamples += outLen;
    return 1;
}

#endif /* TARGET_PS2 && TARGET_PS2_SPU2 */
