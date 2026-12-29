/* PS2 shim: controllers (libpad / PADMAN backed),
 * EEPROM (RAM-backed, no persistence), controller pak / rumble stubs.
 * Signatures per lib/ultralib/include/PR/{os_cont,os_eeprom,os_motor,os_pfs}.h.
 */
#ifdef TARGET_PS2
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <kernel.h>
#include <delaythread.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <iopcontrol.h>
#include <sbv_patches.h>
#include <libpad.h>
#include <libmc.h>
#include "os_shim_layout.h"

/* Sony MCSERV/FIO open flags (mcOpen passes mode verbatim over SIF RPC) */
#define PS2_MC_O_RDONLY  0x0001
#define PS2_MC_O_WRONLY  0x0002
#define PS2_MC_O_CREAT   0x0200
#define PS2_MC_O_TRUNC   0x0400

/* Embedded IRX modules (src/ps2/ps2_irx.s) */
extern unsigned char ps2_sio2man_irx[];
extern unsigned char ps2_sio2man_irx_end[];
extern unsigned char ps2_padman_irx[];
extern unsigned char ps2_padman_irx_end[];
extern unsigned char ps2_iomanx_irx[];
extern unsigned char ps2_iomanx_irx_end[];
extern unsigned char ps2_filexio_irx[];
extern unsigned char ps2_filexio_irx_end[];
extern unsigned char ps2_mmceman_irx[];
extern unsigned char ps2_mmceman_irx_end[];
extern unsigned char ps2_mcman_irx[];
extern unsigned char ps2_mcman_irx_end[];
extern unsigned char ps2_mcserv_irx[];
extern unsigned char ps2_mcserv_irx_end[];

/* fileXio RPC prototypes (avoid <fileXio_rpc.h> -> <sys/stat.h> -> BK <time.h>) */
extern int fileXioInit(void);
extern int fileXioDevctl(const char *name, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen);
extern int fileXioMkdir(const char *name, int mode);
extern int fileXioOpen(const char *name, int flags, ...);
extern int fileXioClose(int fd);
extern int fileXioRead(int fd, void *buf, int size);
extern int fileXioWrite(int fd, const void *buf, int size);

/* MMCEMAN devctl commands (ps2-mmce/mmceman mmce_cmds.h) */
#define PS2_MMCE_CMD_PING        0x1
#define PS2_MMCE_CMD_SET_GAMEID  0x8
#define PS2_MMCE_GAMEID          "BANJ_000.01"

/* PR/os_cont.h constants (this shim TU does not include <ultra64.h>) */
#define CONT_TYPE_NORMAL 0x0005

#define N64_A_BUTTON     0x8000
#define N64_B_BUTTON     0x4000
#define N64_Z_TRIG       0x2000
#define N64_START_BUTTON 0x1000
#define N64_U_JPAD       0x0800
#define N64_D_JPAD       0x0400
#define N64_L_JPAD       0x0200
#define N64_R_JPAD       0x0100
#define N64_L_TRIG       0x0020
#define N64_R_TRIG       0x0010
#define N64_U_CBUTTONS   0x0008
#define N64_D_CBUTTONS   0x0004
#define N64_L_CBUTTONS   0x0002
#define N64_R_CBUTTONS   0x0001

/* Exact layout of libultra OSContPad (sizeof == 6 bytes) */
typedef struct {
    uint16_t button;
    int8_t   stick_x;
    int8_t   stick_y;
    uint8_t  err;
    uint8_t  pad;
} ps2_OSContPad;

void ps2_sif_lock(void);
int  ps2_sif_trylock(void);
void ps2_sif_unlock(void);

static char s_pad_buf[256] __attribute__((aligned(64)));
static int  s_sio2man_loaded = 0;
static int  s_pad_inited = 0;
static int  s_pad_ready = 0;
static int  s_pad_analog_req = 0;
static int  s_pad_act_ready = 0;
static volatile int s_rumble_small = 0;
static volatile int s_rumble_large = 0;
static int  s_rumble_cur_small = -1;
static int  s_rumble_cur_large = -1;

void ps2_motor_set_intensity(float intensity) {
    if (intensity <= 0.01f) {
        s_rumble_small = 0;
        s_rumble_large = 0;
        return;
    }
    if (intensity > 1.0f) intensity = 1.0f;
    /* DualShock 2 large motor (0..255) needs ~64 minimum to reliably spin up;
     * small motor (0/1) adds high-frequency punch on stronger impacts. */
    int lg = 64 + (int)(intensity * 191.0f);
    if (lg > 255) lg = 255;
    s_rumble_large = lg;
    s_rumble_small = (intensity >= 0.55f) ? 1 : 0;
}

static void ps2_load_sio2man_once(void) {
    if (s_sio2man_loaded) return;
    s_sio2man_loaded = 1;
    int ret = 0;
    /* Prefer ps2sdk's sio2man.irx which is explicitly supported by mmceman's
     * SIO2MAN hook, freepad, and ps2sdk mcman; fall back to rom0: if needed. */
    if (SifExecModuleBuffer(ps2_sio2man_irx, (u32)(ps2_sio2man_irx_end - ps2_sio2man_irx), 0, NULL, &ret) < 0) {
        SifLoadModule("rom0:SIO2MAN", 0, NULL);
    }
}

static void ps2_pad_init_once(void) {
    if (s_pad_inited) return;
    s_pad_inited = 1;

    int ret = 0;
    SifInitRpc(0);
    ps2_load_sio2man_once();
    if (SifExecModuleBuffer(ps2_padman_irx, (u32)(ps2_padman_irx_end - ps2_padman_irx), 0, NULL, &ret) < 0) {
        SifLoadModule("rom0:PADMAN", 0, NULL);
    }

    if (padInit(0) == 1) {
        if (padPortOpen(0, 0, s_pad_buf) != 0) {
            s_pad_ready = 1;
            printf("[pad] libpad port 0 opened\n");
        } else {
            printf("[pad] padPortOpen(0,0) failed\n");
        }
    } else {
        printf("[pad] padInit(0) failed\n");
    }
}

static int8_t ps2_scale_axis(unsigned char raw, int invert) {
    int d = (int) raw - 128;
    if (invert) d = -d;
    if (d > -12 && d < 12) return 0;
    int v = (d * 80) / 128;
    if (v > 80) v = 80;
    if (v < -80) v = -80;
    return (int8_t) v;
}

int osContInit(void *mq, unsigned char *pattern, void *status_arr) {
    /* Report ONE standard N64 pad in channel 0 so BK never stalls on the
     * no-controller overlay even if no DualShock is plugged in yet.
     * OSContStatus is { u16 type; u8 status; u8 errno; } = 4 bytes per pad. */
    unsigned char *st = (unsigned char *) status_arr;
    (void) mq;

    ps2_pad_init_once();

    if (st) {
        memset(st, 0, 4 * 4);
        st[0] = CONT_TYPE_NORMAL & 0xFF;  /* type lo */
        st[1] = CONT_TYPE_NORMAL >> 8;    /* type hi */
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
    ps2_OSContPad *pads = (ps2_OSContPad *) pad_arr;
    if (!pads) return;
    memset(pads, 0, 4 * sizeof(ps2_OSContPad));

    if (!s_pad_ready) return;

    int state = padGetState(0, 0);
    if (state != PAD_STATE_STABLE && state != PAD_STATE_FINDCTP1) {
        if (state == PAD_STATE_DISCONN) {
            s_pad_analog_req = 0;
            s_pad_act_ready = 0;
            s_rumble_cur_small = -1;
            s_rumble_cur_large = -1;
        }
        return;
    }

    struct padButtonStatus bs;
    if (padRead(0, 0, &bs) == 0 || bs.ok != 0) {
        return;
    }

    if (s_pad_analog_req == 0) {
        /* Switch DualShock2 to analog mode (unlocked so user can still toggle). */
        padSetMainMode(0, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_UNLOCK);
        s_pad_analog_req = 1;
    } else if (s_pad_analog_req <= 10 && state == PAD_STATE_STABLE &&
               (bs.mode >> 4) == PAD_TYPE_DUALSHOCK && (bs.mode & 0x0F) != 9) {
        /* Once analog mode is actually active, enter DualShock2 pressure mode
         * (mode 0x79) so light L2/R2 holds never drop out during Talon Trot / Stilt Stride. */
        if (padInfoPressMode(0, 0) == 1) {
            padEnterPressMode(0, 0);
        }
        s_pad_analog_req++;
    } else if (!s_pad_act_ready && state == PAD_STATE_STABLE &&
               (bs.mode >> 4) == PAD_TYPE_DUALSHOCK) {
        /* Enable DualShock 1/2 vibration actuators once mode/pressure setup settles */
        if (padInfoAct(0, 0, -1, 0) > 0) {
            static char act_align[6] = { 0, 1, (char)0xFF, (char)0xFF, (char)0xFF, (char)0xFF };
            if (padSetActAlign(0, 0, act_align) != 0) {
                s_pad_act_ready = 1;
                s_rumble_cur_small = -1;
                s_rumble_cur_large = -1;
            }
        } else {
            s_pad_act_ready = -1; /* controller has no actuators */
        }
    }

    if (s_pad_act_ready == 1 && state == PAD_STATE_STABLE) {
        int sm = s_rumble_small;
        int lg = s_rumble_large;
        if (sm != s_rumble_cur_small || lg != s_rumble_cur_large) {
            if (ps2_sif_trylock()) {
                char act_direct[6] = { (char)sm, (char)lg, 0, 0, 0, 0 };
                int ok = padSetActDirect(0, 0, act_direct);
                ps2_sif_unlock();
                if (ok != 0) {
                    s_rumble_cur_small = sm;
                    s_rumble_cur_large = lg;
                }
            }
        }
    }

    uint16_t ps2_btn = (uint16_t) (~bs.btns);
    uint16_t n64_btn = 0;
    /* DualShock 2 extended pressure mode reports mode 0x79 (type 7, 9 halfwords). */
    int has_press = ((bs.mode & 0x0F) == 9);
    static int s_l2_held = 0;
    static int s_r2_held = 0;
    if (has_press) {
        if (s_l2_held ? (bs.l2_p >= 2) : (bs.l2_p >= 8)) s_l2_held = 1; else s_l2_held = 0;
        if (s_r2_held ? (bs.r2_p >= 2) : (bs.r2_p >= 8)) s_r2_held = 1; else s_r2_held = 0;
    } else {
        s_l2_held = 0;
        s_r2_held = 0;
    }

    if (ps2_btn & PAD_CROSS)    n64_btn |= N64_A_BUTTON;
    if (ps2_btn & PAD_SQUARE)   n64_btn |= N64_B_BUTTON;
    if ((ps2_btn & (PAD_L1 | PAD_L2)) || s_l2_held) n64_btn |= N64_Z_TRIG;
    if (ps2_btn & PAD_START)    n64_btn |= N64_START_BUTTON;
    if ((ps2_btn & (PAD_R1 | PAD_R2)) || s_r2_held) n64_btn |= N64_R_TRIG;
    if (ps2_btn & PAD_SELECT)   n64_btn |= N64_L_TRIG;
    if (ps2_btn & PAD_UP)       n64_btn |= N64_U_JPAD;
    if (ps2_btn & PAD_DOWN)     n64_btn |= N64_D_JPAD;
    if (ps2_btn & PAD_LEFT)     n64_btn |= N64_L_JPAD;
    if (ps2_btn & PAD_RIGHT)    n64_btn |= N64_R_JPAD;
    if (ps2_btn & PAD_TRIANGLE) n64_btn |= N64_U_CBUTTONS;
    if (ps2_btn & PAD_CIRCLE)   n64_btn |= N64_D_CBUTTONS;

    int is_analog = ((bs.mode >> 4) == PAD_TYPE_DUALSHOCK || (bs.mode >> 4) == PAD_TYPE_ANALOG);
    if (is_analog) {
        pads[0].stick_x = ps2_scale_axis(bs.ljoy_h, 0);
        pads[0].stick_y = ps2_scale_axis(bs.ljoy_v, 1);
        /* Right analog stick -> N64 C-buttons (camera control) */
        if (bs.rjoy_h < 0x40) n64_btn |= N64_L_CBUTTONS;
        if (bs.rjoy_h > 0xC0) n64_btn |= N64_R_CBUTTONS;
        if (bs.rjoy_v < 0x40) n64_btn |= N64_U_CBUTTONS;
        if (bs.rjoy_v > 0xC0) n64_btn |= N64_D_CBUTTONS;
        /* Right stick -> N64 C-buttons */
        if (bs.rjoy_v < 72)  n64_btn |= N64_U_CBUTTONS;
        if (bs.rjoy_v > 184) n64_btn |= N64_D_CBUTTONS;
        if (bs.rjoy_h < 72)  n64_btn |= N64_L_CBUTTONS;
        if (bs.rjoy_h > 184) n64_btn |= N64_R_CBUTTONS;
    } else {
        /* Digital pad fallback: mirror D-pad to analog stick */
        if (ps2_btn & PAD_LEFT)  pads[0].stick_x = -80;
        if (ps2_btn & PAD_RIGHT) pads[0].stick_x =  80;
        if (ps2_btn & PAD_UP)    pads[0].stick_y =  80;
        if (ps2_btn & PAD_DOWN)  pads[0].stick_y = -80;
    }

    pads[0].button = n64_btn;
}

/* ---- EEPROM (os_eeprom.h): RAM-backed + PS2 Memory Card persistence ---- */
#define PS2_EEPROM_SAVE_SIZE 2048
#define PS2_MC_SAVE_DIR      "/BANJO"
#define PS2_MC_SAVE_PATH     "/BANJO/banjo.eep"

static unsigned char g_eeprom[8 * 1024] __attribute__((aligned(64)));
static unsigned char s_eeprom_snap[PS2_EEPROM_SAVE_SIZE] __attribute__((aligned(64)));
static int g_eeprom_present = 1; /* the game expects an EEPROM on retail carts */
static int s_mc_inited = 0;
static int s_mc_ready = 0;
static int s_mc_port = -1;       /* 0 = mc0, 1 = mc1, -1 = none detected yet */
static int s_mmce_port = -1;     /* 0 = mmce0, 1 = mmce1, -1 = no MMCE card */
static int s_mc_dir_created = 0;
static volatile int s_mc_icon_written = 0;
static volatile int s_mc_icon_ready = 0;
static const void *s_mc_icon_sys = NULL;
static const void *s_mc_icon_icn = NULL;
static int s_mc_icon_sys_sz = 0;
static int s_mc_icon_icn_sz = 0;
static int s_sif_sema = -1;      /* serializes SIF RPC between libmc and audsrv */
static int s_mc_save_sema = -1;  /* wakes background MC save worker thread */
static volatile unsigned int s_mc_gen = 0;
static unsigned char s_mc_worker_stack[8 * 1024] __attribute__((aligned(16)));
static int s_mc_worker_tid = -1;

extern void *ps2_get_main_gp(void);
static void ps2_mc_worker_entry(void *arg);

extern int ps2_mc_build_bottles_icon(const void **out_sys, int *out_sys_sz,
                                     const void **out_icn, int *out_icn_sz);

void ps2_sif_lock(void) {
    if (s_sif_sema >= 0) WaitSema(s_sif_sema);
}

int ps2_sif_trylock(void) {
    if (s_sif_sema < 0) return 1;
    return PollSema(s_sif_sema) >= 0;
}

void ps2_sif_unlock(void) {
    if (s_sif_sema >= 0) SignalSema(s_sif_sema);
}

/* Non-blocking mcSync with bounded timeout (~1 s) so a missing/busy card
 * can never hang the EE game thread. Returns 1 on completion, 0 on error/timeout. */
static int ps2_mc_sync(int *out_ret) {
    uint32_t start;
    __asm__ __volatile__("mfc0 %0, $9" : "=r"(start));
    for (;;) {
        int res = 0;
        int st = mcSync(1, NULL, &res);
        if (st == 1) {
            if (out_ret) *out_ret = res;
            return 1;
        }
        if (st < 0) {
            if (out_ret) *out_ret = st;
            return 0;
        }
        uint32_t now;
        __asm__ __volatile__("mfc0 %0, $9" : "=r"(now));
        if ((uint32_t)(now - start) > 294912000u * 4u) {
            /* No printf here: may run on the async MC worker thread (newlib unsafe) */
            s_mc_ready = 0;
            if (out_ret) *out_ret = -99;
            return 0;
        }
        DelayThread(1000);
    }
}

static int ps2_mc_find_card(void) {
    int port;
    if (!s_mc_ready) return -1;
    for (port = 0; port < 2; port++) {
        int type = 0, free_kb = 0, format = 0, ret = 0;
        ps2_sif_lock();
        int rc = mcGetInfo(port, 0, &type, &free_kb, &format);
        ps2_sif_unlock();
        if (rc != 0) continue;
        if (!ps2_mc_sync(&ret)) continue;
        /* ret == 0 (same card) or -1 (new formatted card) */
        if ((ret == 0 || ret == -1) && type == MC_TYPE_PS2 && format != 0) {
            return port;
        }
    }
    return -1;
}

static void ps2_delay_ms(unsigned int ms) {
    uint32_t start, now;
    uint32_t wait_cyc = ms * 294912u;
    __asm__ __volatile__("mfc0 %0, $9" : "=r"(start));
    do {
        __asm__ __volatile__("mfc0 %0, $9" : "=r"(now));
    } while ((uint32_t)(now - start) < wait_cyc);
}

static int ps2_mmce_probe_and_set_gameid(int is_ps2link) {
    int ret = 0;
    int id_ix = SifExecModuleBuffer(ps2_iomanx_irx, (u32)(ps2_iomanx_irx_end - ps2_iomanx_irx), 0, NULL, &ret);
    int id_fx = SifExecModuleBuffer(ps2_filexio_irx, (u32)(ps2_filexio_irx_end - ps2_filexio_irx), 0, NULL, &ret);
    if (id_fx < 0 && !is_ps2link) {
        printf("[mmce] iomanx=%d filexio=%d failed; skipping fileXioInit\n", id_ix, id_fx);
        return -1;
    }
    fileXioInit();

    int id_mmce = SifExecModuleBuffer(ps2_mmceman_irx, (u32)(ps2_mmceman_irx_end - ps2_mmceman_irx), 0, NULL, &ret);
    if (id_mmce < 0) {
        printf("[mmce] mmceman.irx load skipped/failed (%d)\n", id_mmce);
        return -1;
    }

    int port;
    for (port = 0; port < 2; port++) {
        char dev[8];
        dev[0] = 'm'; dev[1] = 'm'; dev[2] = 'c'; dev[3] = 'e';
        dev[4] = (char)('0' + port); dev[5] = ':'; dev[6] = '\0';
        int ping = fileXioDevctl(dev, PS2_MMCE_CMD_PING, NULL, 0, NULL, 0);
        if (ping >= 0) {
            printf("[mmce] detected MMCE on %s (ping=0x%x)\n", dev, ping);
            char gameid[16];
            strcpy(gameid, PS2_MMCE_GAMEID);
            int gres = fileXioDevctl(dev, PS2_MMCE_CMD_SET_GAMEID, gameid, strlen(gameid) + 1, NULL, 0);
            printf("[mmce] SET_GAMEID('%s') -> %d\n", gameid, gres);
            if (gres >= 0) {
                /* Give sd2psXtd ~800 ms to mount the per-game VMC */
                ps2_delay_ms(800);
            }
            return port;
        }
    }
    return -1;
}

/* Must be called ONCE from main() BEFORE game threads start.
 * Initializes PADMAN first (before mmceman hooks SIO2MAN), then detects
 * MMCE (sd2psXtd / MemCard PRO2) to send GameID and use mmce0:/ directly
 * via fileXio, or falls back to libmc for standard Sony Memory Cards. */
void ps2_mc_boot_init(int is_ps2link) {
    if (s_mc_inited) return;
    s_mc_inited = 1;

    ee_sema_t sema;
    memset(&sema, 0, sizeof(sema));
    sema.init_count = 1;
    sema.max_count = 1;
    s_sif_sema = CreateSema(&sema);

    SifInitRpc(0);
    /* On standalone boot (uLaunchELF / OPL / PCSX2 — anything other than
     * ps2link's host:), reset IOP first so stale loader/OSDSYS modules never
     * collide with our ps2sdk IRX modules. Skip under ps2link to keep host:
     * networking alive. */
    if (!is_ps2link) {
        while (!SifIopReset("", 0)) {}
        while (!SifIopSync()) {}
        SifInitRpc(0);
    }
    SifLoadFileInit();
    /* Patch IOP LoadModuleBuffer BEFORE any SifExecModuleBuffer() call!
     * Without this, standalone boots fail to load filexio.irx and hang in
     * fileXioInit(). */
    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();

    /* 1. Ensure ps2sdk sio2man.irx is resident first (required by mmceman hook & freepad) */
    ps2_load_sio2man_once();

    /* 2. Detect sd2psXtd / MMCE and send SET_GAMEID so it mounts the dedicated
     * BANJ-00001 PS2 Memory Card VMC on mc0:/mc1: BEFORE libmc/padman init. */
    s_mmce_port = ps2_mmce_probe_and_set_gameid(is_ps2link);

    /* 3. Initialize libmc (ps2sdk mcman/mcserv = MC_TYPE_XMC matching our
     * sio2man.irx; fall back to rom0:MCMAN/MCSERV = MC_TYPE_MC if needed). */
    {
        int mret = 0;
        int mc_type = MC_TYPE_XMC;
        if (SifExecModuleBuffer(ps2_mcman_irx, (u32)(ps2_mcman_irx_end - ps2_mcman_irx), 0, NULL, &mret) < 0) {
            SifLoadModule("rom0:MCMAN", 0, NULL);
            mc_type = MC_TYPE_MC;
        }
        if (SifExecModuleBuffer(ps2_mcserv_irx, (u32)(ps2_mcserv_irx_end - ps2_mcserv_irx), 0, NULL, &mret) < 0) {
            SifLoadModule("rom0:MCSERV", 0, NULL);
            mc_type = MC_TYPE_MC;
        }
        if (mcInit(mc_type) >= 0) {
            s_mc_ready = 1;
            s_mc_port = ps2_mc_find_card();
        } else {
            printf("[mc] mcInit(%d) failed\n", mc_type);
        }
    }

    int loaded = 0;
    if (s_mc_port >= 0) {
        int fd = -1;
        if (mcOpen(s_mc_port, 0, PS2_MC_SAVE_PATH, PS2_MC_O_RDONLY) >= 0) {
            ps2_mc_sync(&fd);
        }
        if (fd >= 0) {
            int nread = 0, clret = 0;
            if (mcRead(fd, g_eeprom, PS2_EEPROM_SAVE_SIZE) >= 0) {
                ps2_mc_sync(&nread);
            }
            mcClose(fd);
            ps2_mc_sync(&clret);
            if (nread > 0) loaded = 1;
            printf("[mc] loaded %d bytes from mc%d:%s\n", nread, s_mc_port, PS2_MC_SAVE_PATH);
        } else {
            printf("[mc] ready on mc%d: (no existing %s yet)\n", s_mc_port, PS2_MC_SAVE_PATH);
        }
        /* Check if transparent v2 icon already exists (corner pixel at offset 344 == 0x0000)
         * so we never rewrite it on future boots, while upgrading any old opaque v1 icon once. */
        int ifd = -1;
        if (mcOpen(s_mc_port, 0, PS2_MC_SAVE_DIR "/banjo.icn", PS2_MC_O_RDONLY) == 0) {
            ps2_mc_sync(&ifd);
        }
        if (ifd >= 0) {
            static unsigned char s_icn_probe[384] __attribute__((aligned(64)));
            int nr = 0, icl = 0;
            if (mcRead(ifd, s_icn_probe, sizeof(s_icn_probe)) == 0) {
                ps2_mc_sync(&nr);
            }
            mcClose(ifd);
            ps2_mc_sync(&icl);
            if (nr >= 346 && s_icn_probe[344] == 0 && s_icn_probe[345] == 0) {
                s_mc_icon_written = 1;
                printf("[mc] transparent Bottles icon already present, skipping rewrite\n");
            }
        }
    } else {
        printf("[mc] no formatted PS2 Memory Card found in slot 0/1\n");
    }

    /* Auto-migrate any earlier save from mmce0:/BANJO/banjo.eep into RAM */
    if (!loaded && s_mmce_port >= 0) {
        char path[32];
        snprintf(path, sizeof(path), "mmce%d:%s", s_mmce_port, PS2_MC_SAVE_PATH);
        int fd = fileXioOpen(path, PS2_MC_O_RDONLY);
        if (fd >= 0) {
            int nread = fileXioRead(fd, g_eeprom, PS2_EEPROM_SAVE_SIZE);
            fileXioClose(fd);
            printf("[mmce] migrated %d bytes from %s (will save to mc%d:)\n", nread, path, s_mc_port);
        }
    }

    /* 4. Initialize PADMAN cleanly on top of sio2man + mmceman + mcman */
    ps2_pad_init_once();

    /* 5. Spawn low-priority async Memory Card save worker so osEepromLongWrite()
     * never stalls the game thread or audio thread during saves. */
    if (s_mc_ready || s_mmce_port >= 0) {
        ee_sema_t wsema;
        memset(&wsema, 0, sizeof(wsema));
        wsema.init_count = 0;
        wsema.max_count = 16;
        s_mc_save_sema = CreateSema(&wsema);

        ee_thread_t th;
        memset(&th, 0, sizeof(th));
        th.func = ps2_mc_worker_entry;
        th.stack = s_mc_worker_stack;
        th.stack_size = sizeof(s_mc_worker_stack);
        th.gp_reg = ps2_get_main_gp();
        th.initial_priority = 122; /* below game/audio/VI threads, above idle */
        th.current_priority = 122;
        s_mc_worker_tid = CreateThread(&th);
        if (s_mc_worker_tid >= 0) {
            StartThread(s_mc_worker_tid, NULL);
        }
    }
}

static void ps2_mc_write_icon_mmce(int port, const void *sys_buf, int sys_sz,
                                   const void *icn_buf, int icn_sz) {
    if (s_mc_icon_written || !sys_buf || !icn_buf) return;

    char path[40];
    snprintf(path, sizeof(path), "mmce%d:%s/icon.sys", port, PS2_MC_SAVE_DIR);
    int fd = fileXioOpen(path, PS2_MC_O_WRONLY | PS2_MC_O_CREAT | PS2_MC_O_TRUNC, 0666);
    if (fd >= 0) {
        SyncDCache((void *)sys_buf, (u8 *)sys_buf + sys_sz);
        fileXioWrite(fd, sys_buf, sys_sz);
        fileXioClose(fd);
    }
    snprintf(path, sizeof(path), "mmce%d:%s/banjo.icn", port, PS2_MC_SAVE_DIR);
    fd = fileXioOpen(path, PS2_MC_O_WRONLY | PS2_MC_O_CREAT | PS2_MC_O_TRUNC, 0666);
    if (fd >= 0) {
        SyncDCache((void *)icn_buf, (u8 *)icn_buf + icn_sz);
        int nw = fileXioWrite(fd, icn_buf, icn_sz);
        fileXioClose(fd);
        if (nw == icn_sz) {
            s_mc_icon_written = 1;
        }
    }
}

static int ps2_mc_mkdir_locked(int port, const char *dir) {
    int ret = -1;
    ps2_sif_lock();
    int rc = mcMkDir(port, 0, dir);
    ps2_sif_unlock();
    if (rc == 0) ps2_mc_sync(&ret);
    return ret;
}

static int ps2_mc_open_locked(int port, const char *path, int flags) {
    int fd = -1;
    ps2_sif_lock();
    int rc = mcOpen(port, 0, path, flags);
    ps2_sif_unlock();
    if (rc == 0) ps2_mc_sync(&fd);
    return fd;
}

static int ps2_mc_write_locked(int fd, const void *buf, int sz) {
    int nw = -1;
    SyncDCache((void *)buf, (u8 *)buf + sz);
    ps2_sif_lock();
    int rc = mcWrite(fd, (void *)buf, sz);
    ps2_sif_unlock();
    if (rc == 0) ps2_mc_sync(&nw);
    return nw;
}

static int ps2_mc_close_locked(int fd) {
    int cl = -1;
    ps2_sif_lock();
    int rc = mcClose(fd);
    ps2_sif_unlock();
    if (rc == 0) ps2_mc_sync(&cl);
    return cl;
}

static void ps2_mc_write_icon_mc(int port, const void *sys_buf, int sys_sz,
                                 const void *icn_buf, int icn_sz) {
    if (s_mc_icon_written || !s_mc_ready || !sys_buf || !icn_buf) return;

    int fd = ps2_mc_open_locked(port, PS2_MC_SAVE_DIR "/icon.sys", PS2_MC_O_WRONLY | PS2_MC_O_CREAT);
    if (fd >= 0) {
        ps2_mc_write_locked(fd, sys_buf, sys_sz);
        ps2_mc_close_locked(fd);
    }

    fd = ps2_mc_open_locked(port, PS2_MC_SAVE_DIR "/banjo.icn", PS2_MC_O_WRONLY | PS2_MC_O_CREAT);
    if (fd >= 0) {
        /* Write in 4 KiB chunks, releasing SIF between chunks so audsrv never stutters */
        const u8 *src = (const u8 *)icn_buf;
        int rem = icn_sz;
        while (rem > 0 && s_mc_ready) {
            int chunk = (rem > 4096) ? 4096 : rem;
            if (ps2_mc_write_locked(fd, src, chunk) <= 0) {
                break;
            }
            src += chunk;
            rem -= chunk;
        }
        ps2_mc_close_locked(fd);
        if (rem == 0) {
            s_mc_icon_written = 1;
        }
    }
}

/* Returns 1 if full PS2_EEPROM_SAVE_SIZE was written cleanly, 0 on failure.
 * Runs on the async MC worker thread — must NOT call printf/newlib stdio. */
static int ps2_mc_flush_snapshot(const unsigned char *snap) {
    const void *sys_buf = s_mc_icon_ready ? s_mc_icon_sys : NULL;
    const void *icn_buf = s_mc_icon_ready ? s_mc_icon_icn : NULL;
    int sys_sz = s_mc_icon_sys_sz;
    int icn_sz = s_mc_icon_icn_sz;

    /* Always prefer libmc (mc0:/mc1: — standard Sony MC or sd2psXtd's mounted
     * BANJ-00001 PS2 VMC) so the save & Bottles icon appear in the PS2 Browser! */
    if (s_mc_ready) {
        if (s_mc_port < 0) {
            s_mc_port = ps2_mc_find_card();
        }
        if (s_mc_port >= 0) {
            if (!s_mc_dir_created) {
                int mret = ps2_mc_mkdir_locked(s_mc_port, PS2_MC_SAVE_DIR);
                if (mret == 0 || mret == -4) s_mc_dir_created = 1;
            }
            int fd = ps2_mc_open_locked(s_mc_port, PS2_MC_SAVE_PATH, PS2_MC_O_WRONLY | PS2_MC_O_CREAT);
            if (fd < 0 && s_mc_ready) {
                s_mc_port = ps2_mc_find_card();
                if (s_mc_port >= 0) {
                    ps2_mc_mkdir_locked(s_mc_port, PS2_MC_SAVE_DIR);
                    fd = ps2_mc_open_locked(s_mc_port, PS2_MC_SAVE_PATH, PS2_MC_O_WRONLY | PS2_MC_O_CREAT);
                }
            }
            if (fd >= 0) {
                int nwritten = ps2_mc_write_locked(fd, snap, PS2_EEPROM_SAVE_SIZE);
                int clret = ps2_mc_close_locked(fd);
                s_mc_dir_created = 1;
                if (nwritten == PS2_EEPROM_SAVE_SIZE && clret == 0) {
                    ps2_mc_write_icon_mc(s_mc_port, sys_buf, sys_sz, icn_buf, icn_sz);
                    return 1;
                }
            }
        }
    }

    /* Fallback: direct MMCE SD filesystem if no formatted PS2 MC/VMC was available */
    if (s_mmce_port >= 0) {
        char dir[24], path[32];
        snprintf(dir, sizeof(dir), "mmce%d:%s", s_mmce_port, PS2_MC_SAVE_DIR);
        snprintf(path, sizeof(path), "mmce%d:%s", s_mmce_port, PS2_MC_SAVE_PATH);
        ps2_sif_lock();
        fileXioMkdir(dir, 0777);
        int fd = fileXioOpen(path, PS2_MC_O_WRONLY | PS2_MC_O_CREAT | PS2_MC_O_TRUNC, 0666);
        int nw = -1;
        if (fd >= 0) {
            SyncDCache((void *)snap, (u8 *)snap + PS2_EEPROM_SAVE_SIZE);
            nw = fileXioWrite(fd, snap, PS2_EEPROM_SAVE_SIZE);
            fileXioClose(fd);
        }
        if (nw == PS2_EEPROM_SAVE_SIZE) {
            ps2_mc_write_icon_mmce(s_mmce_port, sys_buf, sys_sz, icn_buf, icn_sz);
        }
        ps2_sif_unlock();
        return (nw == PS2_EEPROM_SAVE_SIZE) ? 1 : 0;
    }
    return 0;
}

static volatile int s_mc_saving = 0;

int ps2_mc_is_saving(void) {
    return s_mc_saving;
}

static void ps2_mc_worker_entry(void *arg) {
    (void)arg;
    unsigned int saved_gen = 0;
    for (;;) {
        WaitSema(s_mc_save_sema);
        /* Drain any extra coalesced wakeups */
        while (PollSema(s_mc_save_sema) >= 0) {}

        int retries = 0;
        while (s_mc_gen != saved_gen) {
            s_mc_saving = 1;
            /* Coalesce back-to-back osEepromLongWrite bursts (e.g. 2-3 writes per
             * gameFile save) into a single Memory Card write after 150 ms. */
            DelayThread(retries ? 1000000 : 150000);
            unsigned int gen;
            do {
                gen = s_mc_gen;
                memcpy(s_eeprom_snap, g_eeprom, PS2_EEPROM_SAVE_SIZE);
            } while (s_mc_gen != gen);

            if (ps2_mc_flush_snapshot(s_eeprom_snap)) {
                saved_gen = gen;
                retries = 0;
            } else if (++retries >= 3) {
                /* Stop retrying until next save event (e.g. card missing/full),
                 * leaving saved_gen unacknowledged so next save retries cleanly. */
                break;
            }
        }
        s_mc_saving = 0;
    }
}

static void ps2_mc_schedule_save(void) {
    /* Build Bottles icon ONCE on the main thread (<2ms in RAM) so assetcache_get
     * is never touched from the background save worker thread. */
    if (!s_mc_icon_written && !s_mc_icon_ready) {
        if (ps2_mc_build_bottles_icon(&s_mc_icon_sys, &s_mc_icon_sys_sz,
                                      &s_mc_icon_icn, &s_mc_icon_icn_sz)) {
            s_mc_icon_ready = 1;
        }
    }
    s_mc_gen++;
    if (s_mc_save_sema >= 0) {
        s_mc_saving = 1;
        SignalSema(s_mc_save_sema);
    }
}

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
    if (memcmp(g_eeprom + address * 8, buffer, nbytes) != 0) {
        memcpy(g_eeprom + address * 8, buffer, nbytes);
        ps2_mc_schedule_save();
    }
    return 0;
}

/* ---- Controller pak / DualShock 2 rumble (os_pfs.h / os_motor.h) ---- */
int osPfsInit(void *mq, void *pfs, int channel) {
    (void) mq; (void) pfs;
    /* Return PFS_ERR_DEVICE (11) on channel 0 so baMotor_init() probes osMotorInit()
     * (just like an N64 Rumble Pak inserted instead of a Controller Pak). */
    return (channel == 0) ? 11 : 1;
}

int osMotorInit(void *mq, void *pfs, int channel) {
    (void) mq; (void) pfs;
    return (channel == 0) ? 0 : 1;
}

int osMotorStart(void *pfs) {
    (void) pfs;
    ps2_motor_set_intensity(1.0f);
    return 0;
}

int osMotorStop(void *pfs) {
    (void) pfs;
    ps2_motor_set_intensity(0.0f);
    return 0;
}
#endif
