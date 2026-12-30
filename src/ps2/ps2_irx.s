/* Embed ps2sdk libsd.irx and audsrv.irx into .rodata for SifExecModuleBuffer. */
    .section .rodata
    .align 4

    .global ps2_libsd_irx
    .global ps2_libsd_irx_end
ps2_libsd_irx:
    .incbin "libsd.irx"
ps2_libsd_irx_end:

#ifdef TARGET_PS2_SPU2
    .align 4
    .global ps2_n64_spu2_irx
    .global ps2_n64_spu2_irx_end
ps2_n64_spu2_irx:
    .incbin "n64_spu2.irx"
ps2_n64_spu2_irx_end:
#endif

    .align 4
    .global ps2_audsrv_irx
    .global ps2_audsrv_irx_end
ps2_audsrv_irx:
    .incbin "audsrv.irx"
ps2_audsrv_irx_end:

    .align 4
    .global ps2_iomanx_irx
    .global ps2_iomanx_irx_end
ps2_iomanx_irx:
    .incbin "iomanX.irx"
ps2_iomanx_irx_end:

    .align 4
    .global ps2_filexio_irx
    .global ps2_filexio_irx_end
ps2_filexio_irx:
    .incbin "fileXio.irx"
ps2_filexio_irx_end:

    .align 4
    .global ps2_sio2man_irx
    .global ps2_sio2man_irx_end
ps2_sio2man_irx:
    .incbin "sio2man.irx"
ps2_sio2man_irx_end:

    .align 4
    .global ps2_padman_irx
    .global ps2_padman_irx_end
ps2_padman_irx:
    .incbin "padman.irx"
ps2_padman_irx_end:

    .align 4
    .global ps2_mmceman_irx
    .global ps2_mmceman_irx_end
ps2_mmceman_irx:
    .incbin "ps2/irx/mmceman.irx"
ps2_mmceman_irx_end:

    .align 4
    .global ps2_mcman_irx
    .global ps2_mcman_irx_end
ps2_mcman_irx:
    .incbin "mcman.irx"
ps2_mcman_irx_end:

    .align 4
    .global ps2_mcserv_irx
    .global ps2_mcserv_irx_end
ps2_mcserv_irx:
    .incbin "mcserv.irx"
ps2_mcserv_irx_end:
