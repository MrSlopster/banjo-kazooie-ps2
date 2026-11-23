/* PS2 shim: controllers (padman-backed later; Phase 1 = "no pads connected"),
 * EEPROM (RAM-backed, no persistence), controller pak / rumble stubs.
 * Signatures per lib/ultralib/include/PR/{os_cont,os_eeprom,os_motor,os_pfs}.h.
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "os_shim_layout.h"

/* PR/os_cont.h CONT_TYPE_NORMAL (the shim TU does not include <ultra64.h>) */
#define CONT_TYPE_NORMAL 0x0005

/* ---- osCont (os_cont.h) ----
 * OSContStatus { u8 status; u8 type; u8 errno; } — we cannot include the
 * header, so zero-fill 3 bytes per controller (type/status 0 = "not
 * connected", errno 0). osContGetReadData zero-fills OSContPad (4 bytes).
 * Real padman data lands in Phase 3. */

int osContInit(void *mq, unsigned char *pattern, void *status_arr) {
    /* [port] PS2: report ONE standard N64 pad in channel 0.
     * Reporting "no pads" makes BK spawn its no-controller overlay, which is
     * drawn with text/sprites we cannot render yet — the game then sits on an
     * invisible overlay forever (this was the black screen). Input values stay
     * zero (sticks centred, no buttons) until padman lands; the game only needs
     * a pad to exist to run the intro/file-select path.
     *
     * OSContStatus is { u16 type; u8 status; u8 errno; } = 4 bytes per pad. */
    unsigned char *st = (unsigned char *) status_arr;
    (void) mq;
    if (st) {
        memset(st, 0, 4 * 4);
        st[0] = CONT_TYPE_NORMAL & 0xFF;  /* type lo */
        st[1] = CONT_TYPE_NORMAL >> 8;    /* type hi */
        /* status 0, errno 0 => pad present, no error */
    }
    if (pattern) *pattern = 0x01;         /* bit 0: channel 1 has a controller */
    return 0;
}

int osContSetCh(unsigned char ch) { (void) ch; return 0; }

int osContStartReadData(void *mq) {
    (void) mq;
    extern void ps2_fire_event(int event);
    ps2_fire_event(5); /* OS_EVENT_SI — the game waits on this before reading */
    return 0;
}

void osContGetReadData(void *pad_arr) {
    if (pad_arr) memset(pad_arr, 0, 4 * 4); /* 4 pads × 4 bytes */
}

/* ---- EEPROM (os_eeprom.h): RAM-backed 8 KiB, no persistence yet ---- */
static unsigned char g_eeprom[8 * 1024];
static int g_eeprom_present = 1; /* the game expects an EEPROM on retail carts */

int osEepromProbe(void *mq) {
    (void) mq;
    /* EEPROM_TYPE_16K = 3 (libultra os_eeprom.h); BK save data uses the 16K type */
    return g_eeprom_present ? 3 : 0;
}

int osEepromLongRead(void *mq, unsigned char address, unsigned char *buffer, int nbytes) {
    (void) mq;
    if (address * 8 + nbytes > (int) sizeof(g_eeprom)) return -1;
    memcpy(buffer, g_eeprom + address * 8, nbytes);
    return 0;
}

int osEepromLongWrite(void *mq, unsigned char address, const unsigned char *buffer, int nbytes) {
    (void) mq;
    if (address * 8 + nbytes > (int) sizeof(g_eeprom)) return -1;
    memcpy(g_eeprom + address * 8, buffer, nbytes);
    return 0;
}

/* ---- Controller pak / rumble (os_pfs.h/os_motor.h): stubs ----
 * osPfsInit returns PFS_ERR_DEVICE (pak absent); the game treats no-pak as
 * the normal retail case (saves live in EEPROM). Rumple: return 0 (success,
 * no effect). OSPfs is an opaque struct to us (pointer only). */

int osPfsInit(void *mq, void *pfs, int channel) {
    (void) mq; (void) pfs; (void) channel;
    return 1; /* PFS_ERR_NOPACK — no controller pak present (retail normal) */
}

int osMotorInit(void *mq, void *pfs, int channel) {
    (void) mq; (void) pfs; (void) channel;
    return 1; /* PFS_ERR_NOPACK — bamotor.c treats this as "not present" */
}

int osMotorStart(void *pfs) { (void) pfs; return 0; }
int osMotorStop(void *pfs) { (void) pfs; return 0; }
#endif
