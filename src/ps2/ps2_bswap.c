/* PS2 port: per-type big-endian fix-ups for word-typed consumers.
 *
 * Convention (docs/superpowers/notes/byte-order.md): ALL PI DMA copies the
 * cart's bytes verbatim — big-endian data lands in RAM as-is. Word-typed
 * consumers convert fields at the read site, right after the DMA that
 * brought the data in (REVIEW.md A3).
 */
#ifdef TARGET_PS2
#include <stdint.h>

static inline uint32_t ps2_bswap32(uint32_t v) {
    return __builtin_bswap32(v);
}

static inline uint16_t ps2_bswap16(uint16_t v) {
    return __builtin_bswap16(v);
}

/* AssetROMHead { u32 count; u32 unk4; } — both pure u32 */
void ps2_fixup_AssetROMHead(void *head, int count_entries) {
    uint32_t *p = (uint32_t *) head;
    p[0] = ps2_bswap32(p[0]); /* count */
    p[1] = ps2_bswap32(p[1]); /* unk4 */
}

/* AssetFileMeta { u32 offset; s16 compFlag; s16 unk6; } — swap the u32 and
 * the u16 pair as a unit (the two u16s trade slots under no fix-up). */
void ps2_fixup_AssetFileMeta(void *metas, int count) {
    unsigned char *p = (unsigned char *) metas;
    int i;
    for (i = 0; i < count; i++) {
        uint32_t *off = (uint32_t *) (p + i * 8);
        uint16_t *a = (uint16_t *) (p + i * 8 + 4);
        uint16_t *b = (uint16_t *) (p + i * 8 + 6);
        *off = ps2_bswap32(*off);
        *a = ps2_bswap16(*a);
        *b = ps2_bswap16(*b);
    }
}
#endif
