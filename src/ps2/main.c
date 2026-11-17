#include <stdio.h>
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

int main(void) {
    printf("BK-PS2 boot\n");

    if (ps2_rom_init() != 0) {
        printf("BK-PS2: ROM init failed, halting\n");
        for (;;) SleepThread();
    }

    osCreateMesgQueue(&boot_dummy_queue, boot_recv_buf, 4); /* exercise queue shim */

    {   /* [triage] periodic blackbox dump in case a fault stops the game thread */
        extern unsigned int ps2_memset_blackbox(unsigned int slot);
    }

    /* N64 boot thread priority is high (the game's own idle thread starts
     * everything); 127 maps to PS2 priority 1 (highest). */
    osCreateThread(boot_thread_obj, 1, func_80000450, NULL, NULL, 127);
    osStartThread(boot_thread_obj);

    for (;;) SleepThread();
    return 0;
}
