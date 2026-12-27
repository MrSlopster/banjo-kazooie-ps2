#include <stdio.h>
#include <string.h>
#include <kernel.h>
#include "os_shim_layout.h"

/* decomp boot entry (src/boot/bk_boot_1050.c) */
extern void func_80000450(void *arg);

/* shim: PS2-side ROM setup (os_pi.c) */
extern int ps2_rom_init(void);

/* The game's boot thread object: shim keys on the pointer, never dereferenced
 * (size irrelevant; 256 B keeps it obvious in maps). */
static char boot_thread_obj[256];
static OSMesg boot_recv_buf[4];
static struct OSMesgQueue_s boot_dummy_queue;

int main(int argc, char **argv) {
    int is_ps2link = (argc > 0 && argv && argv[0] && strncmp(argv[0], "host:", 5) == 0);
    printf("BK-PS2 boot (argv0=%s, ps2link=%d)\n",
           (argc > 0 && argv && argv[0]) ? argv[0] : "<none>", is_ps2link);

    if (ps2_rom_init() != 0) {
        printf("BK-PS2: ROM init failed, halting\n");
        for (;;) SleepThread();
    }

    {   /* [port] PS2: segment rule requires all game data below 0x01000000.
         * Test _end_bss (end of game data), not _end (end of ROM). */
        extern unsigned char gHeapBase[];
        extern unsigned char _end_bss[];
        if ((unsigned long) gHeapBase >= 0x01000000UL || (unsigned long) _end_bss >= 0x01000000UL) {
            printf("BK-PS2 FATAL: game data above 0x01000000 (heap=%p end_bss=%p) — link order regressed\n",
                   (void *) gHeapBase, (void *) _end_bss);
            for (;;) SleepThread();
        }
    }

    {   /* [triage] pixels plan Task 2: TLB fault capture */
        extern void ps2_fault_capture_install(void);
        ps2_fault_capture_install();
    }

    {   /* [port] PS2: reset IOP on standalone boot, patch LMB, load
         * SIO2MAN -> MCMAN -> MCSERV and read existing Memory Card save
         * BEFORE PADMAN/audsrv/game threads start. */
        extern void ps2_mc_boot_init(int is_ps2link);
        ps2_mc_boot_init(is_ps2link);
    }

    {   /* [port] PS2: pixels plan Task 10 — bring up the vendored renderer.
         * gfx_ps2_wapi owns the GS (gfx_pc's segment addressing is Task 7). */
        struct GfxWindowManagerAPI; struct GfxRenderingAPI;
        extern struct GfxWindowManagerAPI gfx_ps2_wapi;
        extern struct GfxRenderingAPI gfx_ps2_rapi;
        extern void gfx_init(void *wapi, void *rapi, const char *game_name, int start_in_fullscreen);
        gfx_init(&gfx_ps2_wapi, &gfx_ps2_rapi, "Banjo-Kazooie", 0);
    }

    osCreateMesgQueue(&boot_dummy_queue, boot_recv_buf, 4); /* exercise queue shim */

    {   /* [triage] periodic blackbox dump in case a fault stops the game thread */
        extern unsigned int ps2_memset_blackbox(unsigned int slot);
    }

    /* [port] PS2: the boot thread runs all of boot synchronously (nothing else
     * is started yet) and then EXITS — a thing N64 threads never do. At n64
     * pri 127 it maps to EE pri 1, and even after ExitThread the kernel keeps
     * a status-0 remnant that still round-robins at pri 1, starving every
     * game thread below it (mainThread sat READY forever, boot wedged after
     * thread5_create). Give it EE pri 120 (n64 8): highest at boot-time, but
     * below every game thread once the real threads exist. Verified 2026-11-19. */
    osCreateThread(boot_thread_obj, 1, func_80000450, NULL, NULL, 8);
    osStartThread(boot_thread_obj);

    for (;;) SleepThread();
    return 0;
}
