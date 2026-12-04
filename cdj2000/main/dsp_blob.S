/* The DSP's program (dsp/audio.s or dsp/audio_c6747.s, assembled by GNU
 * binutils for the C6000): DSP_BIN, from the Makefile; on the XDJ also the
 * monitor that starts it (dsp/monitor_c6747.s): DSP_MON. */
    .section .rodata
    .global dsp_image, dsp_image_end, dsp_monitor, dsp_monitor_end
    .align 4
dsp_image:
    .incbin DSP_BIN
dsp_image_end:
    .align 4
dsp_monitor:
#ifdef DSP_MON_FILE
    .incbin DSP_MON_FILE
#endif
dsp_monitor_end:
    .section .note.GNU-stack, "", @progbits
