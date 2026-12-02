/* The DSP's program (dsp/audio.s or dsp/audio_c6747.s, assembled by GNU
 * binutils for the C6000): DSP_BIN, from the Makefile. */
    .section .rodata
    .global dsp_image, dsp_image_end
    .align 4
dsp_image:
    .incbin DSP_BIN
dsp_image_end:
    .section .note.GNU-stack, "", @progbits
