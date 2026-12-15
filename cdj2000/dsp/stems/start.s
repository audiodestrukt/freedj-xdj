; The stems program's entry (dsp/stems/main.c), at DSPX_ENTRY in SDRAM: the
; monitor (dsp/monitor_c6747.s) jumps here with interrupts off and the
; caches clean. A stack at the top of our part of SDRAM, then main().
        .section .text.start, "ax"
        .global _start
; Interrupt vectors, 32 bytes each, at the program's start (1 KB aligned):
; reset is our entry; NMI (exceptions) records the fault in the control
; block (ctl[8..13]) and stops; every other one just returns. INT8 (the EDMA's
; completion) is enabled only to wake the core: the emulator's skip of
; wait_half's loop waits for an interrupt, as with dsp/audio_c6747.s.
vectors:
        b       .S1     _start
        nop     5
        .align  5
        b       .S1     exc                     ; NMI and exceptions: where it was, for the main board
        nop     5
        .align  5
        .rept   14
        b       .S2     irp
        nop     5
        .align  5
        .endr
_start:
        mvkl    .S2     0xC07FFFF8, b15
        mvkh    .S2     0xC07FFFF8, b15
        mvkl    .S1     vectors, a0
        mvkh    .S1     vectors, a0
        mvc     .S2X    a0, ISTP
        mvk     .S1     0x102, a0               ; NMIE + INT8
        mvc     .S2X    a0, IER
        mvc     .S2     CSR, b1
        or      .L2     1, b1, b1               ; GIE
        mvc     .S2     b1, CSR
        mvkl    .S2     main, b0
        mvkh    .S2     main, b0
        b       .S2     b0
        nop     5

; Wait for a half to finish playing (IPR bit 3, TCC 3), with nothing else to
; do: the shape of loop dsp/audio_c6747.s had, which the emulator skips
; (CDJ_C6747_IDLE, at `loop`: build/dsp_c6747.idle; its shape must stay
; as it is). It waits for good: main.c only calls it once halves are seen
; finishing. C: void wait_half(void).
        .text
        .global wait_half
wait_half:
        stw     .D2T1   a10, *b15--[2]          ; a10 is callee-saved: kept
        mvkl    .S1     0x01C01068, a10
        mvkh    .S1     0x01C01068, a10
loop:   ldw     .D1T1   *a10, a8
        nop     4
        extu    .S1     a8, 28, 31, a1
  [!a1] b       .S1     loop
        nop     5
        ldw     .D2T1   *++b15[2], a10
        b       .S2     b3
        nop     5

; An exception or NMI: where (NRP), why (EFR, IERR), the last interrupt's
; return (IRP) and B3, then 'EXC!' in ctl[13], and stop here. The main board
; reads them when our halves stop (main/dsp_c6747.cpp).
exc:    mvkl    .S1     0x11818F20, a0          ; ctl[8]
        mvkh    .S1     0x11818F20, a0
        mvc     .S2     NRP, b1
        stw     .D1T2   b1, *a0
        mvc     .S2     EFR, b1
        stw     .D1T2   b1, *+a0[1]
        mvc     .S2     IERR, b1
        stw     .D1T2   b1, *+a0[2]
        mvc     .S2     IRP, b1
        stw     .D1T2   b1, *+a0[3]
        stw     .D1T2   b3, *+a0[4]
        mvkl    .S2     0x21435845, b1          ; 'EXC!'
        mvkh    .S2     0x21435845, b1
        stw     .D1T2   b1, *+a0[5]
spin:   b       .S1     spin
        nop     5
