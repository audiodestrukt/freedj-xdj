; The XDJ-1000MK2's DSP (C6747): a resident monitor, so that the main
; board can load and start our programs, and start them again, without a
; power cycle (resetting the chip from the host port hangs MAIN's bus).
;
; At 0x11818000, the start of the L2 stock's program leaves unused. Entered
; from stock's INT15 vector after a takeover, from the boot word (the
; emulator), or from a program of ours asked to stop (its control word): in
; each case with no way back. Interrupts off; then the mailbox at
; 0x11818100 says so ('FDJM') and is watched for an entry address. Given
; one: clear the mailbox, write back and invalidate the caches (code may
; have been loaded through the host port into SDRAM, behind them), and
; jump. See main/dsp_c6747.cpp.
; Where it sits: MON_BASE, given by the Makefile (--defsym) per board: on the
; XDJ-700 0x11833000, as stock 1.15 uses L2 at 0x11818000 (dsp_c6747.cpp).
        .ifndef MON_BASE
        .equ    MON_BASE, 0x11818000
        .endif
        .equ    MBOX, MON_BASE + 0x100  ; +0 'FDJM' while waiting, +4 entry (main board)
        .equ    L2WBINV, 0x01845004
        .equ    L1PINV, 0x01845028
        .equ    L1DWBINV, 0x01845044

        .text
        .global _start
_start:
        mvc     .S2     csr, b1
        and     .L2     -2, b1, b1              ; GIE off
        mvc     .S2     b1, csr
        zero    .L2     b1
        mvc     .S2     b1, ier                 ; and every interrupt
        ; On the XDJ-700 (MON_KEEP_SDRAM) stock's loader has set SDRAM up for
        ; its own chips: leave it be. The MK2's timings would not fit them.
        .ifndef MON_KEEP_SDRAM
        ; SDRAM (EMIFB) as stock sets it, if nothing has (the boot ROM: the
        ; emulator): our programs run there. On the deck it is set already.
        mvkl    .S1     0xB0000000, a7
        mvkh    .S1     0xB0000000, a7
        ldw     .D1T1   *+a7[2], a0             ; SDCFG
        mvkl    .S1     0x00010621, a5
        mvkh    .S1     0x00010621, a5
        nop     3
        cmpeq   .L1     a0, a5, a1
  [!a1] mvkl    .S1     0x00018621, a0          ; TIMUNLOCK, to write the timings
  [!a1] mvkh    .S1     0x00018621, a0
  [!a1] stw     .D1T1   a0, *+a7[2]
  [!a1] mvkl    .S1     0x10912A08, a0
  [!a1] mvkh    .S1     0x10912A08, a0
  [!a1] stw     .D1T1   a0, *+a7[4]             ; SDTIM1
  [!a1] mvkl    .S1     0x600A0007, a0
  [!a1] mvkh    .S1     0x600A0007, a0
  [!a1] stw     .D1T1   a0, *+a7[5]             ; SDTIM2
  [!a1] stw     .D1T1   a5, *+a7[2]             ; SDCFG
  [!a1] mvk     .S1     0x372, a0
  [!a1] stw     .D1T1   a0, *+a7[3]             ; SDREF
        .endif
        mvkl    .S1     MBOX, a4
        mvkh    .S1     MBOX, a4
        zero    .L1     a0
        stw     .D1T1   a0, *+a4[1]
        mvkl    .S1     0x4D4A4446, a5          ; 'FDJM'
        mvkh    .S1     0x4D4A4446, a5
        stw     .D1T1   a5, *a4

wait:   ldw     .D1T1   *+a4[1], a1             ; (only a0-a2, b0-b2 predicate)
        nop     4
  [!a1] b       .S1     wait
        nop     5

        zero    .L1     a0
        stw     .D1T1   a0, *a4
        stw     .D1T1   a0, *+a4[1]
        mvk     .S1     1, a0
        mvkl    .S1     L1DWBINV, a7
        mvkh    .S1     L1DWBINV, a7
        stw     .D1T1   a0, *a7
        mvkl    .S1     L2WBINV, a7
        mvkh    .S1     L2WBINV, a7
        stw     .D1T1   a0, *a7
        mvkl    .S1     L1PINV, a8
        mvkh    .S1     L1PINV, a8
        stw     .D1T1   a0, *a8
flush:  ldw     .D1T1   *a7, a2                 ; L2WBINV reads 1 until done
        nop     4
  [a2]  b       .S1     flush
        nop     5
        b       .S2X    a1
        nop     5
