#include <ultra64.h>
#include "functions.h"
#include "variables.h"

#include "assets.h"
#include "animation.h"
#include "math.h"

extern BKSpriteDisplayData * func_80344A1C(BKSprite *arg0);

s32 assetCacheCurrentSize = 0;
 u8 assetCacheLength = 0; //assetCache_size;
 u8 assetCacheCurrentIndex = 0;
 u8 D_80370A1C = FALSE;


/* .bss */
#ifdef TARGET_PS2
/* [port] PS2: D_80383CB0 is a 16-byte rarezip-header buffer — func_8033BAB0
 * DMAs 0x10 bytes into it on every asset read. The decomp's s32 label
 * under-sized it, and the packed PS2 BSS put D_80383CCC just 4 bytes later,
 * so EVERY header DMA overwrote D_80383CCC and the front of
 * assetCacheAssetIdList with stream bytes: D_80383CCC (asset data base)
 * became garbage (0x59AC4044), all header reads returned the same stale
 * 9280-byte size, and every inflate overran its allocation. Size it to the
 * N64 spacing (0x1C from D_80383CB0 to D_80383CCC). Pixels plan Task 4. */
u8 D_80383CB0[0x1C];
#else
s32 D_80383CB0;
u8 pad_80383CB8[0x8];
#endif
AssetROMHead *assetSectionRomHeader;
AssetFileMeta *assetSectionRomMetaList;
u32 D_80383CC8;
s32 D_80383CCC; //asset_data_rom_offset
void** assetCachePtrList; //assetCache_ptrs;
BKSpriteDisplayData **D_80383CD4;
u8* assetCacheDependencyCount; //assetCache_dependencies;
s16 *assetCacheAssetIdList; //assetCache_indexs
vector(struct21s) *D_80383CE0[2];

/* .public */
extern s32 assetcache_release(void * arg0);

void func_8033BAB0(enum asset_e asset_id, s32 offset, s32 size, void *dst_ptr);

/* .core2 */
void func_8033B020(void *ptr){
    struct21s *start_ptr;
    struct21s *end_ptr;
    struct21s *iPtr;

    end_ptr = (struct21s *) vector_getEnd(D_80383CE0[0]);
    start_ptr = (struct21s *) vector_getBegin(D_80383CE0[0]);

    for (iPtr = start_ptr; iPtr < end_ptr && ptr != iPtr->unk1; iPtr++);

    if (iPtr < end_ptr) {
        iPtr->unk0++;
    }
    else {
        iPtr = (struct21s *) vector_pushBackNew(&D_80383CE0[0]);
        iPtr->unk0 = 1;
        iPtr->unk1 = ptr;
    }
}

bool func_8033B0D0(void *arg0) {
    struct21s *start_ptr;
    struct21s *end_ptr;
    struct21s *iPtr;
    s32 j;

    for(j = 0; j < 2; j++){
        end_ptr = (struct21s *) vector_getEnd(D_80383CE0[j]);
        start_ptr = (struct21s *) vector_getBegin(D_80383CE0[j]);
        for(iPtr = start_ptr; iPtr < end_ptr && arg0 != iPtr->unk1; iPtr++){
        }
        if (iPtr < end_ptr){
            return TRUE;
        }
    }
    return FALSE;
}

void func_8033B180(void){
    D_80383CE0[0] = vector_new(sizeof(struct21s), 0x10);
    D_80383CE0[1] = vector_new(sizeof(struct21s), 0x10);
}

void func_8033B1BC(void){
    vector(struct21s) *tmp_a0;
    struct21s *iPtr;
    struct21s *start_ptr;
    struct21s *endPtr;
    int i;

    tmp_a0 = D_80383CE0[0];
    D_80383CE0[0] = D_80383CE0[1];
    D_80383CE0[1] = tmp_a0;
    
    endPtr = (struct21s *) vector_getEnd(D_80383CE0[0]);
    start_ptr = (struct21s *) vector_getBegin(D_80383CE0[0]);
    for(iPtr = start_ptr; iPtr < endPtr; iPtr++){
        for(i = 0; i < iPtr->unk0; i++)
            assetcache_release(iPtr->unk1);
    }
    
    vector_clear(D_80383CE0[0]);
}

void func_8033B268(void){
#if VERSION == VERSION_USA_1_0
    D_80383CE0[0] = (vector(struct21s) *)defrag(D_80383CE0[0]);
    D_80383CE0[1] = (vector(struct21s) *)defrag(D_80383CE0[1]);
#else
    D_80383CE0[0] = (vector(struct21s) *)vector_defrag(D_80383CE0[0]);
    D_80383CE0[1] = (vector(struct21s) *)vector_defrag(D_80383CE0[1]);
#endif
}

void func_8033B2A4(s32 arg0) {
    assetCachePtrList[assetCacheLength] = bk_malloc(arg0);
    D_80383CD4[assetCacheLength] = NULL;
    assetCacheDependencyCount[assetCacheLength] = 1;
    assetCacheAssetIdList[assetCacheLength] = -1;
    assetCacheLength += 1;
}

bool codeB3A80_releaseSprite(BKSprite **sprite_ptr, BKSpriteDisplayData **sprite_gfx_ptr)
{
    BKSprite *sprite;
    if ((*sprite_ptr) == NULL)
        return FALSE;

    sprite = *sprite_ptr;
    assetcache_release(sprite);
    *sprite_ptr = NULL;
    *sprite_gfx_ptr = NULL;
    return TRUE;
}

bool func_8033B388(BKSprite **sprite_ptr, BKSpriteDisplayData **arg1){
    if(*sprite_ptr == NULL)
        return FALSE;
    
    func_8033B020(*sprite_ptr);
    *sprite_ptr = NULL;
    *arg1 = NULL;

    if(sprite_ptr);
    
    return TRUE;
}

s32 assetcache_release(void * arg0){
    s32 i;
    if(arg0){
        for(i = 0; i < assetCacheLength  && arg0 != assetCachePtrList[i]; i++);
        
        if(i == assetCacheLength)
            return 2;

        assetCacheCurrentIndex = i;
        if(assetCacheDependencyCount[i] == 1){
            if(D_80383CD4[i])
                func_803449DC(D_80383CD4[i]);
            bk_free(arg0);
            assetCacheLength--;
            assetCacheDependencyCount[i] = assetCacheDependencyCount[assetCacheLength];
            assetCachePtrList[i] = assetCachePtrList[assetCacheLength];
            D_80383CD4[i] = D_80383CD4[assetCacheLength];
            assetCacheAssetIdList[i] = assetCacheAssetIdList[assetCacheLength];
            return 0;
        }
        else{
            assetCacheDependencyCount[i]--;
            return 1;
        }
    } else{
        return 3;
    }
}

void assetcache_update_ptr(void * arg0, void* arg1){
    s32 i;

    if((arg0 == NULL) || (arg1 == NULL) || (arg0 == arg1))
        return;

    for(i = 0; i < assetCacheLength  && arg0 != assetCachePtrList[i]; i++);

    if(i != assetCacheLength && arg1 != assetCachePtrList[i])
        assetCachePtrList[i] = arg1;
}

void func_8033B5FC(void){
    func_8033B268();
}

void func_8033B61C(void){
    core1_15B30_sendMesg3ToRenderThread();
    func_8033B1BC();
    func_8033B1BC();
}

s32 asset_getFlag(enum asset_e arg0){
    return assetSectionRomMetaList[arg0].unk6;
}

s32 assetSection_getCount(void){
    return assetSectionRomHeader->count-1;
}

s32 func_8033B678(void ){
    return assetCacheCurrentSize;
}

s32 asset_getSize(s32 arg0){
    return assetSectionRomMetaList[arg0+1].offset - assetSectionRomMetaList[arg0].offset;
}

bool asset_isCompressed(enum asset_e arg0){ //asset_compressed?
    return (assetSectionRomMetaList[arg0].compFlag & 1) !=0;
}

//returns raw sprite(as saved in ROM) and points arg1 to a parsed sprite(?)
BKSprite *codeB3A80_getSprite(enum asset_e sprite_id, BKSpriteDisplayData **arg1){
    BKSprite *s0;
    s0 = assetcache_get(sprite_id);
#ifdef TARGET_PS2
    /* [port] PS2: convert BKSprite before sprite_getUnk8/UnkA and func_80344A1C */
    { extern void ps2_sprite_convert_ptr(void *buf); ps2_sprite_convert_ptr(s0); }
#endif
    if(D_80383CD4[assetCacheCurrentIndex] == NULL){
        codeAEDA0_setSpriteDrawMode(-1);
        func_80338308(sprite_getUnk8(s0), sprite_getUnkA(s0));
        D_80383CD4[assetCacheCurrentIndex] = func_80344A1C(s0);
    }
    *arg1 = D_80383CD4[assetCacheCurrentIndex];
    return s0;
}

void assetcache_func_8033B788(void) {
    D_80370A1C = TRUE;
}

void *assetcache_get(enum asset_e assetId) {
#ifdef TARGET_PS2
    {   /* [triage] pixels Task 4: gp-corruption detector — a thread whose $gp
         * is not main's gp produces wild global reads (fault class observed) */
        register void *gp_now;
        __asm__ __volatile__("move %0, $gp" : "=r"(gp_now));
        extern void *ps2_get_main_gp(void);
        void *want = ps2_get_main_gp();
        if (gp_now != want) {
            osSyncPrintf("[gp] MISMATCH tid=%d gp=%p want=%p — asset id path corrupted\n",
                         (s32) GetThreadId(), gp_now, want);
        }
    }
#endif
    s32 comp_size;//sp_44
    s32 i;
    volatile s32 sp3C; //sp3C
    s32 uncomp_size; //sp38
    void *uncompressed_file;//sp34
    u8 sp33; //sp33
    void *compressed_file;//sp2C
    bool sp28;
    
    sp28 = D_80370A1C;
    D_80370A1C = FALSE;
    for(i = 0; i < assetCacheLength && assetId != assetCacheAssetIdList[i]; i++);
    assetCacheCurrentIndex = i;
    if(i == 0x96)
        return NULL;
    
    if(i < assetCacheLength){ //asset exists in array;
        assetCacheDependencyCount[i]++;
        return assetCachePtrList[i];
    }
#ifdef TARGET_PS2
    if ((s32) assetId < 0 || (s32) assetId >= 5575) return NULL;
#endif
    comp_size = assetSectionRomMetaList[assetId+1].offset - assetSectionRomMetaList[assetId].offset;
    if(comp_size & 1) 
        comp_size++;
    sp3C = comp_size;

    if(assetSectionRomMetaList[assetId].compFlag & 0x0001){//compressed
        func_8033BAB0(assetId, 0, 0x10, &D_80383CB0);
#ifdef TARGET_PS2
        #if PS2_TRACE /* [triage] gated: print flood drove the print-buffer realloc storm */
{   /* [triage] pixels Task 4: header-vs-ROM probe for the faulting asset window */
            static int hdr_n;
            if (++hdr_n <= 8) {
                unsigned char *rom_base; extern unsigned char bk_rom_data[];
                u32 rom_off = assetSectionRomMetaList[assetId].offset + D_80383CCC;
                rom_base = bk_rom_data + rom_off;
                osSyncPrintf("[hdr] #%d id=%d metaOff=%u flag=%x hdr=[%02x %02x %02x %02x %02x %02x %02x %02x] rom=[%02x %02x %02x %02x %02x %02x %02x %02x] size=%u\n",
                             hdr_n, assetId, rom_off, assetSectionRomMetaList[assetId].compFlag,
                             ((unsigned char *) &D_80383CB0)[0], ((unsigned char *) &D_80383CB0)[1],
                             ((unsigned char *) &D_80383CB0)[2], ((unsigned char *) &D_80383CB0)[3],
                             ((unsigned char *) &D_80383CB0)[4], ((unsigned char *) &D_80383CB0)[5],
                             ((unsigned char *) &D_80383CB0)[6], ((unsigned char *) &D_80383CB0)[7],
                             rom_base[0], rom_base[1], rom_base[2], rom_base[3],
                             rom_base[4], rom_base[5], rom_base[6], rom_base[7],
                             rarezip_get_uncompressed_size(&D_80383CB0));
            }
        }
#endif
#endif

        assetCacheCurrentSize = rarezip_get_uncompressed_size(&D_80383CB0);
        uncomp_size = assetCacheCurrentSize;
        if(uncomp_size & 0xF){
            uncomp_size -= uncomp_size & 0xF;
            uncomp_size += 0x10;
        }
        
#ifdef TARGET_PS2
        /* [port] PS2: rarezip's inflate can write a few bytes past the
         * claimed uncompressed size — observed as free-list corruption when
         * the next heap block was a free node. Pad the destination so the
         * overrun lands in slack. N-3.2: the overrun is likely a port-side
         * inflate difference, not an N64 rarezip property — the proper fix
         * (compare written vs zlib's exact output length) is deferred.
         * Native keeps the original expressions byte-identical (N-1). */
#define PS2_INFLATE_PAD 0x100
#else
#define PS2_INFLATE_PAD 0
#endif
        if (func_8025498C((u32)comp_size + uncomp_size + PS2_INFLATE_PAD) && !sp28) {
            sp33 = 1;
            uncompressed_file = bk_malloc((u32)comp_size + uncomp_size + PS2_INFLATE_PAD);
            compressed_file = (void *)((s32) uncompressed_file + uncomp_size);
        } else {
            sp33 = 2;
            if (sp28) {
                func_80254C98();
            }
            uncompressed_file = bk_malloc(uncomp_size + PS2_INFLATE_PAD);
            compressed_file = bk_malloc(comp_size);
        }
    } else { //uncompressed
        uncompressed_file = bk_malloc(comp_size);
        compressed_file = uncompressed_file;
    }
    parallel_readDMA(compressed_file, assetSectionRomMetaList[assetId].offset + D_80383CCC, sp3C); /* [port] PS2: raw byte-order DMA (see pimanager.c) */
    if(assetSectionRomMetaList[assetId].compFlag & 0x0001){//decompress
#ifdef TARGET_PS2
#if PS2_TRACE /* gated: print flood drove the print-buffer realloc storm */
        {   /* [triage] pixels plan Task 2: call-site capture (first 12 + every 200th) */
            static int dbg_n;
            if (++dbg_n <= 12 || dbg_n % 200 == 0)
                osSyncPrintf("[asset] inflate#%d id=%d src=%p dst=%p uncomp=%u\n", dbg_n, assetId,
                             (void *) compressed_file, (void *) uncompressed_file, uncomp_size);
        }
#endif
#endif

#ifdef TARGET_PS2
        u32 wp_before = D_8027BF1C; /* [triage] N-1 */
#endif
        rarezip_inflate(compressed_file, uncompressed_file);
#ifdef TARGET_PS2
        {   /* [triage] pixels Task 4: overrun detector — window-position delta
             * (bytes written by this inflate) vs the header-claimed size that
             * sized the allocation */
            u32 written = D_8027BF1C - wp_before;
            if (written != (u32) assetCacheCurrentSize) {
                osSyncPrintf("[overrun] id=%d wrote=%u claimed=%u DELTA=%d\n",
                             assetId, written, assetCacheCurrentSize,
                             (s32) written - (s32) assetCacheCurrentSize);
            }
#if PS2_TRACE
            if (assetId == 5412) {
                u8 *q = (u8 *) uncompressed_file;
                for (i = 0; i < assetCacheCurrentSize; i += 32) {
                    printf("[dump5412] %04x:", i);
                    for (u32 j = i; j < i + 32 && j < (u32) assetCacheCurrentSize; j++) printf(" %02x", q[j]);
                    printf("\n");
                }
            }
#endif
        }
#ifdef PS2_TRACE
        {   /* [triage] pixels Task 3: byte-exact gate — checksum vs zlib
             * reference computed offline (sum + xor32) */
            u32 sum = 0, xorv = 0, i;
            u8 *p = (u8 *) uncompressed_file;
            for (i = 0; i < assetCacheCurrentSize; i++) sum += p[i];
            for (i = 0; i + 4 <= assetCacheCurrentSize; i += 4)
                xorv ^= *(u32 *) (p + i);
            osSyncPrintf("[exact] id=%d size=%u sum=%08x xor=%08x first=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n",
                         assetId, assetCacheCurrentSize, sum, xorv,
                         p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7],
                         p[8],p[9],p[10],p[11],p[12],p[13],p[14],p[15]);
        }
#endif
#endif

#ifdef TARGET_PS2
        osSyncPrintf("[ld] pre-realloc id=%d size=%u ptr=%p\n", assetId, assetCacheCurrentSize, (void *) uncompressed_file);
#endif
        bk_realloc(uncompressed_file, assetCacheCurrentSize);
#ifdef TARGET_PS2
        osSyncPrintf("[ld] post-realloc id=%d\n", assetId);
#endif
        osWritebackDCache(uncompressed_file, assetCacheCurrentSize);
#ifdef TARGET_PS2
        if ((s32) assetId >= 0x02D1 && (s32) assetId <= 0x1515) {
            /* [port] PS2 pixels plan Task 9: model bins are big-endian on the
             * cart; the LE EE reads their offsets/counts/vertices directly, so
             * convert ONCE here — this runs only when a fresh decompress fills
             * a NEW cache slot (a cache hit returns early above). */
            extern int ps2_model_convert(void *buf, u32 size);
            ps2_model_convert(uncompressed_file, (u32) assetCacheCurrentSize);
        }
#endif
        if (sp33 == 2) {
            bk_free(compressed_file);
        }
#ifdef TARGET_PS2
        osSyncPrintf("[ld] post-free id=%d\n", assetId);
#endif
    }
#ifdef TARGET_PS2
    if ((s32) assetId >= 0 && (s32) assetId < 0x02CA) {
        extern void ps2_anim_convert(void *buf, u32 size);
        u32 anim_sz = (assetSectionRomMetaList[assetId].compFlag & 0x0001)
            ? (u32) assetCacheCurrentSize
            : (u32) comp_size;
        ps2_anim_convert(uncompressed_file, anim_sz);
    }
#endif
    assetCacheCurrentIndex = assetCacheLength;
    assetCacheDependencyCount[assetCacheLength] = 1;
    assetCachePtrList[assetCacheLength] = uncompressed_file;
    D_80383CD4[assetCacheLength] = 0;
    assetCacheAssetIdList[assetCacheLength] = assetId;
    assetCacheLength++;
    return uncompressed_file;
}

void func_8033BAB0(enum asset_e asset_id, s32 offset, s32 size, void *dst_ptr) {
    parallel_readDMA(dst_ptr, assetSectionRomMetaList[asset_id].offset + D_80383CCC + offset, size); /* [port] PS2: raw; word-typed fields need per-field fixups (REVIEW.md A3) */
}

void assetCache_resizeAsset(void *assetPtr, s32 size){
    s32 tmp;
    s32 i;

    for(i = 0; i < assetCacheLength  && assetPtr != assetCachePtrList[i]; i++);
    assetCachePtrList[i] = bk_realloc(assetPtr, size);
}

void assetCache_init(void){
    D_80370A1C = FALSE;
    func_8033B180();
    assetCachePtrList = (void **)bk_malloc(150*sizeof(void*));
    D_80383CD4 = bk_malloc(600);
    assetCacheDependencyCount = (u8*)bk_malloc(150*sizeof(u8));
    assetCacheAssetIdList = (s16 *)bk_malloc(150*sizeof(s16));
    assetCacheLength = 0;
    assetSectionRomHeader = (AssetROMHead *)bk_malloc(sizeof(AssetROMHead));
    D_80383CC8 = (u32)assets_ROM_START;
    parallel_readDMA(assetSectionRomHeader, D_80383CC8, sizeof(AssetROMHead)); /* [port] PS2: raw */
#ifdef TARGET_PS2
    /* [port] PS2: raw DMA left the header big-endian; convert fields */
    { extern void ps2_fixup_AssetROMHead(void *, int); ps2_fixup_AssetROMHead(assetSectionRomHeader, 1); }
#endif
    assetSectionRomMetaList = (AssetFileMeta *)bk_malloc(assetSectionRomHeader->count*sizeof(AssetFileMeta));
    parallel_readDMA(assetSectionRomMetaList, D_80383CC8 + sizeof(AssetROMHead),assetSectionRomHeader->count*sizeof(AssetFileMeta)); /* [port] PS2: raw */
#ifdef TARGET_PS2
    { extern void ps2_fixup_AssetFileMeta(void *, int); ps2_fixup_AssetFileMeta(assetSectionRomMetaList, (int)assetSectionRomHeader->count); }
#endif
    D_80383CCC = D_80383CC8 + sizeof(AssetROMHead) + assetSectionRomHeader->count*sizeof(AssetFileMeta);
#ifdef TARGET_PS2
#if PS2_TRACE /* gated: print flood drove the print-buffer realloc storm */
    {   /* [triage] pixels Task 4: meta table integrity vs ROM */
        extern unsigned char bk_rom_data[];
        u32 rom_meta = D_80383CC8 + sizeof(AssetROMHead);
        u32 n = assetSectionRomHeader->count;
        u32 bad = 0; u32 i;
        for (i = 0; i < n * sizeof(AssetFileMeta); i++) {
            if (((unsigned char *) assetSectionRomMetaList)[i] != bk_rom_data[rom_meta + i]) { bad++; }
        }
        osSyncPrintf("[meta] count=%u bytes=%u mismatched=%u entry1771={off=%u flag=%d}\n",
                     n, n * (u32) sizeof(AssetFileMeta), bad,
                     assetSectionRomMetaList[1771].offset, assetSectionRomMetaList[1771].compFlag);
    }
#endif
#endif

}

s32 asset_getCompressedSize(enum asset_e arg0){
    return assetSectionRomMetaList[arg0+1].offset - assetSectionRomMetaList[arg0].offset;
}

s32 assetCache_getDependencyCount(enum asset_e arg0){
    s32 i;

    for(i = 0; i < assetCacheLength  && arg0 != assetCacheAssetIdList[i]; i++);
    if(i < assetCacheLength){
        return assetCacheDependencyCount[i];
    }
    return 0;
}

void func_8033BD20(BKModelBin **arg0){
    func_8033B020(*arg0);
    *arg0 = NULL;
}

void assetCache_free(void *arg0){
    func_8033B020(arg0);
}

void func_8033BD6C(void){
    func_8033B1BC();
}

void func_8033BD8C(void* arg0){
    func_8033B0D0(arg0);
}

s32 code_B3A80_func_8033BDAC(enum asset_e id, void *dst, s32 size) {
    s32 comp_size;
    s32 var_s0;
    s32 sp34;
    s32 phi_v0;
    s32 comp_ptr;
    u8 sp2B;
    s32 sp20;

    //find asset in cache
    for(phi_v0 = 0; phi_v0 < assetCacheLength && id != assetCacheAssetIdList[phi_v0]; phi_v0++);
    assetCacheCurrentIndex = phi_v0;
    if (phi_v0 == 150) { //asset not in cache
        return 0;
    }
    comp_ptr = assetSectionRomMetaList[id + 1].offset - assetSectionRomMetaList[id].offset;
    if (comp_ptr & 1) {
        comp_ptr++;
    }
    sp34 = comp_ptr;
        
    if (assetSectionRomMetaList[id].compFlag & 1) {
        func_8033BAB0(id, 0, 0x10, &D_80383CB0);
        assetCacheCurrentSize = rarezip_get_uncompressed_size(&D_80383CB0);

        // get aligned uncompressed size
        var_s0 = assetCacheCurrentSize;
        if (var_s0 & 0xF) {
            var_s0 = (var_s0 - (var_s0 & 0xF)) + 0x10;
        }

        if (size >= (comp_ptr + var_s0)) {
            sp2B = 1;
            comp_ptr = (s32)dst + var_s0;
        }
        else if(size >= var_s0) {
            sp2B = 2;
            comp_ptr = (s32)bk_malloc(comp_ptr);
        }
        else{
            return 0;
        }
    }
    else{
        var_s0 = comp_ptr;
        if(comp_ptr & (0x10 -1)) 
           var_s0 = (comp_ptr - (comp_ptr & (0x10 -1))) + 0x10;
        
        if(size >= comp_ptr){
            comp_ptr = (s32)dst;
        }
        else{
            return 0;
        }
    }
    comp_size = assetSectionRomMetaList[id].offset + D_80383CCC;
    parallel_readDMA((void *)comp_ptr, comp_size, sp34); /* [port] PS2: raw byte-order DMA (see pimanager.c) */
    if (assetSectionRomMetaList[id].compFlag & 1) {
#ifdef TARGET_PS2
#if PS2_TRACE /* gated: print flood drove the print-buffer realloc storm */
        {   /* [triage] pixels plan Task 2: call-site capture (second site) */
            static int dbg_n2;
            if (++dbg_n2 <= 12 || dbg_n2 % 200 == 0)
                osSyncPrintf("[asset2] inflate#%d id=%d src=%p dst=%p\n", dbg_n2, id,
                             (void *) comp_ptr, (void *) dst);
        }
#endif
#endif

        rarezip_inflate(comp_ptr, dst);
        osWritebackDCache(dst, assetCacheCurrentSize);
#ifdef TARGET_PS2
        if ((s32) id >= 0x02D1 && (s32) id <= 0x1515) {
            extern int ps2_model_convert(void *buf, u32 size);
            ps2_model_convert(dst, (u32) assetCacheCurrentSize);
        }
#endif
        if (sp2B == 2) {
            bk_free((void *)comp_ptr);
        }
    }
#ifdef TARGET_PS2
    if ((s32) id >= 0 && (s32) id < 0x02CA) {
        extern void ps2_anim_convert(void *buf, u32 size);
        u32 anim_sz = (assetSectionRomMetaList[id].compFlag & 1)
            ? (u32) assetCacheCurrentSize
            : (u32) sp34;
        ps2_anim_convert(dst, anim_sz);
    }
#endif
    return var_s0;
}
