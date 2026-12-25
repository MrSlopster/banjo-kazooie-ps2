#include <ultra64.h>
#include "core1/core1.h"
#include "functions.h"
#include "variables.h"

#include "core2/anim/sprite.h"
#include <core2/file.h>
#include "core2/particle.h"

struct gsworld_data_s {
    s32 unk0; // probably game_mode_e
    enum map_e map;
    s32 exit;
};

static u8 sHackDetected = FALSE; // seems related to some sort of cheatcode hack detection
struct gsworld_data_s sGsWorldData;
static bool sEnableUpdate;
static bool sEnableDraw;

enum gsWorldStartIndicators {
    GS_WORLD_START_INDICATOR_0_END,
    GS_WORLD_START_INDICATOR_1_CUBES,
    GS_WORLD_START_INDICATOR_2_UNUSED,
    GS_WORLD_START_INDICATOR_3_CAMERAS,
    GS_WORLD_START_INDICATOR_4_LIGHTING
};

void gsworld_draw(Gfx** gfx, Mtx **mtx, Vtx **vtx) {
    f32 near, far;

    if (!sEnableDraw) {
        drawRectangle2D(gfx, 0, 0, gFramebufferWidth, gFramebufferHeight, 0, 0, 0);
        core2_34790_getClipDistances(&near, &far);
        viewport_setNearAndFar(near, far);
        viewport_setRenderViewportAndPerspectiveMatrix(gfx, mtx);
        return;
    }

    if (!volatileflag_func_80320708()) {
        eeprom_writeBlocks(0, 0, (void *) PHYS_TO_K0(0x00BC7230), EEPROM_MAXBLOCKS);
    }

    spawnQueue_unlock();
    sky_draw(gfx, mtx, vtx);
    core2_34790_getClipDistances(&near, &far);
    viewport_setNearAndFar(near, far);
    viewport_setRenderViewportAndPerspectiveMatrix(gfx, mtx);

    if (mapModel_has_xlu_bin()) {
        mapModel_opa_draw(gfx, mtx, vtx);
        if (!game_is_frozen()) {
            leveloverlay_drawCallback(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            player_draw(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            func_80302C94(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            jiggylist_draw(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            func_803500D8(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            func_802F2ED0(func_8032994C(), gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            partEmitMgr_drawPass0(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            mapModel_xlu_draw(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            core2_A5BC0_drawUnknownMarkers(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            partEmitMgr_drawPass1(gfx, mtx, vtx);
        }
        if (!game_is_frozen()) {
            func_8034F6F0(gfx, mtx, vtx);
        }
        func_802D520C(gfx, mtx, vtx);
    } else {
        mapModel_opa_draw(gfx, mtx, vtx);
        leveloverlay_drawCallback(gfx, mtx, vtx);
        func_8034F6F0(gfx, mtx, vtx);
        player_draw(gfx, mtx, vtx);
        func_80302C94(gfx, mtx, vtx);
        core2_A5BC0_drawUnknownMarkers(gfx, mtx, vtx);
        jiggylist_draw(gfx, mtx, vtx);
        func_803500D8(gfx, mtx, vtx);
        func_802F2ED0(func_8032994C(), gfx, mtx, vtx);
        func_802D520C(gfx, mtx, vtx);
        partEmitMgr_draw(gfx, mtx, vtx);
    }

    if (!game_is_frozen()) {
        lensflare_draw(gfx, mtx, vtx);
    }

    if (!game_is_frozen()) {
        func_802BBD0C(gfx, mtx, vtx);
    }

    spawnQueue_lock();
}

void gsworld_stub1(s32 arg0, s32 arg1, s32 arg2) {}

enum map_e gsworld_getMap(void) {
    return sGsWorldData.map;
}

s32 gsworld_getExit() {
    return sGsWorldData.exit;
}

void gsworld_transitionToExit(s32 exit) {
    transitionToMap(sGsWorldData.map, exit, 1);
}

s32 gsworld_getUnk0() {
    return sGsWorldData.unk0;
}

void gsworld_free(void) {
    func_80255A14();
    gsworld_setUnk0(3);
    func_8034F734();
    func_803500E8();
    lensflare_free();
    func_8030F1D0();
    gcparade_free();//null
    leveloverlay_releaseCallback_OnlyFP();
    func_803518E8();
    func_802D48F0();
    func_803224FC();
    func_8028E644();
    leveloverlay_releaseCallback_NotFP();
    func_80341A54();
    spawnQueue_free();
    print_freeBoldLetterFont();
    func_802FAC3C();
    bundle_free();
    commonParticle_freeAllParticles();
    func_8033FA24();
    func_80344C80();
    animsprite_terminate();
    animcommoncache_free();
    func_802BC10C();
    ncCameraNodeList_free();
    pem_freeDependencies();
    pem_freeAll();
    partEmitMgr_free();
    func_802F7CE0();
    func_8031F9E0();
    func_80323100();
    cubeList_free();
    func_8031B710();
    mapModel_free();
    propModelList_free();
    lighting_free();
    sky_free();
    func_8034C8D8();
    func_80323238();
    func_803343AC();
    func_803308A0();
    func_8032AEB4();
    func_8033297C();
    func_803231E8();
    func_80320B7C();
    func_802BAF20();
    code7AF80_freeTotalCounts();
    func_80332A38();
    if (!func_802E4A08()) {
        itemPrint_free();
    }
    dialogBin_terminate();
    playerModel_free();
    if (!func_80322914()) {
        musicTrack_release(core2_9B650_getMusicTrackFromMap(sGsWorldData.map));
    }
    core1_7090_release();
    AnimTextureListCache_free();
    leveloverlay_debug();
    func_8033BD6C();
    func_80255198();//heap_flush_free_queue
    animCache_flushAll();
}

void gsworld_set(enum map_e map, s32 exit, bool reload) {
    sGsWorldData.unk0 = 3;
    sGsWorldData.map = map;
    sGsWorldData.exit = exit;
    leveloverlay_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d leveloverlay_init();\n", 1);
#endif
    gsworld_setEnableUpdate(TRUE);
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d gsworld_setEnableUpdate(\n", 2);
#endif
    gsworld_setEnableDraw(TRUE);
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d gsworld_setEnableDraw(TR\n", 3);
#endif
    func_802D2CB8();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_802D2CB8();\n", 4);
#endif
    core1_7090_alloc();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d core1_7090_alloc();\n", 5);
#endif
    if (gsworld_getMap() == MAP_8E_GL_FURNACE_FUN) {
        func_8038E7C4();
    }
    if (!func_80322914()) {
        musicTrack_load(core2_9B650_getMusicTrackFromMap(sGsWorldData.map));
    }
    func_80320B84();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80320B84();\n", 6);
#endif
    AnimTextureListCache_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d AnimTextureListCache_ini\n", 7);
#endif
    func_8034C97C();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_8034C97C();\n", 8);
#endif
    mapModel_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d mapModel_init();\n", 9);
#endif
    func_8031B718();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_8031B718();\n", 10);
#endif
    playerModel_set();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d playerModel_set();\n", 11);
#endif
    if (!func_802E4A08()) {
        itemPrint_init();
    }
    dialogBin_initialize();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d dialogBin_initialize();\n", 12);
#endif
    spawnQueue_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d spawnQueue_init();\n", 13);
#endif
    func_803329AC();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_803329AC();\n", 14);
#endif
    lensflare_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d lensflare_init();\n", 15);
#endif
    func_80323190();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80323190();\n", 16);
#endif
    func_80332894();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80332894();\n", 17);
#endif
    func_803305AC();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_803305AC();\n", 18);
#endif
    func_8031F9E8();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_8031F9E8();\n", 19);
#endif
    func_80323230();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80323230();\n", 20);
#endif
    commonParticleType_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d commonParticleType_init(\n", 21);
#endif
    animcommoncache_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d animcommoncache_init();\n", 22);
#endif
    animsprite_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d animsprite_init();\n", 23);
#endif
    func_80344C50();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80344C50();\n", 24);
#endif
    func_8033F9C0();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_8033F9C0();\n", 25);
#endif
    ncCameraNodeList_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d ncCameraNodeList_init();\n", 26);
#endif
    nccamera_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d nccamera_init();\n", 27);
#endif
    partEmitMgr_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d partEmitMgr_init();\n", 28);
#endif
    pem_setAllInactive();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d pem_setAllInactive();\n", 29);
#endif
    pem_initDependencies();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d pem_initDependencies();\n", 30);
#endif
    func_802F7D30();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_802F7D30();\n", 31);
#endif
    propModelList_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d propModelList_init();\n", 32);
#endif
    lighting_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d lighting_init();\n", 33);
#endif
    sky_reset();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d sky_reset();\n", 34);
#endif
    func_803343D0();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_803343D0();\n", 35);
#endif
    cubeList_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d cubeList_init();\n", 36);
#endif
    func_802FA69C();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_802FA69C();\n", 37);
#endif
    commonParticle_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d commonParticle_init();\n", 38);
#endif
    if (!reload) {
        gsworld_load(map);
    }
    func_80305990(0);
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80305990(0);\n", 39);
#endif
    func_8030C740();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_8030C740();\n", 40);
#endif
    gcdialog_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d gcdialog_init();\n", 41);
#endif
    mapSpecificFlags_clearAll();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d mapSpecificFlags_clearAl\n", 42);
#endif
    func_803411B0();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_803411B0();\n", 43);
#endif
    spawnQueue_reset();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d spawnQueue_reset();\n", 44);
#endif
    leveloverlay_initCallback_NotFP();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d leveloverlay_initCallbac\n", 45);
#endif
    player_spawnAtMapExit();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d player_spawnAtMapExit();\n", 46);
#endif
    leveloverlay_initCallback_OnlyFP();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d leveloverlay_initCallbac\n", 47);
#endif
    func_80323120();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80323120();\n", 48);
#endif
    func_803223AC();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_803223AC();\n", 49);
#endif
    bundle_reset();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d bundle_reset();\n", 50);
#endif
    func_8034F774();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_8034F774();\n", 51);
#endif
    func_80350174();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80350174();\n", 52);
#endif
    gcparade_init();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d gcparade_init();\n", 53);
#endif
    func_80351998();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80351998();\n", 54);
#endif
    func_802BC2CC(sGsWorldData.exit);
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_802BC2CC(sGsWorldDa\n", 55);
#endif
    func_802D63D4();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_802D63D4();\n", 56);
#endif
    func_80255A04();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_80255A04();\n", 57);
#endif
    func_802D6948();
#ifdef TARGET_PS2
    osSyncPrintf("[gs] %d func_802D6948();\n", 58);
#endif
    if (!func_802E4A08()) {
        print_resetBoldFontTexture();
    }
    if (map != MAP_1F_CS_START_RAREWARE) {
        joy_spawnNoControllerOverlay();
    }
}

void gsworld_reload(void) {
    gsworld_free();
    gsworld_set(sGsWorldData.map, sGsWorldData.exit, TRUE);
}

void gsworld_stub2(void) {
    gsworld_stub3(sGsWorldData.map);
}

void gsworld_setUnk0(s32 value) {
    core1_15B30_sendMesg3ToRenderThread();
    func_802BC21C(sGsWorldData.unk0, value);
    func_8028F7F4(sGsWorldData.unk0, value);
    func_8030D8A8(sGsWorldData.unk0, value);
    func_803045CC(sGsWorldData.unk0, value);
    func_80323140(sGsWorldData.unk0, value);
    func_80351A1C(sGsWorldData.unk0, value);
    func_803225B0(sGsWorldData.unk0, value);
    leveloverlay_unk14Callback(sGsWorldData.unk0, value);
    func_802F0E80(sGsWorldData.unk0, value);
    commonParticle_setActive(sGsWorldData.unk0, value);
    sGsWorldData.unk0 = value;
}

s32 gsworld_update(void) {
    u32 time_mask, time, delay;

    codeCF5F0_triggerAntiTamperMeasurement();
    func_802D5628();
    itemPrint_update();
    if (getGameMode() != GAME_MODE_4_PAUSED) {
        func_802F7E54();
    }
    if (!sEnableUpdate) {
        return 1;
    } else {
        func_802BAF40();
        func_8032AA9C();
        func_80323170();
        func_80351C48();
        func_80330FF4();
        func_8028E71C();

        time = globalTimer_getTime();
        time_mask = sHackDetected ? 0x0F : 0x1F;
        if (((time_mask & time) == 3) &&
            (overlayManager_getLoadedID() == OVERLAY_5_BEACH) &&
            (!maCastle_isSecretCheatCodeRelatedValueEqualToScrambledAddressValue() || sHackDetected))
        {
            sHackDetected = TRUE;
            for (delay = 0; delay != 150000000; delay++);
        }

        commonParticle_update();
        pem_updateAll();
        animCache_update();
        animcommoncache_update();
        ncCamera_update();
        func_803045D8();
        func_80332E08();
        func_803465E4();
        func_8031B790();
        func_8034C9D4();
        propModelList_flush(1);
        sky_update();
        partEmitMgr_update();
        func_8034F918();
        func_80350250();
        #if ANTI_TAMPER
        if (!mapSpecificFlags_validateCRC1()) {
            func_8028FCBC();
        }
        #endif
        AnimTextureListCache_update();
        lensflare_update();
        dialogBin_update();
        func_80310D2C();
        gcparade_update();
        leveloverlay_updateCallback();
        level_update();
        func_80334428();
        cutscenetrigger_update();
        func_802D2CDC();
        func_803306C8(1);
        func_8032AD7C(1);
        func_80322490();
        if (map_getLevel(sGsWorldData.map) == LEVEL_D_CUTSCENE) {
            func_802C79C4();
        }
        func_8032AABC();
        sns_stub();
        return 1;
    }
}

void gsworld_setEnableUpdate(bool value) {
    sEnableUpdate = value;
}

bool gsworld_getEnableUpdate() {
    return sEnableUpdate;
}

void gsworld_setEnableDraw(bool value) {
    sEnableDraw = value;
}

bool gsworld_getEnableDraw() {
    return sEnableDraw;
}

/*
Opens the setup file and reads the contents.

0x01 (GS_WORLD_START_INDICATOR_1_CUBES)
 - This section contains the cube dimensions and list.
 - Cubes are 1000 by 1000 sections of space that may have props inside.

0x02 (GS_WORLD_START_INDICATOR_2_UNUSED)
 - Unused

0x03 (GS_WORLD_START_INDICATOR_3_CAMERAS)
 - This section contains the cameras list.

0x04 (GS_WORLD_START_INDICATOR_4_LIGHTING)
 - This section contains environment lighting.
 - It's only used in a handful of maps.

0x00 (GS_WORLD_START_INDICATOR_0_END)
 - Indicates the end of the file.
*/
void gsworld_load(enum map_e map_id) {
    File *f;

#ifdef TARGET_PS2
    { extern void gfx_texture_cache_clear(void); gfx_texture_cache_clear(); }
#endif

    core1_15B30_sendMesg3ToRenderThread();

    f = file_openMap(map_id);

    while (!file_isNextByteExpected(f, GS_WORLD_START_INDICATOR_0_END)) {
#ifdef TARGET_PS2
        {   /* [triage] level parser progress. NOTE: in FILE_MODE_2_FROM_ASSET
             * current_ptr/end_ptr are never set (file_read uses
             * asset_current_ptr) — do NOT dereference them here (that was a
             * TLB-miss red herring). */
            static int n;
            if (n++ < 24) osSyncPrintf("[gl] it=%d mode=%d acur=%p\n", n, (int) f->mode,
                                       f->asset_current_ptr);
        }
#endif
        if (file_isNextByteExpected(f, GS_WORLD_START_INDICATOR_2_UNUSED)) {
            /* NO OP */
        } else if (file_isNextByteExpected(f, GS_WORLD_START_INDICATOR_1_CUBES)) {
            cubeList_fromFile(f);
        } else if (file_isNextByteExpected(f, GS_WORLD_START_INDICATOR_3_CAMERAS)) {
            ncCameraNodeList_fromFile(f);
        } else if (file_isNextByteExpected(f, GS_WORLD_START_INDICATOR_4_LIGHTING)) {
            lightingVectorList_fromFile(f);
        }
    }

    file_close(f);
}

void gsworld_stub3(enum map_e map) {}
