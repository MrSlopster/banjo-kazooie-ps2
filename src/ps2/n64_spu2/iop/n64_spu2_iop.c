/*
 * n64_spu2_iop.c — Minimal, BIOS-safe IOP RPC server & 1 kHz envelope engine for n64_spu2.
 *
 * Returns MODULE_RESIDENT_END (0) so it loads cleanly on every PS2 BIOS
 * (unlike ps2sdk's sdrdrv.irx which returns MODULE_REMOVABLE_END = 2 and
 * crashes retail ROM0 Module_Manager).
 *
 * Runs a lightweight 1 kHz (1 ms) linear volume interpolator across active
 * ramping voices so 30/60 Hz N64 audio frames have zero volume-staircase clicks
 * with only 1 SIF RPC per frame.
 */
#include "irx_imports.h"

IRX_ID("n64_spu2_iop", 1, 1);

#define N64_SPU2_RPC_ID       0x53505532 /* "SPU2" */
#define N64_SPU2_CMD_INIT     1
#define N64_SPU2_CMD_BATCH    2
#define N64_SPU2_CMD_UPLOAD   3
#define N64_SPU2_CMD_SHUTDOWN 4

/* Custom batch funcs:
 *   0x8100 | hw_voice_idx (0..47): entry = ticks_ms (0=imm), value = voll | (volr << 16)
 *   0x8200 | hw_voice_idx (0..47): cancel IOP ramp & write HW 48kHz VOLL/VOLR sweep (`entry`)
 *   0x8300:                        DelayThread(value) in microseconds */
#define N64_SPU2_BATCH_VOL_BASE   0x8100u
#define N64_SPU2_BATCH_SWEEP_BASE 0x8200u
#define N64_SPU2_BATCH_DELAY_US   0x8300u

#define VAG_STAGE_BYTES  16384u
#define RPC_BUF_BYTES    4112u  /* 16-byte header + up to 512 sceSdBatch (4096B) */
#define SPU2_SRAM_BASE   0x005040u
#define SPU2_SRAM_1CORE  0x1E0000u
#define SPU2_SRAM_2CORE  0x1C0000u

typedef struct {
    s32 cur_l;       /* 16.16 fixed-point live VOLL */
    s32 cur_r;       /* 16.16 fixed-point live VOLR */
    s32 step_l;      /* 16.16 fixed-point delta per 1 ms tick */
    s32 step_r;      /* 16.16 fixed-point delta per 1 ms tick */
    s32 tgt_l;       /* 16.16 fixed-point target VOLL */
    s32 tgt_r;       /* 16.16 fixed-point target VOLR */
    u32 rem_ticks;   /* remaining 1 ms ticks (0 = idle) */
    u8  hw_sweeping; /* 1 while SPU2 HW exponential decrease sweep owns VOLL/R */
} IopVoiceRamp;

static SifRpcDataQueue_t s_qd;
static SifRpcServerData_t s_sd;
static u8  s_rpc_buf[RPC_BUF_BYTES]     __attribute__((aligned(16)));
static u8  s_vag_stage[VAG_STAGE_BYTES] __attribute__((aligned(16)));
static u32 s_ret_buf[4]                 __attribute__((aligned(16)));

static int          s_hw_sema = -1;
static u32          s_sram_limit = SPU2_SRAM_2CORE;
static IopVoiceRamp s_ramps[48];
static volatile u32 s_ramp_active[2] = { 0, 0 };

static void spu2_ramp_thread(void *arg) {
    (void)arg;
    while (1) {
        DelayThread(1000); /* 1 ms = 1000 Hz smooth volume de-zipper & envelope */
        if ((s_ramp_active[0] | s_ramp_active[1]) == 0) continue;

        WaitSema(s_hw_sema);
        for (int c = 0; c < 2; c++) {
            u32 mask = s_ramp_active[c];
            if (!mask) continue;
            for (int ch = 0; ch < 24 && mask; ch++) {
                u32 bit = 1u << ch;
                if (!(mask & bit)) continue;
                mask &= ~bit;

                IopVoiceRamp *r = &s_ramps[c * 24 + ch];
                if (r->rem_ticks <= 1u) {
                    r->cur_l     = r->tgt_l;
                    r->cur_r     = r->tgt_r;
                    r->rem_ticks = 0;
                    s_ramp_active[c] &= ~bit;
                } else {
                    r->cur_l += r->step_l;
                    r->cur_r += r->step_r;
                    r->rem_ticks--;
                }
                s32 vl = r->cur_l >> 16;
                s32 vr = r->cur_r >> 16;
                if (vl < 0) vl = 0; else if (vl > 0x3FFF) vl = 0x3FFF;
                if (vr < 0) vr = 0; else if (vr > 0x3FFF) vr = 0x3FFF;
                u16 vc = (u16)SD_VOICE(c, ch);
                sceSdSetParam(vc | SD_VPARAM_VOLL, (u16)vl);
                sceSdSetParam(vc | SD_VPARAM_VOLR, (u16)vr);
            }
        }
        SignalSema(s_hw_sema);
    }
}

static void *spu2_rpc_handler(int fno, void *buf, int size) {
    u32 *args = (u32 *)buf;
    s_ret_buf[0] = 0;
    s_ret_buf[1] = 0;
    s_ret_buf[2] = 0;
    s_ret_buf[3] = 0;

    if (!buf || size < 0) {
        s_ret_buf[0] = 0xFFFFFFFFu;
        s_ret_buf[2] = 0xFFFFFFFFu;
        return s_ret_buf;
    }

    switch (fno) {
        case N64_SPU2_CMD_INIT: {
            if (size < 12) {
                s_ret_buf[2] = 0xFFFFFFFFu;
                break;
            }
            int num_cores  = (int)args[0];
            int reverb_en  = (int)args[1];
            int rev_depth  = (int)args[2];
            if (num_cores < 1) num_cores = 1;
            if (num_cores > 2) num_cores = 2;

            WaitSema(s_hw_sema);
            s_sram_limit = (num_cores == 2 && reverb_en) ? SPU2_SRAM_2CORE : SPU2_SRAM_1CORE;
            s_ramp_active[0] = 0;
            s_ramp_active[1] = 0;
            memset(s_ramps, 0, sizeof(s_ramps));

            sceSdInit(0);
            for (int c = 0; c < 2; c++) {
                /* SPU2 ATTR bit 14 (SD_MUTE) is active-low: 1 = unmuted, 0 = muted! */
                sceSdSetCoreAttr(c | SD_CORE_MUTE_ENABLE, 1);
                sceSdSetParam(c | SD_PARAM_MMIX, (c == 0) ? 0x0FC0 : 0x0FFC);
                sceSdSetParam(c | SD_PARAM_MVOLL, 0x3FFF);
                sceSdSetParam(c | SD_PARAM_MVOLR, 0x3FFF);
                sceSdSetParam(c | SD_PARAM_AVOLL, (c == 1) ? 0x7FFF : 0);
                sceSdSetParam(c | SD_PARAM_AVOLR, (c == 1) ? 0x7FFF : 0);
                sceSdSetParam(c | SD_PARAM_EVOLL, 0);
                sceSdSetParam(c | SD_PARAM_EVOLR, 0);
                sceSdSetSwitch(c | SD_SWITCH_KOFF, 0x00FFFFFF);
                sceSdSetSwitch(c | SD_SWITCH_VMIXL, 0x00FFFFFF);
                sceSdSetSwitch(c | SD_SWITCH_VMIXR, 0x00FFFFFF);
                sceSdSetSwitch(c | SD_SWITCH_VMIXEL, 0);
                sceSdSetSwitch(c | SD_SWITCH_VMIXER, 0);
                for (int v = 0; v < 24; v++) {
                    u16 vc = (u16)SD_VOICE(c, v);
                    sceSdSetParam(vc | SD_VPARAM_VOLL, 0);
                    sceSdSetParam(vc | SD_VPARAM_VOLR, 0);
                    /* Fast click-free attack (~0.76ms), infinite sustain, smooth ~10.7ms tau exp release */
                    sceSdSetParam(vc | SD_VPARAM_ADSR1, SD_SET_ADSR1(SD_ADSR_AR_LINEARi, 0x10, 0, 0xF));
                    sceSdSetParam(vc | SD_VPARAM_ADSR2, SD_SET_ADSR2(SD_ADSR_SR_LINEARi, 0x7F, SD_ADSR_RR_EXPd, 0x08));
                }
            }
            if (reverb_en) {
                if (rev_depth <= 0 || rev_depth > 0x7FFF) rev_depth = 0x2000;
                for (int c = 0; c < num_cores; c++) {
                    u32 eea = (c == 0) ? 0x1FFFFFu : 0x1DFFFFu;
                    sceSdEffectAttr attr;
                    memset(&attr, 0, sizeof(attr));
                    attr.core    = c;
                    attr.mode    = SD_EFFECT_MODE_HALL | SD_EFFECT_MODE_CLEAR;
                    attr.depth_L = (short)rev_depth;
                    attr.depth_R = (short)rev_depth;
                    sceSdSetCoreAttr(c | SD_CORE_EFFECT_ENABLE, 0);
                    sceSdSetAddr(c | SD_ADDR_EEA, eea);
                    sceSdSetEffectAttr(c, &attr);
                    sceSdClearEffectWorkArea(c, 0, SD_EFFECT_MODE_HALL);
                    sceSdVoiceTransStatus(0, 1);
                    sceSdSetParam(c | SD_PARAM_EVOLL, (u16)rev_depth);
                    sceSdSetParam(c | SD_PARAM_EVOLR, (u16)rev_depth);
                    sceSdSetCoreAttr(c | SD_CORE_EFFECT_ENABLE, 1);
                }
            }
            SignalSema(s_hw_sema);

            /* Return IOP staging buffer address, size, and OK status (0) to EE */
            s_ret_buf[0] = (u32)(void *)s_vag_stage;
            s_ret_buf[1] = VAG_STAGE_BYTES;
            s_ret_buf[2] = 0;
            break;
        }
        case N64_SPU2_CMD_BATCH: {
            if (size < 16 || (u32)size > RPC_BUF_BYTES) {
                s_ret_buf[0] = 0xFFFFFFFFu;
                break;
            }
            u32 count = args[0];
            u32 max_cmds = ((u32)size - 16u) / (u32)sizeof(sceSdBatch);
            if (count > 512u || count > max_cmds) {
                s_ret_buf[0] = 0xFFFFFFFFu;
                break;
            }
            if (count > 0) {
                sceSdBatch *cmds = (sceSdBatch *)((u8 *)buf + 16);
                u32 koff_seen[2] = { 0, 0 };

                WaitSema(s_hw_sema);
                for (u32 i = 0; i < count; i++) {
                    u16 fn  = cmds[i].func;
                    u16 ent = cmds[i].entry;
                    u32 val = cmds[i].value;

                    if ((fn & 0xFF00u) == N64_SPU2_BATCH_VOL_BASE) {
                        u32 idx = fn & 0xFFu;
                        if (idx < 48u) {
                            int c   = (int)(idx / 24u);
                            int ch  = (int)(idx % 24u);
                            u32 bit = 1u << ch;
                            u16 vl  = (u16)(val & 0x3FFFu);
                            u16 vr  = (u16)((val >> 16) & 0x3FFFu);
                            s32 tl  = (s32)vl << 16;
                            s32 tr  = (s32)vr << 16;
                            IopVoiceRamp *r = &s_ramps[idx];

                            if (ent == 0) {
                                r->cur_l       = tl;
                                r->cur_r       = tr;
                                r->tgt_l       = tl;
                                r->tgt_r       = tr;
                                r->step_l      = 0;
                                r->step_r      = 0;
                                r->rem_ticks   = 0;
                                r->hw_sweeping = 0;
                                s_ramp_active[c] &= ~bit;
                                u16 vc = (u16)SD_VOICE(c, ch);
                                sceSdSetParam(vc | SD_VPARAM_VOLL, vl);
                                sceSdSetParam(vc | SD_VPARAM_VOLR, vr);
                            } else {
                                if (r->hw_sweeping) {
                                    /* Read actual live SPU2 hardware sweep level so a positive
                                     * ramp arriving mid-sweep starts cleanly without dipping. */
                                    u16 vc = (u16)SD_VOICE(c, ch);
                                    s32 live_l = (s32)(s16)sceSdGetParam(vc | SD_VPARAM_VOLXL) >> 1;
                                    s32 live_r = (s32)(s16)sceSdGetParam(vc | SD_VPARAM_VOLXR) >> 1;
                                    if (live_l < 0) live_l = 0; else if (live_l > 0x3FFF) live_l = 0x3FFF;
                                    if (live_r < 0) live_r = 0; else if (live_r > 0x3FFF) live_r = 0x3FFF;
                                    r->cur_l       = live_l << 16;
                                    r->cur_r       = live_r << 16;
                                    r->hw_sweeping = 0;
                                    sceSdSetParam(vc | SD_VPARAM_VOLL, (u16)live_l);
                                    sceSdSetParam(vc | SD_VPARAM_VOLR, (u16)live_r);
                                }
                                r->tgt_l = tl;
                                r->tgt_r = tr;
                                if (r->cur_l == tl && r->cur_r == tr) {
                                    r->step_l    = 0;
                                    r->step_r    = 0;
                                    r->rem_ticks = 0;
                                    s_ramp_active[c] &= ~bit;
                                } else {
                                    r->step_l    = (tl - r->cur_l) / (s32)ent;
                                    r->step_r    = (tr - r->cur_r) / (s32)ent;
                                    r->rem_ticks = (u32)ent;
                                    s_ramp_active[c] |= bit;
                                }
                            }
                        }
                    } else if ((fn & 0xFF00u) == N64_SPU2_BATCH_SWEEP_BASE) {
                        u32 idx = fn & 0xFFu;
                        if (idx < 48u) {
                            int c   = (int)(idx / 24u);
                            int ch  = (int)(idx % 24u);
                            u32 bit = 1u << ch;
                            s_ramp_active[c] &= ~bit;
                            s_ramps[idx].rem_ticks   = 0;
                            s_ramps[idx].hw_sweeping = 1;
                            s_ramps[idx].tgt_l       = 0;
                            s_ramps[idx].tgt_r       = 0;
                            u16 vc = (u16)SD_VOICE(c, ch);
                            sceSdSetParam(vc | SD_VPARAM_VOLL, ent);
                            sceSdSetParam(vc | SD_VPARAM_VOLR, ent);
                        }
                    } else if (fn == N64_SPU2_BATCH_DELAY_US) {
                        if (val > 0 && val <= 1000u) {
                            DelayThread((int)val);
                        }
                    } else if (fn == SD_BATCH_SETPARAM) {
                        sceSdSetParam(ent, (u16)val);
                    } else if (fn == SD_BATCH_SETSWITCH) {
                        int c  = ent & 1;
                        u16 sw = (u16)(ent & ~1u);
                        if (sw == SD_SWITCH_KOFF) {
                            u32 m = val & 0x00FFFFFFu;
                            koff_seen[c] |= m;
                            s_ramp_active[c] &= ~m;
                            for (int ch = 0; ch < 24 && m; ch++) {
                                if (m & (1u << ch)) {
                                    s_ramps[c * 24 + ch].rem_ticks   = 0;
                                    s_ramps[c * 24 + ch].hw_sweeping = 0;
                                    m &= ~(1u << ch);
                                }
                            }
                        } else if (sw == SD_SWITCH_KON) {
                            if (koff_seen[c] & val) {
                                DelayThread(50);
                            }
                        }
                        sceSdSetSwitch(ent, val);
                    } else if (fn == SD_BATCH_SETADDR) {
                        sceSdSetAddr(ent, val);
                    }
                }
                SignalSema(s_hw_sema);
                s_ret_buf[0] = count;
            }
            break;
        }
        case N64_SPU2_CMD_UPLOAD: {
            if (size < 8) {
                s_ret_buf[0] = 0xFFFFFFFFu;
                break;
            }
            u32 spu_addr = args[0];
            u32 nbytes   = args[1];
            if (nbytes == 0 || nbytes > VAG_STAGE_BYTES ||
                (nbytes & 15u) != 0 || (spu_addr & 15u) != 0 ||
                spu_addr < SPU2_SRAM_BASE || spu_addr >= s_sram_limit ||
                nbytes > (s_sram_limit - spu_addr)) {
                s_ret_buf[0] = 0xFFFFFFFFu;
                break;
            }
            WaitSema(s_hw_sema);
            int trc = sceSdVoiceTrans(0, SD_TRANS_MODE_DMA | SD_TRANS_WRITE,
                                      s_vag_stage, (u32 *)spu_addr, nbytes);
            if (trc >= 0) {
                sceSdVoiceTransStatus(0, 1);
            }
            SignalSema(s_hw_sema);
            s_ret_buf[0] = (trc >= 0) ? 0u : 0xFFFFFFFFu;
            break;
        }
        case N64_SPU2_CMD_SHUTDOWN: {
            WaitSema(s_hw_sema);
            s_ramp_active[0] = 0;
            s_ramp_active[1] = 0;
            memset(s_ramps, 0, sizeof(s_ramps));
            sceSdSetSwitch(0 | SD_SWITCH_KOFF, 0x00FFFFFF);
            sceSdSetSwitch(1 | SD_SWITCH_KOFF, 0x00FFFFFF);
            SignalSema(s_hw_sema);
            s_ret_buf[0] = 0;
            break;
        }
        default:
            break;
    }
    return s_ret_buf;
}

static void spu2_rpc_thread(void *arg) {
    (void)arg;
    sceSifInitRpc(0);
    sceSifSetRpcQueue(&s_qd, GetThreadId());
    sceSifRegisterRpc(&s_sd, N64_SPU2_RPC_ID, spu2_rpc_handler, s_rpc_buf, NULL, NULL, &s_qd);
    sceSifRpcLoop(&s_qd);
}

int _start(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    iop_sema_t sem;
    sem.attr    = 0;
    sem.option  = 0;
    sem.initial = 1;
    sem.max     = 1;
    s_hw_sema = CreateSema(&sem);
    if (s_hw_sema < 0) return MODULE_NO_RESIDENT_END;

    iop_thread_t th_ramp;
    th_ramp.attr      = TH_C;
    th_ramp.option    = 0;
    th_ramp.thread    = spu2_ramp_thread;
    th_ramp.stacksize = 2048;
    th_ramp.priority  = 22;
    int tid_ramp = CreateThread(&th_ramp);
    if (tid_ramp <= 0) return MODULE_NO_RESIDENT_END;

    iop_thread_t th_rpc;
    th_rpc.attr      = TH_C;
    th_rpc.option    = 0;
    th_rpc.thread    = spu2_rpc_thread;
    th_rpc.stacksize = 4096;
    th_rpc.priority  = 24;
    int tid_rpc = CreateThread(&th_rpc);
    if (tid_rpc <= 0) return MODULE_NO_RESIDENT_END;

    StartThread(tid_ramp, NULL);
    StartThread(tid_rpc, NULL);
    Kprintf("n64_spu2_iop: ready (RPC 0x%08x, 1kHz env)\n", N64_SPU2_RPC_ID);
    return MODULE_RESIDENT_END;
}
