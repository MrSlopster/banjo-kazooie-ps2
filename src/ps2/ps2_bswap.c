/* PS2 port: per-type big-endian fix-ups for word-typed consumers.
 *
 * Convention (docs/superpowers/notes/byte-order.md): ALL PI DMA copies the
 * cart's bytes verbatim — big-endian data lands in RAM as-is. Word-typed
 * consumers convert fields at the read site, right after the DMA that
 * brought the data in (REVIEW.md A3).
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* ---- ALBankFile (.ctl) fix-up (REVIEW.md A3 / byte-order.md) ----
 * The .ctl is a tree of little-endian-on-N64 (i.e. big-endian on cart)
 * structures with u32 offsets that alBnkfNew relocates to pointers. This
 * pass converts every multi-byte field in place, before alBnkfNew runs.
 * Offsets are read BE and followed; a visited-offset list makes it idempotent. */

static uint32_t rd_be32(const unsigned char *p) {
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3];
}
static uint16_t rd_be16(const unsigned char *p) {
    return (uint16_t) ((p[0] << 8) | p[1]);
}
static void wr_le32(unsigned char *p, uint32_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}
static void wr_le16(unsigned char *p, uint16_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF;
}

/* ---- ALBankFile (.ctl) fix-up (REVIEW.md A3 / byte-order.md) ----
 * Converts every multi-byte field of the .ctl tree in place, before
 * alBnkfNew relocates offsets to pointers (which then works with native
 * LE arithmetic). Every node type tracks visits: banks, instruments, sounds,
 * wavetables, envelopes, keymaps, loops and books are commonly SHARED, and
 * a second conversion would read back as the original big-endian data
 * (REVIEW.md R2-4). A full visited table halts loudly instead of silently
 * half-converting. */
static unsigned char *g_ctl_base;
static unsigned int g_ctl_size;
static unsigned int g_visited[4096];
static int g_visited_n;

static int been_visited(unsigned int off) {
    for (int i = 0; i < g_visited_n; i++) if (g_visited[i] == off) return 1;
    return 0;
}
/* [port] REVIEW R2-4: halt instead of continuing with a half-converted tree */
static void visited_full_halt(void) {
    printf("[ps2bswap] FATAL: visited table full — bank tree too large. Halting.\n");
    for (;;) SleepThread();
}
static void mark_visited(unsigned int off) {
    if (g_visited_n >= 4096) visited_full_halt();
    g_visited[g_visited_n++] = off;
}

static void fix_bank(unsigned int off);
static void fix_instrument(unsigned int off);
static void fix_sound(unsigned int off);
static void fix_wavetable(unsigned int off);
static void fix_envelope(unsigned int off);
static void fix_adpcmloop(unsigned int off);
static void fix_adpcmbook(unsigned int off);
static void fix_rawloop(unsigned int off);

static unsigned char *at(unsigned int off) {
    return g_ctl_base + off;
}

static void fix_envelope(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 16 > g_ctl_size) {
        printf("[ps2bswap] FATAL: envelope at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    wr_le32(p + 0, rd_be32(p + 0));  /* attackTime */
    wr_le32(p + 4, rd_be32(p + 4));  /* decayTime */
    wr_le32(p + 8, rd_be32(p + 8));  /* releaseTime */
}

static void fix_keymap(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    (void) off; /* all u8 */
}

static void fix_adpcmloop(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    /* ALADPCMloop: start/end/count u32 + ADPCM_STATE state (s16[16] of
     * precomputed loop-start predictor values — REAL bank data,
     * REVIEW.md R2-3). Total 12 + 32 = 44 bytes. */
    if (off + 44 > g_ctl_size) {
        printf("[ps2bswap] FATAL: adpcmloop at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    wr_le32(p + 0, rd_be32(p + 0));
    wr_le32(p + 4, rd_be32(p + 4));
    wr_le32(p + 8, rd_be32(p + 8));
    for (int i = 0; i < 16; i++) {
        uint16_t v = rd_be16(p + 12 + i * 2);
        wr_le16(p + 12 + i * 2, v);
    }
}

static void fix_rawloop(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 12 > g_ctl_size) {
        printf("[ps2bswap] FATAL: rawloop at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    wr_le32(p + 0, rd_be32(p + 0));
    wr_le32(p + 4, rd_be32(p + 4));
    wr_le32(p + 8, rd_be32(p + 8));
}

static void fix_adpcmbook(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 8 > g_ctl_size) {
        printf("[ps2bswap] FATAL: book at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    int order = (int) rd_be32(p + 0);
    int npredictors = (int) rd_be32(p + 4);
    if (order < 1 || order > 16 || npredictors < 1 || npredictors > 64) {
        printf("[ps2bswap] FATAL: book at %u insane order/npred %d/%d\n", off, order, npredictors);
        for (;;) SleepThread();
    }
    if (off + 8 + order * npredictors * 16 > g_ctl_size) {
        printf("[ps2bswap] FATAL: book at %u overruns file\n", off);
        for (;;) SleepThread();
    }
    wr_le32(p + 0, (uint32_t) order);
    wr_le32(p + 4, (uint32_t) npredictors);
    int n = order * npredictors * 8; /* s16 entries */
    for (int i = 0; i < n; i++) {
        uint16_t v = rd_be16(p + 8 + i * 2);
        wr_le16(p + 8 + i * 2, v);
    }
}

static void fix_wavetable(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 16 > g_ctl_size) {
        printf("[ps2bswap] FATAL: wavetable at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    /* base: convert BE->LE only. The unmodified alBnkfNew then adds the
     * .tbl offset with native arithmetic, which is correct on LE. */
    wr_le32(p + 0, rd_be32(p + 0));
    wr_le32(p + 4, rd_be32(p + 4));                 /* len */
    unsigned char type = p[8];
    if (type == 0 /* AL_ADPCM_WAVE */) {
        /* ALADPCMWaveInfo { ALADPCMloop *loop; ALADPCMBook *book; } — loop first */
        unsigned int loop = rd_be32(p + 12);
        unsigned int book = rd_be32(p + 16);
        if (loop) { wr_le32(p + 12, loop); fix_adpcmloop(loop); }
        if (book) { wr_le32(p + 16, book); fix_adpcmbook(book); }
    } else if (type == 1 /* AL_RAW16_WAVE */) {
        unsigned int loop = rd_be32(p + 12);
        if (loop) { wr_le32(p + 12, loop); fix_rawloop(loop); }
    }
}

static void fix_sound(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 16 > g_ctl_size) {
        printf("[ps2bswap] FATAL: sound at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    unsigned int env = rd_be32(p + 0);
    unsigned int keymap = rd_be32(p + 4);
    unsigned int wavetable = rd_be32(p + 8);
    if (env) { wr_le32(p + 0, env); fix_envelope(env); }
    if (keymap) { wr_le32(p + 4, keymap); fix_keymap(keymap); }
    if (wavetable) { wr_le32(p + 8, wavetable); fix_wavetable(wavetable); }
}

static void fix_instrument(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 16 > g_ctl_size) {
        printf("[ps2bswap] FATAL: instrument at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    int sound_count = (int) rd_be16(p + 14);
    wr_le16(p + 12, rd_be16(p + 12)); /* bendRange */
    wr_le16(p + 14, (uint16_t) sound_count);
    if (sound_count > 512) {
        printf("[ps2bswap] FATAL: instrument at %u insane soundCount %d\n", off, sound_count);
        for (;;) SleepThread();
    }
    for (int i = 0; i < sound_count; i++) {
        unsigned int snd = rd_be32(p + 16 + i * 4);
        if (snd) { wr_le32(p + 16 + i * 4, snd); fix_sound(snd); }
    }
}

static void fix_bank(unsigned int off) {
    if (been_visited(off)) return;
    mark_visited(off);
    if (off + 12 > g_ctl_size) {
        printf("[ps2bswap] FATAL: bank at %u out of range\n", off);
        for (;;) SleepThread();
    }
    unsigned char *p = at(off);
    int inst_count = (int) rd_be16(p + 0);
    wr_le16(p + 0, (uint16_t) inst_count);
    wr_le32(p + 4, rd_be32(p + 4));  /* sampleRate */
    if (inst_count > 128) {
        printf("[ps2bswap] FATAL: bank at %u insane instCount %d\n", off, inst_count);
        for (;;) SleepThread();
    }
    unsigned int perc = rd_be32(p + 8);
    if (perc) { wr_le32(p + 8, perc); fix_instrument(perc); }
    for (int i = 0; i < inst_count; i++) {
        unsigned int inst = rd_be32(p + 12 + i * 4);
        if (inst) { wr_le32(p + 12 + i * 4, inst); fix_instrument(inst); }
    }
}

void ps2_fixup_ALBankFile(void *ctl, unsigned int ctl_size) {
    unsigned char *p = (unsigned char *) ctl;
    int bank_count;
    g_ctl_base = (unsigned char *) ctl;
    g_ctl_size = ctl_size;
    g_visited_n = 0;
    if (ctl_size < 4) return;
    wr_le16(p + 0, rd_be16(p + 0));  /* revision */
    bank_count = (int) rd_be16(p + 2);
    wr_le16(p + 2, (uint16_t) bank_count);
    if (bank_count < 0 || bank_count > 64) return; /* fail-visible: not a ctl */
    for (int i = 0; i < bank_count; i++) {
        unsigned int b = rd_be32(p + 4 + i * 4);
        if (b) { wr_le32(p + 4 + i * 4, b); fix_bank(b); }
    }
}

/* ---- asset table fix-ups (byte-order.md) ---- */
void ps2_fixup_AssetROMHead(void *head) {
    uint32_t *p = (uint32_t *) head;
    p[0] = __builtin_bswap32(p[0]); /* count */
    p[1] = __builtin_bswap32(p[1]); /* unk4 */
}

void ps2_fixup_AssetFileMeta(void *metas, int count) {
    unsigned char *p = (unsigned char *) metas;
    for (int i = 0; i < count; i++) {
        uint32_t *off = (uint32_t *) (p + i * 8);
        uint16_t *a = (uint16_t *) (p + i * 8 + 4);
        uint16_t *b = (uint16_t *) (p + i * 8 + 6);
        *off = __builtin_bswap32(*off);
        *a = __builtin_bswap16(*a);
        *b = __builtin_bswap16(*b);
    }
}
#endif
