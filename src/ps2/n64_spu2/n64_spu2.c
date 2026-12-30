/*
 * n64_spu2.c — Reusable N64 libultra / n_audio -> PS2 SPU2 Hardware Synthesizer
 *
 * Uses stock ps2sdk libsd.irx + tiny BIOS-safe n64_spu2.irx IOP RPC server.
 * Allocates all 48 physical SPU2 hardware voices (Core 0: 0..23, Core 1: 24..47)
 * via an LRU pool so rapid voice reuse never collides with a releasing channel.
 * All per-frame register updates (SSA, pitch, volume/ramps, 48 kHz sweeps,
 * reverb send, KOFF, KON) are packed into a single SIF RPC batch packet.
 */
#ifdef TARGET_PS2

#include "n64_spu2.h"

#include <string.h>
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <libsd-common.h>

#ifdef N64_SPU2_DEBUG
#include <stdio.h>
#define SPU2_LOG(...) printf(__VA_ARGS__)
#else
#define SPU2_LOG(...) ((void)0)
#endif

/* Direct SIF RPC client for our BIOS-safe n64_spu2.irx IOP server */
#define N64_SPU2_RPC_ID           0x53505532
#define N64_SPU2_CMD_INIT         1
#define N64_SPU2_CMD_BATCH        2
#define N64_SPU2_CMD_UPLOAD       3
#define N64_SPU2_CMD_SHUTDOWN     4

/* Custom batch funcs interpreted by n64_spu2_iop.c */
#define N64_SPU2_BATCH_VOL_BASE   0x8100u
#define N64_SPU2_BATCH_SWEEP_BASE 0x8200u
#define N64_SPU2_BATCH_DELAY_US   0x8300u

/* Minimum de-zipper ramp duration (ms) for live non-zero volume/pan changes */
#define N64_SPU2_DEZIPPER_MS      20u

#define SPU2_HW_VOICES            48

static SifRpcClientData_t s_spu2_cd __attribute__((aligned(64)));
static u32 s_rpc_req[4]             __attribute__((aligned(64)));
static u32 s_rpc_ret[4]             __attribute__((aligned(64)));

static int spu2_rpc_bind(void) {
    memset(&s_spu2_cd, 0, sizeof(s_spu2_cd));
    for (int tries = 0; tries < 2000; tries++) {
        if (sceSifBindRpc(&s_spu2_cd, N64_SPU2_RPC_ID, 0) < 0) return -1;
        if (s_spu2_cd.server != NULL) return 0;
        nopdelay();
    }
    return -1;
}

static void spu2_dma_to_iop(const void *eeaddr, u32 iopaddr, u32 size) {
    SifDmaTransfer_t dmat;
    dmat.src  = (void *)eeaddr;
    dmat.dest = (void *)(uintptr_t)iopaddr;
    dmat.size = size;
    dmat.attr = 0;
    int trid;
    while (!(trid = sceSifSetDma(&dmat, 1))) { }
    while (sceSifDmaStat(trid) >= 0) { }
}

/* ------------------------------------------------------------------
 * SPU2 Sound RAM layout (2 MiB total: 0x000000 .. 0x1FFFFF)
 *   0x000000 .. 0x00503F : SPU2 hardware reserved
 *   0x005040 .. 0x1BFFFF : 8-bank ring VAG sample cache (~1.77 MiB, 64B aligned)
 *   0x1C0000 .. 0x1DFFFF : Core 1 hardware reverb work area (128 KiB)
 *   0x1E0000 .. 0x1FFFFF : Core 0 hardware reverb work area (128 KiB)
 * ------------------------------------------------------------------ */
#define SPU2_SRAM_BASE      0x005040u
#define SPU2_SRAM_END_1CORE 0x1E0000u
#define SPU2_SRAM_END_2CORE 0x1C0000u
#define SPU2_NUM_BANKS      8u

#define VAG_CACHE_SLOTS     512u
#define VAG_HASH_SIZE       1024u /* power of 2 */
#define VAG_HASH_MASK       (VAG_HASH_SIZE - 1u)

#define MAX_VAG_BYTES       (128u * 1024u)
#define MAX_RAW_ROM_BYTES   (128u * 1024u)
#define MAX_BATCH_CMDS      512u

typedef struct {
    uint32_t rom_base;
    uint32_t byte_len;
    uint32_t loop_start;
    uint32_t loop_end;
    uint32_t loop_count;
    uint32_t book_hash;
    int32_t  book_order;
    int32_t  book_npredictors;
    uint32_t spu_addr;
    uint32_t loop_addr;
    uint32_t vag_bytes;
    uint32_t bank_gen;
    float    pitch_scale;
    uint8_t  type;
    uint8_t  bank;
    uint8_t  has_loop;
    int16_t  next; /* hash chain index, -1 = end */
} VagCacheEntry;

typedef struct {
    int8_t   hw_id;               /* 0..47 physical SPU2 voice, -1 = none */
    uint8_t  active;
    uint8_t  dirty_vol;
    uint8_t  dirty_pitch;
    uint8_t  dirty_start;
    uint8_t  dirty_fxmix;
    uint8_t  pending_kon;
    uint8_t  kon_zero_start;
    uint8_t  hw_sweeping_to_zero;
    uint8_t  fade_to_zero_rate;
    uint8_t  unity_pitch;
    uint8_t  pan;                 /* 0..127 */
    uint8_t  fxmix;               /* 0..127 */
    uint32_t spu_addr;
    uint32_t loop_addr;
    float    pitch;
    float    pitch_scale;
    float    cur_vol;             /* 0.0 .. 32767.0 */
    float    tgt_vol;
    float    frame_peak_vol;
    float    vol_step_per_us;
    int32_t  ramp_rem_us;
    int32_t  kon_defer_us;        /* deferred sub-frame step while pending_kon */
} Spu2Voice;

static int s_ready = 0;
static int s_sample_rate = 22050;
static int s_max_voices = 24;
static int s_num_cores = 2;
static int s_reverb_en = 1;
static n64_spu2_rom_read_fn s_rom_read = NULL;
static n64_spu2_lock_fn s_sif_lock = NULL;
static n64_spu2_lock_fn s_sif_unlock = NULL;

static u32 s_iop_vag_addr  = 0;
static u32 s_iop_vag_bytes = 16384u;

/* 8-bank ring SPU2 Sound RAM allocator */
static u32 s_bank_base[SPU2_NUM_BANKS];
static u32 s_bank_end[SPU2_NUM_BANKS];
static u32 s_bank_cur[SPU2_NUM_BANKS];
static u32 s_bank_gen[SPU2_NUM_BANKS];
static u32 s_active_bank = 0;
static u32 s_evict_count = 0;
static u32 s_sram_bytes_cached = 0;

/* VAG sample cache hash table */
static VagCacheEntry s_vag_pool[VAG_CACHE_SLOTS];
static uint32_t      s_vag_pool_used = 0;
static int16_t       s_vag_hash[VAG_HASH_SIZE];

typedef struct {
    u32        count;
    u32        pad[3];
    sceSdBatch cmds[MAX_BATCH_CMDS];
} BatchPacket;

static uint8_t     s_raw_buf[MAX_RAW_ROM_BYTES]   __attribute__((aligned(64)));
static uint8_t     s_vag_buf[MAX_VAG_BYTES + 64u] __attribute__((aligned(64)));
static BatchPacket s_batch_pkt                    __attribute__((aligned(64)));
static BatchPacket s_evict_pkt                    __attribute__((aligned(64)));

/* Logical voices (0 .. s_max_voices - 1) */
static Spu2Voice s_voices[N64_SPU2_MAX_VOICES];

/* Physical SPU2 hardware voice pool (0 .. 47 across Core 0 & Core 1) */
static int8_t   s_hw_owner[SPU2_HW_VOICES];
static uint8_t  s_hw_pending_kon[SPU2_HW_VOICES];
static uint8_t  s_hw_ever_used[SPU2_HW_VOICES];
static uint8_t  s_hw_live_bank[SPU2_HW_VOICES]; /* bank currently playing/releasing on HW */
static uint8_t  s_hw_kon_bank[SPU2_HW_VOICES];  /* bank queued for pending KON (0xFF if none) */
static uint32_t s_hw_koff_tick[SPU2_HW_VOICES];
static uint32_t s_lru_clock = 0;
static u32      s_pending_koff_mask[2] = { 0, 0 };

static u32      s_hw_vmixe[2]   = { 0, 0 };
static u32      s_last_vmixe[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };

static inline void sif_lock(void)   { if (s_sif_lock)   s_sif_lock(); }
static inline void sif_unlock(void) { if (s_sif_unlock) s_sif_unlock(); }

static uint32_t hash_adpcm_book(const n64_spu2_wave_t *w) {
    if (w->type != N64_SPU2_WAVE_ADPCM || !w->book ||
        w->book_order < 1 || w->book_order > 2 || w->book_npredictors < 1) {
        return 0;
    }
    int npred = (w->book_npredictors > 16) ? 16 : w->book_npredictors;
    int count = npred * w->book_order * 8;
    uint32_t h = 2166136261u;
    for (int i = 0; i < count; i++) {
        h ^= (uint16_t)w->book[i];
        h *= 16777619u;
    }
    return h;
}

static inline uint32_t vag_hash_key(const n64_spu2_wave_t *w, uint32_t book_hash) {
    uint32_t h = w->rom_base ^ (w->byte_len * 2654435761u);
    h ^= (w->loop_start * 2246822519u) ^ (w->loop_end * 3266489917u);
    h ^= (w->loop_count * 668265263u) ^ book_hash ^ ((uint32_t)w->type << 24);
    return (h ^ (h >> 10)) & VAG_HASH_MASK;
}

static void vag_cache_reset(void) {
    s_vag_pool_used = 0;
    for (uint32_t i = 0; i < VAG_HASH_SIZE; i++) {
        s_vag_hash[i] = -1;
    }
}

static void reset_logical_voice(Spu2Voice *v) {
    v->hw_id               = -1;
    v->active              = 0;
    v->dirty_vol           = 0;
    v->dirty_pitch         = 0;
    v->dirty_start         = 0;
    v->dirty_fxmix         = 0;
    v->pending_kon         = 0;
    v->kon_zero_start      = 0;
    v->hw_sweeping_to_zero = 0;
    v->fade_to_zero_rate   = 0;
    v->cur_vol             = 0.0f;
    v->tgt_vol             = 0.0f;
    v->vol_step_per_us     = 0.0f;
    v->ramp_rem_us         = 0;
    v->kon_defer_us        = 0;
    v->frame_peak_vol      = 0.0f;
}

/* Complete, unified cancellation of every physical/logical voice referencing
 * Sound RAM bank `b` BEFORE DMA overwrites that bank. Handles both channels
 * currently reading `b` (including channels reassigned with a pending KOFF)
 * and voices with a pending KON targeting `b`.
 * Returns 0 if protection completed (or no live voices used `b`), or -1 if
 * the synchronous IOP RPC failed (leaving EE state untouched so callers MUST
 * abort overwriting bank `b`). */
static int cancel_evicted_bank_sync(u32 b) {
    u32 cnt = 0;
    u32 koff[2] = { 0, 0 };
    u32 next_vmixe[2] = { s_hw_vmixe[0], s_hw_vmixe[1] };

    /* Phase 1: build eviction RPC packet without mutating EE voice/bank state */
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        int live_hit = (s_hw_live_bank[hw] == (uint8_t)b);
        int kon_hit  = (s_hw_pending_kon[hw] && s_hw_kon_bank[hw] == (uint8_t)b);
        if (!live_hit && !kon_hit) continue;

        int c   = hw / 24;
        int ch  = hw % 24;
        u32 bit = 1u << ch;

        if (live_hit) {
            s_evict_pkt.cmds[cnt].func  = (u16)(N64_SPU2_BATCH_VOL_BASE | (u16)hw);
            s_evict_pkt.cmds[cnt].entry = 0;
            s_evict_pkt.cmds[cnt].value = 0;
            cnt++;
            koff[c] |= bit;
            if (!s_hw_pending_kon[hw]) {
                next_vmixe[c] &= ~bit;
            }
        }
        if (kon_hit) {
            next_vmixe[c] &= ~bit;
        }
    }

    for (int c = 0; c < s_num_cores; c++) {
        if (koff[c]) {
            s_evict_pkt.cmds[cnt].func  = SD_BATCH_SETSWITCH;
            s_evict_pkt.cmds[cnt].entry = (u16)(c | SD_SWITCH_KOFF);
            s_evict_pkt.cmds[cnt].value = koff[c];
            cnt++;
        }
        if (s_reverb_en && next_vmixe[c] != s_last_vmixe[c]) {
            s_evict_pkt.cmds[cnt].func  = SD_BATCH_SETSWITCH;
            s_evict_pkt.cmds[cnt].entry = (u16)(c | SD_SWITCH_VMIXEL);
            s_evict_pkt.cmds[cnt].value = next_vmixe[c];
            cnt++;
            s_evict_pkt.cmds[cnt].func  = SD_BATCH_SETSWITCH;
            s_evict_pkt.cmds[cnt].entry = (u16)(c | SD_SWITCH_VMIXER);
            s_evict_pkt.cmds[cnt].value = next_vmixe[c];
            cnt++;
        }
    }

    if (cnt > 0) {
        s_evict_pkt.cmds[cnt].func  = N64_SPU2_BATCH_DELAY_US;
        s_evict_pkt.cmds[cnt].entry = 0;
        s_evict_pkt.cmds[cnt].value = 60u;
        cnt++;
        s_evict_pkt.count = cnt;
        u32 bytes = (16u + cnt * (u32)sizeof(sceSdBatch) + 15u) & ~15u;
        SyncDCache(&s_evict_pkt, (u8 *)&s_evict_pkt + bytes - 1u);
        sif_lock();
        int rc = sceSifCallRpc(&s_spu2_cd, N64_SPU2_CMD_BATCH, 0,
                               &s_evict_pkt, (int)bytes, s_rpc_ret, sizeof(s_rpc_ret), NULL, NULL);
        sif_unlock();
        if (rc < 0 || s_rpc_ret[0] != cnt) {
            SPU2_LOG("[spu2] eviction KOFF RPC failed for bank %u (rc=%d ret=%u/%u)\n",
                     (unsigned)b, rc, (unsigned)s_rpc_ret[0], (unsigned)cnt);
            return -1;
        }
    }

    /* Phase 2: RPC succeeded (or no live channels needed KOFF) — commit state */
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        int live_hit = (s_hw_live_bank[hw] == (uint8_t)b);
        int kon_hit  = (s_hw_pending_kon[hw] && s_hw_kon_bank[hw] == (uint8_t)b);
        if (!live_hit && !kon_hit) continue;

        int c   = hw / 24;
        int ch  = hw % 24;
        u32 bit = 1u << ch;

        if (live_hit) {
            s_hw_koff_tick[hw]      = ++s_lru_clock;
            s_pending_koff_mask[c] &= ~bit;
            s_hw_live_bank[hw]      = 0xFFu;
            /* Only detach the logical owner if it is NOT already reassigned to a
             * different bank's pending KON (which stays intact after old live KOFF). */
            if (!s_hw_pending_kon[hw]) {
                s_hw_vmixe[c] &= ~bit;
                int owner = s_hw_owner[hw];
                s_hw_owner[hw] = -1;
                if (owner >= 0 && owner < s_max_voices) {
                    reset_logical_voice(&s_voices[owner]);
                }
            }
        }

        if (kon_hit) {
            s_hw_pending_kon[hw] = 0;
            s_hw_kon_bank[hw]    = 0xFFu;
            s_hw_vmixe[c]       &= ~bit;
            int owner = s_hw_owner[hw];
            s_hw_owner[hw] = -1;
            if (owner >= 0 && owner < s_max_voices) {
                reset_logical_voice(&s_voices[owner]);
            }
        }
    }
    if (s_reverb_en) {
        for (int c = 0; c < s_num_cores; c++) {
            s_hw_vmixe[c]   = next_vmixe[c];
            s_last_vmixe[c] = next_vmixe[c];
        }
    }
    return 0;
}

/* Upload VAG bytes from EE RAM -> IOP static stage -> SPU2 Sound RAM (64B aligned) */
static int upload_vag_to_spu2(uint8_t *ee_vag, uint32_t bytes, uint32_t spu_addr) {
    uint32_t total_aligned = (bytes + 63u) & ~63u;
    if (total_aligned > bytes) {
        memset(ee_vag + bytes, 0, total_aligned - bytes);
    }
    uint32_t off = 0;
    while (off < total_aligned) {
        uint32_t chunk = total_aligned - off;
        if (chunk > s_iop_vag_bytes) chunk = s_iop_vag_bytes;
        uint32_t aligned = (chunk + 63u) & ~63u;

        SyncDCache((void *)(ee_vag + off), (void *)(ee_vag + off + aligned - 1u));
        sif_lock();
        spu2_dma_to_iop(ee_vag + off, s_iop_vag_addr, aligned);
        s_rpc_req[0] = spu_addr + off;
        s_rpc_req[1] = aligned;
        SyncDCache(s_rpc_req, (u8 *)s_rpc_req + sizeof(s_rpc_req) - 1u);
        int rc = sceSifCallRpc(&s_spu2_cd, N64_SPU2_CMD_UPLOAD, 0,
                               s_rpc_req, sizeof(s_rpc_req), s_rpc_ret, sizeof(s_rpc_ret), NULL, NULL);
        sif_unlock();
        if (rc < 0 || s_rpc_ret[0] != 0) {
            return -1;
        }
        off += aligned;
    }
    return 0;
}

/* Classify bank usage: 0 = completely idle, 1 = releasing only, 2 = active, 3 = pending KON */
static int bank_usage_tier(u32 b) {
    int tier = 0;
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        if (s_hw_pending_kon[hw] && s_hw_kon_bank[hw] == (uint8_t)b) return 3;
        if (s_hw_live_bank[hw] == (uint8_t)b) {
            if (s_hw_owner[hw] >= 0 && !s_hw_pending_kon[hw]) {
                if (tier < 2) tier = 2;
            } else if (tier < 1) {
                tier = 1;
            }
        }
    }
    return tier;
}

static u32 alloc_spu2_sram(uint32_t vag_len, u32 *out_bank) {
    uint32_t aligned_len = (vag_len + 63u) & ~63u;
    u32 b = s_active_bank;

    if (s_bank_cur[b] + aligned_len > s_bank_end[b]) {
        /* Pick the least-disruptive bank to roll over into, preferring empty or
         * completely idle banks and avoiding any bank with pending-KON voices. */
        int best_tier = 4;
        u32 best_b    = (b + 1u) % SPU2_NUM_BANKS;
        for (u32 step = 1; step < SPU2_NUM_BANKS; step++) {
            u32 cand = (b + step) % SPU2_NUM_BANKS;
            if (s_bank_base[cand] + aligned_len > s_bank_end[cand]) continue;
            int tier = bank_usage_tier(cand);
            /* Prefer never-filled banks first */
            if (s_bank_cur[cand] == s_bank_base[cand] && tier == 0) {
                best_b = cand;
                best_tier = -1;
                break;
            }
            if (tier < best_tier) {
                best_tier = tier;
                best_b = cand;
                if (tier == 0) break;
            }
        }
        b = best_b;
        if (s_bank_cur[b] != s_bank_base[b]) {
            if (cancel_evicted_bank_sync(b) < 0) {
                /* Do NOT overwrite Sound RAM if synchronous KOFF protection failed */
                return 0;
            }
            s_evict_count++;
            s_sram_bytes_cached -= (s_bank_cur[b] - s_bank_base[b]);
        }
        s_active_bank = b;
        s_bank_gen[b]++;
        if (s_bank_gen[b] == 0) s_bank_gen[b] = 1;
        s_bank_cur[b] = s_bank_base[b];
    }

    if (s_bank_cur[b] + aligned_len > s_bank_end[b]) return 0;
    u32 spu_addr = s_bank_cur[b];
    s_bank_cur[b] += aligned_len;
    s_sram_bytes_cached += aligned_len;
    *out_bank = b;
    return spu_addr;
}

/* Find or transcode+upload an N64 wave into SPU2 Sound RAM */
static const VagCacheEntry *vag_cache_get(const n64_spu2_wave_t *wave) {
    if (!wave || wave->byte_len == 0 || !s_rom_read) return NULL;

    uint32_t bhash = hash_adpcm_book(wave);
    uint32_t h = vag_hash_key(wave, bhash);

    for (int16_t idx = s_vag_hash[h]; idx >= 0; idx = s_vag_pool[idx].next) {
        VagCacheEntry *e = &s_vag_pool[idx];
        if (e->rom_base == wave->rom_base &&
            e->byte_len == wave->byte_len &&
            e->type == wave->type &&
            e->loop_start == wave->loop_start &&
            e->loop_end == wave->loop_end &&
            e->loop_count == wave->loop_count &&
            e->book_order == wave->book_order &&
            e->book_npredictors == wave->book_npredictors &&
            e->book_hash == bhash) {
            if (e->bank_gen == s_bank_gen[e->bank]) {
                return e;
            }
            uint32_t read_len = wave->byte_len;
            if (read_len > MAX_RAW_ROM_BYTES) read_len = MAX_RAW_ROM_BYTES;
            s_rom_read(wave->rom_base, s_raw_buf, read_len);

            uint32_t loop_off = 0;
            float pscale = 1.0f;
            uint32_t vag_len = n64_vadpcm_to_vag(wave, s_raw_buf, read_len,
                                                 s_vag_buf, MAX_VAG_BYTES, &loop_off, &pscale);
            if (vag_len == 0) return NULL;

            u32 b = 0;
            u32 spu_addr = alloc_spu2_sram(vag_len, &b);
            if (spu_addr == 0) return NULL;
            if (upload_vag_to_spu2(s_vag_buf, vag_len, spu_addr) < 0) return NULL;

            e->spu_addr    = spu_addr;
            e->loop_addr   = spu_addr + loop_off;
            e->vag_bytes   = vag_len;
            e->pitch_scale = pscale;
            e->bank        = (uint8_t)b;
            e->bank_gen    = s_bank_gen[b];
            e->has_loop    = (wave->loop_count != 0) ? 1 : 0;
            return e;
        }
    }

    uint32_t read_len = wave->byte_len;
    if (read_len > MAX_RAW_ROM_BYTES) read_len = MAX_RAW_ROM_BYTES;
    s_rom_read(wave->rom_base, s_raw_buf, read_len);

    uint32_t loop_off = 0;
    float pscale = 1.0f;
    uint32_t vag_len = n64_vadpcm_to_vag(wave, s_raw_buf, read_len,
                                         s_vag_buf, MAX_VAG_BYTES, &loop_off, &pscale);
    if (vag_len == 0) return NULL;

    u32 b = 0;
    u32 spu_addr = alloc_spu2_sram(vag_len, &b);
    if (spu_addr == 0) return NULL;
    if (upload_vag_to_spu2(s_vag_buf, vag_len, spu_addr) < 0) return NULL;

    if (s_vag_pool_used >= VAG_CACHE_SLOTS) {
        vag_cache_reset();
    }

    int16_t slot = (int16_t)(s_vag_pool_used++);
    VagCacheEntry *e = &s_vag_pool[slot];
    e->rom_base         = wave->rom_base;
    e->byte_len         = wave->byte_len;
    e->loop_start       = wave->loop_start;
    e->loop_end         = wave->loop_end;
    e->loop_count       = wave->loop_count;
    e->book_hash        = bhash;
    e->book_order       = wave->book_order;
    e->book_npredictors = wave->book_npredictors;
    e->type             = wave->type;
    e->spu_addr         = spu_addr;
    e->loop_addr        = spu_addr + loop_off;
    e->vag_bytes        = vag_len;
    e->pitch_scale      = pscale;
    e->bank             = (uint8_t)b;
    e->bank_gen         = s_bank_gen[b];
    e->has_loop         = (wave->loop_count != 0) ? 1 : 0;
    e->next             = s_vag_hash[h];
    s_vag_hash[h]       = slot;
    return e;
}

static inline uint16_t compute_spu2_pitch(float pitch, float pitch_scale, int unity) {
    float p = (unity ? 1.0f : pitch) * pitch_scale;
    if (p < 0.001f) p = 0.001f;
    float sp = p * ((float)s_sample_rate * (4096.0f / 48000.0f));
    if (sp < 1.0f) sp = 1.0f;
    if (sp > 16383.0f) sp = 16383.0f;
    return (uint16_t)(sp + 0.5f);
}

static inline void compute_spu2_lr_vol(float vol, uint8_t pan, uint16_t *out_l, uint16_t *out_r) {
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 32767.0f) vol = 32767.0f;
    float scaled = vol * (9216.0f / 32767.0f);
    if (pan > 127) pan = 127;
    float p = (float)pan * (1.0f / 127.0f);
    float fl = scaled * __builtin_sqrtf(1.0f - p);
    float fr = scaled * __builtin_sqrtf(p);
    int il = (int)(fl + 0.5f);
    int ir = (int)(fr + 0.5f);
    if (il > 0x3FFF) il = 0x3FFF;
    if (ir > 0x3FFF) ir = 0x3FFF;
    *out_l = (uint16_t)il;
    *out_r = (uint16_t)ir;
}

static uint8_t ramp_us_to_exp_sweep_rate(int32_t ramp_us) {
    /* SPU2 48 kHz hardware exponential decrease sweep: rate = (shift << 2) | step.
     * Floor at 0x1E (tau ~7.6 ms, ~17 ms decay) so 50 Hz sub-bass releases never
     * cut faster than half a bass cycle and splatter harmonics. */
    if (ramp_us <=   20000) return 0x1E;
    if (ramp_us <=   32000) return 0x20;
    if (ramp_us <=   45000) return 0x22;
    if (ramp_us <=   64000) return 0x24;
    if (ramp_us <=   90000) return 0x26;
    if (ramp_us <=  128000) return 0x28;
    if (ramp_us <=  180000) return 0x2A;
    if (ramp_us <=  256000) return 0x2C;
    if (ramp_us <=  360000) return 0x2E;
    if (ramp_us <=  512000) return 0x30;
    if (ramp_us <=  720000) return 0x32;
    if (ramp_us <= 1024000) return 0x34;
    if (ramp_us <= 1440000) return 0x36;
    if (ramp_us <= 2048000) return 0x38;
    if (ramp_us <= 2880000) return 0x3A;
    return 0x3C;
}

/* Allocate the least-recently-released physical SPU2 voice across all 48 channels.
 * Maximizes silent cool-down time after KOFF before any physical voice is re-KON'd. */
static int alloc_hw_voice_lru(void) {
    /* Pass 1: prefer any never-used free physical voice */
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        if (s_hw_owner[hw] < 0 && !s_hw_pending_kon[hw] && !s_hw_ever_used[hw]) {
            return hw;
        }
    }

    /* Pass 2: pick free physical voice with maximum silent age since KOFF */
    int best_hw = -1;
    uint32_t best_age = 0;
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        if (s_hw_owner[hw] < 0 && !s_hw_pending_kon[hw]) {
            uint32_t age = (uint32_t)(s_lru_clock - s_hw_koff_tick[hw]);
            if (best_hw < 0 || age >= best_age) {
                best_hw = hw;
                best_age = age;
            }
        }
    }
    if (best_hw >= 0) return best_hw;

    /* Pass 3 (only if all 48 voices are simultaneously owned): steal oldest non-pending */
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        if (!s_hw_pending_kon[hw]) {
            uint32_t age = (uint32_t)(s_lru_clock - s_hw_koff_tick[hw]);
            if (best_hw < 0 || age >= best_age) {
                best_hw = hw;
                best_age = age;
            }
        }
    }
    if (best_hw >= 0) {
        int old_owner = s_hw_owner[best_hw];
        if (old_owner >= 0 && old_owner < s_max_voices) {
            reset_logical_voice(&s_voices[old_owner]);
        }
        s_hw_owner[best_hw] = -1;
        s_pending_koff_mask[best_hw / 24] |= (1u << (best_hw % 24));
        return best_hw;
    }

    return 0;
}

int n64_spu2_init(const n64_spu2_config_t *cfg) {
    if (s_ready) return 0;
    if (!cfg || !cfg->rom_read) return -1;

    s_sample_rate = (cfg->sample_rate > 0) ? cfg->sample_rate : 22050;
    s_max_voices  = (cfg->max_voices > 0 && cfg->max_voices <= N64_SPU2_MAX_VOICES)
                    ? cfg->max_voices : 24;
    s_num_cores   = 2; /* Unified 48-voice LRU pool across Core 0 & Core 1 */
    s_reverb_en   = cfg->enable_reverb ? 1 : 0;
    s_rom_read    = cfg->rom_read;
    s_sif_lock    = cfg->sif_lock;
    s_sif_unlock  = cfg->sif_unlock;

    int ret_sd = 0, ret_spu = 0;
    int id_sd = 0, id_spu = 0;
    sif_lock();
    if (cfg->libsd_irx && cfg->libsd_irx_size > 0) {
        id_sd = SifExecModuleBuffer((void *)cfg->libsd_irx, cfg->libsd_irx_size, 0, NULL, &ret_sd);
    }
    if (cfg->spu2_irx && cfg->spu2_irx_size > 0) {
        id_spu = SifExecModuleBuffer((void *)cfg->spu2_irx, cfg->spu2_irx_size, 0, NULL, &ret_spu);
    }
    int bind_err = -1;
    if ((cfg->spu2_irx == NULL || (id_spu >= 0 && ret_spu == 0)) &&
        (cfg->libsd_irx == NULL || id_sd >= 0)) {
        bind_err = spu2_rpc_bind();
    }
    sif_unlock();

    if (bind_err < 0) {
        SPU2_LOG("[n64_spu2] init failed (sd=%d/%d spu=%d/%d)\n", id_sd, ret_sd, id_spu, ret_spu);
        return -2;
    }

    u32 sram_end   = s_reverb_en ? SPU2_SRAM_END_2CORE : SPU2_SRAM_END_1CORE;
    u32 bank_bytes = ((sram_end - SPU2_SRAM_BASE) / SPU2_NUM_BANKS) & ~63u;
    for (u32 b = 0; b < SPU2_NUM_BANKS; b++) {
        s_bank_base[b] = SPU2_SRAM_BASE + b * bank_bytes;
        s_bank_end[b]  = (b == SPU2_NUM_BANKS - 1u) ? sram_end : (s_bank_base[b] + bank_bytes);
        s_bank_cur[b]  = s_bank_base[b];
        s_bank_gen[b]  = 1;
    }
    s_active_bank       = 0;
    s_evict_count       = 0;
    s_sram_bytes_cached = 0;
    vag_cache_reset();

    memset(s_voices, 0, sizeof(s_voices));
    for (int i = 0; i < N64_SPU2_MAX_VOICES; i++) {
        s_voices[i].hw_id = -1;
        s_voices[i].pitch_scale = 1.0f;
    }
    for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
        s_hw_owner[hw]       = -1;
        s_hw_pending_kon[hw] = 0;
        s_hw_ever_used[hw]   = 0;
        s_hw_live_bank[hw]   = 0xFFu;
        s_hw_kon_bank[hw]    = 0xFFu;
        s_hw_koff_tick[hw]   = 0;
    }
    s_lru_clock            = 0;
    s_pending_koff_mask[0] = 0;
    s_pending_koff_mask[1] = 0;

    int depth = (cfg->reverb_depth > 0 && cfg->reverb_depth <= 0x7FFF)
                ? cfg->reverb_depth : 0x1600;
    s_rpc_req[0] = (u32)s_num_cores;
    s_rpc_req[1] = (u32)s_reverb_en;
    s_rpc_req[2] = (u32)depth;
    s_rpc_req[3] = 0;
    SyncDCache(s_rpc_req, (u8 *)s_rpc_req + sizeof(s_rpc_req) - 1u);

    sif_lock();
    int rpc_rc = sceSifCallRpc(&s_spu2_cd, N64_SPU2_CMD_INIT, 0,
                               s_rpc_req, sizeof(s_rpc_req), s_rpc_ret, sizeof(s_rpc_ret), NULL, NULL);
    sif_unlock();

    if (rpc_rc < 0 || s_rpc_ret[0] == 0 || s_rpc_ret[2] != 0) {
        SPU2_LOG("[n64_spu2] IOP CMD_INIT failed (rc=%d stage=0x%08x st=%u)\n",
                 rpc_rc, s_rpc_ret[0], s_rpc_ret[2]);
        return -3;
    }

    s_iop_vag_addr  = s_rpc_ret[0];
    s_iop_vag_bytes = (s_rpc_ret[1] > 0) ? s_rpc_ret[1] : 16384u;

    s_hw_vmixe[0]   = 0;
    s_hw_vmixe[1]   = 0;
    s_last_vmixe[0] = 0;
    s_last_vmixe[1] = 0;
    s_ready = 1;
    SPU2_LOG("[n64_spu2] HW synth ready: %d logical -> 48 LRU HW voices, %d Hz, SRAM %u KiB, reverb=%d\n",
             s_max_voices, s_sample_rate, (sram_end - SPU2_SRAM_BASE) / 1024u, s_reverb_en);
    return 0;
}

void n64_spu2_shutdown(void) {
    if (!s_ready) return;
    sif_lock();
    sceSifCallRpc(&s_spu2_cd, N64_SPU2_CMD_SHUTDOWN, 0,
                  s_rpc_req, sizeof(s_rpc_req), s_rpc_ret, sizeof(s_rpc_ret), NULL, NULL);
    sif_unlock();
    s_ready = 0;
}

int n64_spu2_is_ready(void) {
    return s_ready;
}

static void voice_step_immediate(Spu2Voice *v, int32_t dt_us) {
    if (dt_us <= 0 || v->ramp_rem_us <= 0) return;
    if (dt_us >= v->ramp_rem_us) {
        v->cur_vol         = v->tgt_vol;
        v->vol_step_per_us = 0.0f;
        v->ramp_rem_us     = 0;
    } else {
        v->cur_vol     += v->vol_step_per_us * (float)dt_us;
        v->ramp_rem_us -= dt_us;
    }
    if (v->cur_vol > v->frame_peak_vol) v->frame_peak_vol = v->cur_vol;
}

void n64_spu2_voice_start(int vid, const n64_spu2_wave_t *wave,
                          float pitch, int16_t vol, uint8_t pan, uint8_t fxmix,
                          int32_t ramp_us)
{
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;

    /* Load/transcode first so any bank eviction settles before we bind a HW voice. */
    const VagCacheEntry *e = vag_cache_get(wave);
    if (!e) {
        n64_spu2_voice_stop(vid);
        return;
    }

    Spu2Voice *v = &s_voices[vid];
    int hw = -1;
    if (v->hw_id >= 0) {
        int cur_hw = v->hw_id;
        if (s_hw_pending_kon[cur_hw]) {
            /* Overwriting a start queued earlier in the same frame before KON */
            hw = cur_hw;
        } else {
            /* Release previously playing HW voice to its smooth ADSR release tail */
            s_hw_owner[cur_hw]     = -1;
            s_hw_koff_tick[cur_hw] = ++s_lru_clock;
            s_pending_koff_mask[cur_hw / 24] |= (1u << (cur_hw % 24));
            v->hw_id = -1;
        }
    }
    if (hw < 0) {
        hw = alloc_hw_voice_lru();
    }

    s_hw_owner[hw]       = (int8_t)vid;
    s_hw_pending_kon[hw] = 1;
    s_hw_ever_used[hw]   = 1;
    s_hw_kon_bank[hw]    = e->bank;

    v->hw_id               = (int8_t)hw;
    v->active              = 1;
    v->spu_addr            = e->spu_addr;
    v->loop_addr           = e->loop_addr;
    v->pitch_scale         = e->pitch_scale;
    v->dirty_start         = 1;
    v->pending_kon         = 1;
    v->dirty_fxmix         = 1;
    v->hw_sweeping_to_zero = 0;
    v->fade_to_zero_rate   = 0;
    v->unity_pitch         = 0;
    v->pitch               = pitch;
    v->dirty_pitch         = 1;
    v->pan                 = pan;
    v->fxmix               = fxmix;
    v->kon_defer_us        = 0;

    if (vol < 0) vol = 0;
    v->frame_peak_vol = (float)vol;
    if (ramp_us > 1000) {
        v->cur_vol         = 0.0f;
        v->tgt_vol         = (float)vol;
        v->vol_step_per_us = (v->tgt_vol - v->cur_vol) / (float)ramp_us;
        v->ramp_rem_us     = ramp_us;
        v->kon_zero_start  = 1;
    } else {
        v->cur_vol         = (float)vol;
        v->tgt_vol         = (float)vol;
        v->vol_step_per_us = 0.0f;
        v->ramp_rem_us     = 0;
        v->kon_zero_start  = 0;
    }
    v->dirty_vol = 1;
}

void n64_spu2_voice_stop(int vid) {
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;
    Spu2Voice *v = &s_voices[vid];
    if (v->hw_id >= 0) {
        int hw = v->hw_id;
        if (s_hw_pending_kon[hw]) {
            /* Started and stopped within the same frame before KON: cancel cleanly. */
            s_hw_pending_kon[hw] = 0;
            s_hw_owner[hw]       = -1;
            s_hw_kon_bank[hw]    = 0xFFu;
        } else {
            s_hw_owner[hw]     = -1;
            s_hw_koff_tick[hw] = ++s_lru_clock;
            s_pending_koff_mask[hw / 24] |= (1u << (hw % 24));
        }
    }
    reset_logical_voice(v);
}

void n64_spu2_voice_set_vol(int vid, int16_t target_vol, int32_t ramp_us) {
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;
    Spu2Voice *v = &s_voices[vid];
    if (v->hw_id < 0) return;
    if (target_vol < 0) target_vol = 0;

    /* Flush any deferred sub-frame step so chained same-frame ramps transition accurately */
    if (v->pending_kon && v->kon_defer_us > 0) {
        voice_step_immediate(v, v->kon_defer_us);
        v->kon_defer_us = 0;
    }

    if (target_vol == 0) {
        if (v->pending_kon && ramp_us <= 1000) {
            /* Pre-KON instant zeroing (e.g. SetVol(0,0) before attack ramp) */
            v->cur_vol             = 0.0f;
            v->tgt_vol             = 0.0f;
            v->vol_step_per_us     = 0.0f;
            v->ramp_rem_us         = 0;
            v->kon_zero_start      = 1;
            v->fade_to_zero_rate   = 0;
            v->hw_sweeping_to_zero = 0;
            v->dirty_vol           = 1;
            return;
        }
        v->tgt_vol             = 0.0f;
        v->fade_to_zero_rate   = ramp_us_to_exp_sweep_rate(ramp_us);
        v->hw_sweeping_to_zero = 1;
        if (ramp_us > 1000) {
            v->vol_step_per_us = (0.0f - v->cur_vol) / (float)ramp_us;
            v->ramp_rem_us     = ramp_us;
        } else {
            v->cur_vol         = 0.0f;
            v->vol_step_per_us = 0.0f;
            v->ramp_rem_us     = 0;
        }
        v->dirty_vol = 1;
        return;
    }

    v->fade_to_zero_rate   = 0;
    v->hw_sweeping_to_zero = 0;
    if (ramp_us > 1000) {
        if (v->pending_kon && v->cur_vol <= 0.5f) {
            v->kon_zero_start = 1;
        }
        v->tgt_vol         = (float)target_vol;
        v->vol_step_per_us = (v->tgt_vol - v->cur_vol) / (float)ramp_us;
        v->ramp_rem_us     = ramp_us;
        if ((float)target_vol > v->frame_peak_vol) v->frame_peak_vol = (float)target_vol;
    } else {
        v->cur_vol         = (float)target_vol;
        v->tgt_vol         = (float)target_vol;
        v->vol_step_per_us = 0.0f;
        v->ramp_rem_us     = 0;
        if (v->pending_kon) {
            v->kon_zero_start = 0;
        }
        if (v->cur_vol > v->frame_peak_vol) v->frame_peak_vol = v->cur_vol;
    }
    v->dirty_vol = 1;
}

void n64_spu2_voice_step(int vid, int32_t dt_us) {
    if (!s_ready || vid < 0 || vid >= s_max_voices || dt_us <= 0) return;
    Spu2Voice *v = &s_voices[vid];
    if (v->pending_kon) {
        /* Do not consume a new voice's initial attack/decay before hardware KON;
         * only materialize if another SET_VOLUME arrives later in the same frame. */
        v->kon_defer_us += dt_us;
        return;
    }
    voice_step_immediate(v, dt_us);
}

void n64_spu2_voice_set_pitch(int vid, float pitch) {
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;
    Spu2Voice *v = &s_voices[vid];
    int was_unity = v->unity_pitch;
    v->unity_pitch = 0;
    if (was_unity || v->pitch != pitch) {
        v->pitch = pitch;
        v->dirty_pitch = 1;
    }
}

void n64_spu2_voice_set_unity_pitch(int vid) {
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;
    Spu2Voice *v = &s_voices[vid];
    if (!v->unity_pitch) {
        v->unity_pitch = 1;
        v->dirty_pitch = 1;
    }
}

void n64_spu2_voice_set_pan(int vid, uint8_t pan) {
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;
    Spu2Voice *v = &s_voices[vid];
    if (v->pan != pan) {
        v->pan = pan;
        if (!v->hw_sweeping_to_zero) {
            v->dirty_vol = 1;
        }
    }
}

void n64_spu2_voice_set_fxmix(int vid, uint8_t fxmix) {
    if (!s_ready || vid < 0 || vid >= s_max_voices) return;
    Spu2Voice *v = &s_voices[vid];
    if (v->fxmix != fxmix) {
        v->fxmix = fxmix;
        v->dirty_fxmix = 1;
    }
}

static inline void batch_push(u32 *cnt, u16 func, u16 entry, u32 value) {
    if (*cnt < MAX_BATCH_CMDS) {
        s_batch_pkt.cmds[*cnt].func  = func;
        s_batch_pkt.cmds[*cnt].entry = entry;
        s_batch_pkt.cmds[*cnt].value = value;
        (*cnt)++;
    }
}

static inline void batch_push_vol(u32 *cnt, int core, int ch, u16 ticks_ms, u16 vl, u16 vr) {
    u16 idx = (u16)(core * 24 + ch);
    batch_push(cnt, (u16)(N64_SPU2_BATCH_VOL_BASE | idx), ticks_ms,
               (u32)vl | ((u32)vr << 16));
}

static inline void batch_push_sweep(u32 *cnt, int core, int ch, uint8_t rate) {
    u16 idx = (u16)(core * 24 + ch);
    u16 sw  = (u16)(0xE000u | (rate & 0x7Fu));
    batch_push(cnt, (u16)(N64_SPU2_BATCH_SWEEP_BASE | idx), sw, 0);
}

static inline u16 attack_us_to_ticks_ms(int32_t ramp_rem_us) {
    if (ramp_rem_us <= 1000) return 1u;
    u32 ms = (u32)((ramp_rem_us + 500) / 1000);
    if (ms > 60000u) ms = 60000u;
    return (u16)ms;
}

static inline u16 ramp_us_to_ticks_ms(int32_t ramp_rem_us) {
    if (ramp_rem_us <= 0) return (u16)N64_SPU2_DEZIPPER_MS;
    u32 ms = (u32)((ramp_rem_us + 500) / 1000);
    if (ms < N64_SPU2_DEZIPPER_MS) ms = N64_SPU2_DEZIPPER_MS;
    if (ms > 60000u) ms = 60000u;
    return (u16)ms;
}

void n64_spu2_frame_update(int32_t frame_us) {
    if (!s_ready) return;

    u32 n = 0;
    u32 koff_mask[2]  = { s_pending_koff_mask[0], s_pending_koff_mask[1] };
    u32 kon_mask[2]   = { 0, 0 };
    u32 next_vmixe[2] = { s_hw_vmixe[0], s_hw_vmixe[1] };
    uint8_t post_kon_sweep[SPU2_HW_VOICES];
    int has_post_kon_sweep = 0;

    memset(post_kon_sweep, 0, sizeof(post_kon_sweep));

    /* Pass 1: step active volume ramps (if caller didn't pre-step) & collect KON/reverb
     * without clearing any pending/dirty flags until the batch RPC succeeds. */
    for (int vid = 0; vid < s_max_voices; vid++) {
        Spu2Voice *v = &s_voices[vid];
        if (frame_us > 0) {
            n64_spu2_voice_step(vid, frame_us);
        }
        if (v->hw_id < 0) continue;

        int hw   = v->hw_id;
        int core = hw / 24;
        int ch   = hw % 24;
        u32 bit  = 1u << ch;

        if (v->pending_kon) {
            kon_mask[core] |= bit;
        }
        if (s_reverb_en && (v->pending_kon || v->dirty_fxmix)) {
            if (v->fxmix >= 40) next_vmixe[core] |= bit;
            else                next_vmixe[core] &= ~bit;
        }
    }

    /* Emit KOFF first so released voices begin their ADSR decay & stop IOP ramps */
    for (int c = 0; c < s_num_cores; c++) {
        if (koff_mask[c]) {
            batch_push(&n, SD_BATCH_SETSWITCH, (u16)(c | SD_SWITCH_KOFF), koff_mask[c]);
        }
    }

    /* Pass 2: emit dirty per-voice addresses, pitch & volume / sweep commands (read-only) */
    for (int vid = 0; vid < s_max_voices; vid++) {
        Spu2Voice *v = &s_voices[vid];
        int is_kon = v->pending_kon;
        if (v->hw_id < 0) continue;

        if ((!v->active && !is_kon) ||
            (!v->dirty_start && !v->dirty_vol && !v->dirty_pitch && !is_kon)) {
            continue;
        }

        int hw   = v->hw_id;
        int core = hw / 24;
        int ch   = hw % 24;
        u16 vc   = (u16)SD_VOICE(core, ch);

        if (v->dirty_start) {
            batch_push(&n, SD_BATCH_SETADDR, vc | SD_VADDR_SSA, v->spu_addr);
        }
        if (v->dirty_pitch) {
            u16 sp = compute_spu2_pitch(v->pitch, v->pitch_scale, v->unity_pitch);
            batch_push(&n, SD_BATCH_SETPARAM, vc | SD_VPARAM_PITCH, sp);
        }
        if (v->dirty_vol || is_kon) {
            if (is_kon) {
                if (v->fade_to_zero_rate != 0 ||
                    (v->tgt_vol <= 0.5f && v->ramp_rem_us == 0 && v->frame_peak_vol > 0.5f)) {
                    float start_v = (v->cur_vol > 0.5f) ? v->cur_vol : (v->frame_peak_vol * 0.7f);
                    u16 pl, pr;
                    compute_spu2_lr_vol(start_v, v->pan, &pl, &pr);
                    batch_push_vol(&n, core, ch, 0, pl, pr);
                    uint8_t rate = v->fade_to_zero_rate
                                   ? ramp_us_to_exp_sweep_rate(v->ramp_rem_us > 0 ? v->ramp_rem_us : 20000)
                                   : 0x1E;
                    post_kon_sweep[hw] = rate;
                    has_post_kon_sweep = 1;
                } else if (v->kon_zero_start && v->ramp_rem_us > 0 && v->cur_vol < v->tgt_vol) {
                    u16 tl, tr;
                    compute_spu2_lr_vol(v->tgt_vol, v->pan, &tl, &tr);
                    batch_push_vol(&n, core, ch, 0, 0, 0);
                    batch_push_vol(&n, core, ch, attack_us_to_ticks_ms(v->ramp_rem_us), tl, tr);
                } else {
                    u16 cl, cr;
                    compute_spu2_lr_vol(v->cur_vol, v->pan, &cl, &cr);
                    batch_push_vol(&n, core, ch, 0, cl, cr);
                    if (v->ramp_rem_us > 0 && v->tgt_vol > 0.5f) {
                        u16 tl, tr;
                        compute_spu2_lr_vol(v->tgt_vol, v->pan, &tl, &tr);
                        batch_push_vol(&n, core, ch, ramp_us_to_ticks_ms(v->ramp_rem_us), tl, tr);
                    }
                }
            } else if (v->fade_to_zero_rate != 0) {
                uint8_t rate = (v->ramp_rem_us > 0)
                               ? ramp_us_to_exp_sweep_rate(v->ramp_rem_us)
                               : v->fade_to_zero_rate;
                batch_push_sweep(&n, core, ch, rate);
            } else {
                u16 tl, tr;
                compute_spu2_lr_vol(v->tgt_vol, v->pan, &tl, &tr);
                batch_push_vol(&n, core, ch, ramp_us_to_ticks_ms(v->ramp_rem_us), tl, tr);
            }
        }
    }

    /* Pass 3: update reverb send masks before KON */
    if (s_reverb_en) {
        for (int c = 0; c < s_num_cores; c++) {
            if (next_vmixe[c] != s_last_vmixe[c]) {
                batch_push(&n, SD_BATCH_SETSWITCH, (u16)(c | SD_SWITCH_VMIXEL), next_vmixe[c]);
                batch_push(&n, SD_BATCH_SETSWITCH, (u16)(c | SD_SWITCH_VMIXER), next_vmixe[c]);
            }
        }
    }

    /* Pass 4: emit KON */
    for (int c = 0; c < s_num_cores; c++) {
        if (kon_mask[c]) {
            batch_push(&n, SD_BATCH_SETSWITCH, (u16)(c | SD_SWITCH_KON), kon_mask[c]);
        }
    }

    /* Pass 5: latch post-KON 48 kHz hardware decay sweeps after 50 us */
    if (has_post_kon_sweep) {
        batch_push(&n, N64_SPU2_BATCH_DELAY_US, 0, 50u);
        for (int hw = 0; hw < SPU2_HW_VOICES; hw++) {
            if (post_kon_sweep[hw]) {
                batch_push_sweep(&n, hw / 24, hw % 24, post_kon_sweep[hw]);
            }
        }
    }

    if (n > 0) {
        s_batch_pkt.count = n;
        u32 bytes = 16u + n * (u32)sizeof(sceSdBatch);
        u32 aligned = (bytes + 15u) & ~15u;
        SyncDCache(&s_batch_pkt, (u8 *)&s_batch_pkt + aligned - 1u);

        sif_lock();
        int rc = sceSifCallRpc(&s_spu2_cd, N64_SPU2_CMD_BATCH, 0,
                               &s_batch_pkt, (int)aligned, s_rpc_ret, sizeof(s_rpc_ret), NULL, NULL);
        sif_unlock();
        if (rc < 0 || s_rpc_ret[0] != n) {
            /* Preserve all pending KON/KOFF/dirty/live-bank state for replay next frame */
            SPU2_LOG("[spu2] frame batch RPC failed (rc=%d ret=%u/%u), retaining state\n",
                     rc, (unsigned)s_rpc_ret[0], (unsigned)n);
            return;
        }
    }

    /* Pass 6: batch RPC succeeded (or nothing to send) — commit pending/dirty state */
    s_pending_koff_mask[0] = 0;
    s_pending_koff_mask[1] = 0;
    if (s_reverb_en) {
        for (int c = 0; c < s_num_cores; c++) {
            s_hw_vmixe[c]   = next_vmixe[c];
            s_last_vmixe[c] = next_vmixe[c];
        }
    }
    for (int vid = 0; vid < s_max_voices; vid++) {
        Spu2Voice *v = &s_voices[vid];
        int is_kon = v->pending_kon;
        v->pending_kon       = 0;
        v->kon_defer_us      = 0;
        v->dirty_start       = 0;
        v->dirty_pitch       = 0;
        v->dirty_vol         = 0;
        v->dirty_fxmix       = 0;
        v->kon_zero_start    = 0;
        v->fade_to_zero_rate = 0;
        v->frame_peak_vol    = 0.0f;

        if (v->hw_id >= 0 && is_kon) {
            int hw = v->hw_id;
            s_hw_live_bank[hw]   = s_hw_kon_bank[hw];
            s_hw_kon_bank[hw]    = 0xFFu;
            s_hw_pending_kon[hw] = 0;
        }
    }
}

#endif /* TARGET_PS2 */
