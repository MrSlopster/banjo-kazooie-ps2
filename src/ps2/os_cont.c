/* PS2 shim: controllers (padman-backed later; Phase 1 = "no pads connected"),
 * EEPROM (RAM-backed, no persistence), controller pak / rumble stubs.
 * Signatures per lib/ultralib/include/PR/{os_cont,os_eeprom,os_motor,os_pfs}.h.
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "os_shim_layout.h"

/* ---- osCont (os_cont.h) ----
 * OSContStatus { u8 status; u8 type; u8 errno; } — we cannot include the
 * header, so zero-fill 3 bytes per controller (type/status 0 = "not
 * connected", errno 0). osContGetReadData zero-fills OSContPad (4 bytes).
 * Real padman data lands in Phase 3. */

int osContInit(void *mq, unsigned char *pattern, void *status_arr) {
    (void) mq;
    if (status_arr) memset(status_arr, 0, 4 * 3); /* 4 controllers, 3 bytes each */
    if (pattern) *pattern = 0;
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
