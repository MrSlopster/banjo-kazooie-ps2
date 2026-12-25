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

    .align 4
    .global ps2_iomanx_irx
    .global ps2_iomanx_irx_end
ps2_iomanx_irx:
    .incbin "/ps2sdk/ps2sdk/iop/irx/iomanX.irx"
ps2_iomanx_irx_end:

    .align 4
    .global ps2_filexio_irx
    .global ps2_filexio_irx_end
ps2_filexio_irx:
    .incbin "/ps2sdk/ps2sdk/iop/irx/fileXio.irx"
ps2_filexio_irx_end:

    .align 4
    .global ps2_sio2man_irx
    .global ps2_sio2man_irx_end
ps2_sio2man_irx:
    .incbin "/ps2sdk/ps2sdk/iop/irx/sio2man.irx"
ps2_sio2man_irx_end:

    .align 4
    .global ps2_padman_irx
    .global ps2_padman_irx_end
ps2_padman_irx:
    .incbin "/ps2sdk/ps2sdk/iop/irx/padman.irx"
ps2_padman_irx_end:

    .align 4
    .global ps2_mmceman_irx
    .global ps2_mmceman_irx_end
ps2_mmceman_irx:
    .incbin "ps2/irx/mmceman.irx"
ps2_mmceman_irx_end:
