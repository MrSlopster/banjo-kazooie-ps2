/* PS2 port: overlay loader support.
 *
 * All overlays are statically compiled into banjo.elf, and the embedded ROM is
 * trimmed at 0xF19250 (dropping the 774 KiB of compressed N64 MIPS overlays +
 * 149.5 KiB of trailing 0xFF padding). Instead of keeping 2.06 MiB of scratch
 * buffers to decompress unused N64 code on every level load, populate each
 * overlay's checksums struct directly from the verified us.v10 rarezip CRCs.
 */
#ifdef TARGET_PS2
#include <stdint.h>

struct ps2_overlay_checksums {
    int32_t text_checksum1;
    int32_t text_checksum2;
    int32_t data_checksum1;
    int32_t data_checksum2;
};

/* Verified us.v10 rarezip (text_crc1, text_crc2, data_crc1, data_crc2) */
static const uint32_t s_overlay_crcs[15][4] = {
    /*  0 core2     */ { 0x036B9845u, 0x9E44C2DCu, 0x005428D9u, 0x84D7B4F8u },
    /*  1 emptyLvl  */ { 0x000000EBu, 0xFFFFF8A7u, 0x00000000u, 0xFFFFFFFFu },
    /*  2 CC        */ { 0x000D46A1u, 0x871BA43Eu, 0x0000E11Du, 0xFF62C2B8u },
    /*  3 MMM       */ { 0x00146061u, 0xEC79D7B4u, 0x0001BAD4u, 0x9494D865u },
    /*  4 GV        */ { 0x00274530u, 0xAA18BBF3u, 0x0003033Eu, 0x934A83F1u },
    /*  5 TTC       */ { 0x0016D2FDu, 0xFB70B01Du, 0x0004F14Bu, 0xD22FFFD8u },
    /*  6 MM        */ { 0x000C740Cu, 0xCD249CB3u, 0x0000D572u, 0xD381B72Fu },
    /*  7 BGS       */ { 0x00282B61u, 0xCCDAEEA0u, 0x0002DFB6u, 0xAD7FF2F3u },
    /*  8 RBB       */ { 0x0025F832u, 0xEDD28439u, 0x000380F0u, 0xDEFEF692u },
    /*  9 FP        */ { 0x002A7AA5u, 0x8888DEDDu, 0x00052010u, 0xD884D8ACu },
    /* 10 CCW       */ { 0x00213B1Au, 0xB654DDE8u, 0x00040A16u, 0xC3A68832u },
    /* 11 SM        */ { 0x000FE2C1u, 0x8C0992D1u, 0x0001EC98u, 0xAD019D3Cu },
    /* 12 cutscenes */ { 0x001C80C5u, 0xF652A26Au, 0x0004335Eu, 0xF51CDB53u },
    /* 13 lair      */ { 0x002FEBBAu, 0xE949C251u, 0x000672E7u, 0xCFADA290u },
    /* 14 fight     */ { 0x002BA0F7u, 0xD8B38D25u, 0x000548B7u, 0xDDC3A724u },
};

void *ps2_overlay_checksums(int id) {
    extern struct ps2_overlay_checksums
        gChecksumsCore2, gChecksumsEmptyLvl, gChecksumsCC, gChecksumsMMM,
        gChecksumsGV, gChecksumsTTC, gChecksumsMM, gChecksumsBGS,
        gChecksumsRBB, gChecksumsFP, gChecksumsCCW, gChecksumsSM,
        gChecksumsCutscenes, gChecksumsLair, gChecksumsFight;
    switch (id) {
        case 0:  return &gChecksumsCore2;
        case 1:  return &gChecksumsEmptyLvl;
        case 2:  return &gChecksumsCC;
        case 3:  return &gChecksumsMMM;
        case 4:  return &gChecksumsGV;
        case 5:  return &gChecksumsTTC;
        case 6:  return &gChecksumsMM;
        case 7:  return &gChecksumsBGS;
        case 8:  return &gChecksumsRBB;
        case 9:  return &gChecksumsFP;
        case 10: return &gChecksumsCCW;
        case 11: return &gChecksumsSM;
        case 12: return &gChecksumsCutscenes;
        case 13: return &gChecksumsLair;
        case 14: return &gChecksumsFight;
        default: return 0;
    }
}

void ps2_overlay_fill_checksums(int id) {
    if (id < 0 || id >= 15) return;
    struct ps2_overlay_checksums *c = (struct ps2_overlay_checksums *) ps2_overlay_checksums(id);
    if (!c) return;
    c->text_checksum1 = (int32_t) s_overlay_crcs[id][0];
    c->text_checksum2 = (int32_t) s_overlay_crcs[id][1];
    c->data_checksum1 = (int32_t) s_overlay_crcs[id][2];
    c->data_checksum2 = (int32_t) s_overlay_crcs[id][3];
}
#endif
