; A first program of ours on the XDJ's DSP, with stock's still running:
; host/xdj_dsp.py puts it at 0x11818000 (L2 stock leaves unused), points
; INT15's vector at it and raises DSPINT. It takes the DSP for good (no
; interrupts, stock's program never resumed): a magic word at 0x11818400,
; then a counter at 0x11818404 that keeps going while it runs.
        .text
        .global _start
_start:
        mvc     .S2     csr, b1
        and     .L2     -2, b1, b1              ; GIE off
        mvc     .S2     b1, csr
        mvkl    .S1     0x11818400, a4
        mvkh    .S1     0x11818400, a4
        mvkl    .S1     0x54444A46, a5
        mvkh    .S1     0x54444A46, a5          ; 'FJDT'
        stw     .D1T1   a5, *a4
        zero    .L1     a6
loop:   add     .L1     1, a6, a6
        stw     .D1T1   a6, *+a4(4)
        b       .S1     loop
        nop     5
