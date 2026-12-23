/* Embed ps2sdk libsd.irx and audsrv.irx into .rodata for SifExecModuleBuffer. */
    .section .rodata
    .align 4

    .global ps2_libsd_irx
    .global ps2_libsd_irx_end
ps2_libsd_irx:
    .incbin "/ps2sdk/ps2sdk/iop/irx/libsd.irx"
ps2_libsd_irx_end:

    .align 4
    .global ps2_audsrv_irx
    .global ps2_audsrv_irx_end
ps2_audsrv_irx:
    .incbin "/ps2sdk/ps2sdk/iop/irx/audsrv.irx"
ps2_audsrv_irx_end:
