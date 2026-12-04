; The XDJ-1000MK2's DSP (TI C6747) program: audio out.  See docs/audio.md.
;
; The same job as dsp/audio.s (the CDJ-2000's C6727), on the C6747's parts:
; the main board writes PCM into a ring in our L2 through the host port
; (32-bit words, a 16-bit sample in the top half, left then right) and moves
; the write index; we move the read index.  The EDMA3 streams a ping-pong
; buffer of 2 x 16 stereo frames to McASP1 (the DAC) on its transmit event,
; channel 3, one word per event: PaRAM set 3 plays a half, then links to the
; set for the other half (sets 64 and 65 link to each other).  Each finished
; half sets bit 3 of IPR (TCC 3); we refill the half that just played from
; the ring (silence if the ring is empty: a pause is just the main board not
; writing), then clear it in ICR.  Halves finish in order, half 0 first, so a
; count says which one is free.  The EDMA's interrupt (INT8) is enabled with
; a handler that only returns, as on the C6727.
;
; Memory: the part of L2 stock's DSP program leaves unused (0x11818000 to
; 0x11821000: on the deck it holds power-on garbage, stock zeroing what it
; uses on either side), so that we can be loaded with stock's still running
; (after a takeover) and take the DSP from it. The main board loads us
; through the host port and starts us at the boot word (0x11800000, from the
; boot ROM: the emulator) or through stock's INT15 vector (the deck: see
; main/dsp_c6747.cpp).
;   0x11818000  the monitor (dsp/monitor_c6747.s), which starts us
;   0x11818400  this program: its interrupt vectors first (ISTP), entered at the
;               reset vector, which jumps to _start
;   0x11818C00  ping-pong buffer for McASP1: half 0, then half 1 at +0x80
;   0x11818F00  control: +0 magic 'FDJ1' once running, +4 write index (main
;               board), +8 read index (ours), +12 halves played, +16 'STOP'
;               from the main board: back to the monitor
;   0x11819000  the ring: 8192 words, 4096 frames (93 ms), to 0x11821000
;
; Register addresses are TI's for the C6747 (SPRS377, SPRUGP9 for the
; EDMA3, SPRUFM1 for the McASP).

        .equ    EESR, 0x01C01030        ; EDMA3 CC: event enable set
        .equ    IESR, 0x01C01060        ; interrupt enable set
        .equ    IPR, 0x01C01068         ; interrupt pending
        .equ    ICR, 0x01C01070         ; interrupt clear
        .equ    SET3, 0x01C04060        ; PaRAM set 3 (channel 3: McASP1 transmit)
        .equ    SET64, 0x01C04800       ; the two reload sets
        .equ    SET65, 0x01C04820
        .equ    LINK64, 0x4800          ; a set's LINK field: its PaRAM address, low half
        .equ    LINK65, 0x4820
        .equ    XGBLCTL1, 0x01D040A0    ; McASP1's transmit global control
        .equ    MCASP1_DAT, 0x01D06000  ; McASP1's DMA data port
        .equ    OPT, 0x00103000         ; TCINTEN, TCC 3, A-synchronised
        .equ    ABCNT, 0x00200004       ; BCNT 32 words, ACNT 4 bytes
        .equ    LINKRLD, 0x00200000     ; BCNTRLD 32 (the LINK field is or-ed in)
        .equ    PP, 0x11818C00
        .equ    MONITOR, 0x11818000
        .equ    STOP, 0x504F5453            ; 'STOP'
        .equ    CTL, 0x11818F00
        .equ    RING, 0x11819000

        .text
        .global _start
; Interrupt vectors, 32 bytes each (ISTP points here).  Reset jumps to
; _start; every other one just returns.
vectors:
        b       .S1     _start
        nop     5
        .align  5
        .rept   15
        b       .S2     irp
        nop     5
        .align  5
        .endr

_start:
        ; --- control block: zero, then the magic once everything is set ---
        mvkl    .S1     CTL, A13
        mvkh    .S1     CTL, A13
        zero    .L1     A0
        stw     .D1T1   A0, *+A13[0]
        stw     .D1T1   A0, *+A13[1]
        stw     .D1T1   A0, *+A13[2]
        stw     .D1T1   A0, *+A13[3]
        stw     .D1T1   A0, *+A13[4]

        ; --- silence in both halves (64 words from PP) ---
        mvkl    .S1     PP, A6
        mvkh    .S1     PP, A6
        mvk     .S2     64, B0
clear:  stw     .D1T1   A0, *A6++
        sub     .L2     B0, 1, B0
  [B0]  b       .S1     clear
        nop     5

        ; --- PaRAM: set 3 plays half 0 and links to 65 (half 1), 65 links to
        ;     64 (half 0 again), 64 to 65 ---
        mvkl    .S1     SET3, A4
        mvkh    .S1     SET3, A4
        mvkl    .S1     PP, A5
        mvkh    .S1     PP, A5
        mvkl    .S1     LINK65, A6
        mvkh    .S1     LINK65, A6
        mvkl    .S2     ret1, B3
        mvkh    .S2     ret1, B3
        b       .S1     param
        nop     5
ret1:   mvkl    .S1     SET64, A4
        mvkh    .S1     SET64, A4
        mvkl    .S2     ret2, B3
        mvkh    .S2     ret2, B3
        b       .S1     param
        nop     5
ret2:   mvkl    .S1     SET65, A4
        mvkh    .S1     SET65, A4
        addk    .S1     0x80, A5
        mvkl    .S1     LINK64, A6
        mvkh    .S1     LINK64, A6
        mvkl    .S2     ret3, B3
        mvkh    .S2     ret3, B3
        b       .S1     param
        nop     5

        ; --- channel 3: its completion interrupt, then its event ---
ret3:   mvk     .S1     8, A0
        mvkl    .S1     IESR, A4
        mvkh    .S1     IESR, A4
        stw     .D1T1   A0, *A4
        mvkl    .S1     EESR, A4
        mvkh    .S1     EESR, A4
        stw     .D1T1   A0, *A4

        ; --- release McASP1's transmitter (XGBLCTL: clocks, serialisers,
        ;     state machine, frame sync).  The McASP's own set-up (clocks,
        ;     format, pins) is not done yet: see docs/audio.md. ---
        mvkl    .S1     0x1F00, A0
        mvkl    .S1     XGBLCTL1, A4
        mvkh    .S1     XGBLCTL1, A4
        stw     .D1T1   A0, *A4

        ; --- the EDMA's interrupt on: ISTP, IER (NMIE + INT8), CSR GIE ---
        mvkl    .S1     vectors, A0
        mvkh    .S1     vectors, A0
        mvc     .S2X    A0, ISTP
        mvk     .S1     0x102, A0
        mvc     .S2X    A0, IER
        mvc     .S2     CSR, B1
        or      .L2     1, B1, B1
        mvc     .S2     B1, CSR

        ; --- running ---
        mvkl    .S1     0x314A4446, A0      ; "FDJ1"
        mvkh    .S1     0x314A4446, A0
        stw     .D1T1   A0, *+A13[0]

        mvkl    .S1     IPR, A10
        mvkh    .S1     IPR, A10
        mvkl    .S1     ICR, A11
        mvkh    .S1     ICR, A11
        mvkl    .S1     RING, A12
        mvkh    .S1     RING, A12
        mvkl    .S1     8191, A7            ; ring index mask
        mvkh    .S1     8191, A7
        zero    .L1     A14                 ; halves finished: its low bit is the free half

loop:   ldw     .D1T1   *+A13[4], A8        ; asked to stop: interrupts off, back to the monitor
        mvkl    .S1     STOP, A9
        mvkh    .S1     STOP, A9
        nop     2
        cmpeq   .L1     A8, A9, A1
  [A1]  mvkl    .S2     MONITOR, B4
  [A1]  mvkh    .S2     MONITOR, B4
  [A1]  b       .S2     B4
        nop     5
        ldw     .D1T1   *A10, A8            ; IPR
        nop     4
        extu    .S1     A8, 28, 31, A1      ; TCC 3: a half played
  [!A1] b       .S1     loop
        nop     5

        and     .L1     1, A14, A2
        mvkl    .S1     PP, A6
        mvkh    .S1     PP, A6
  [A2]  addk    .S1     0x80, A6
        ldw     .D1T1   *+A13[1], A4        ; the main board's write index
        ldw     .D1T1   *+A13[2], A3        ; our read index
        nop     4
        mvk     .S2     32, B0              ; 16 frames, two words each
copy:   cmpeq   .L1     A3, A4, A1          ; empty: silence
  [A1]  zero    .L1     A5
  [!A1] ldw     .D1T1   *+A12[A3], A5
        nop     4
        stw     .D1T1   A5, *A6++
  [!A1] add     .L1     1, A3, A3
        and     .L1     A3, A7, A3
        sub     .L2     B0, 1, B0
  [B0]  b       .S1     copy
        nop     5
        stw     .D1T1   A3, *+A13[2]
        ldw     .D1T1   *+A13[3], A5        ; halves played
        nop     4
        add     .L1     1, A5, A5
        stw     .D1T1   A5, *+A13[3]
        add     .L1     1, A14, A14
        mvk     .S1     8, A5               ; done with TCC 3
        stw     .D1T1   A5, *A11
        b       .S1     loop
        nop     5

; A PaRAM set at A4: OPT, source A5, 32 four-byte arrays (16 stereo frames)
; to McASP1's data port, the source moving 4 bytes per array and the
; destination fixed, one frame (CCNT 1), linking to A6 with BCNT reloaded.
; Word layout (SPRUGP9): 0 OPT, 1 SRC, 2 BCNT:ACNT, 3 DST, 4 DSTBIDX:SRCBIDX,
; 5 BCNTRLD:LINK, 6 DSTCIDX:SRCCIDX, 7 CCNT.
param:  mvkl    .S1     OPT, A0
        mvkh    .S1     OPT, A0
        stw     .D1T1   A0, *+A4[0]
        stw     .D1T1   A5, *+A4[1]
        mvkl    .S1     ABCNT, A0
        mvkh    .S1     ABCNT, A0
        stw     .D1T1   A0, *+A4[2]
        mvkl    .S1     MCASP1_DAT, A0
        mvkh    .S1     MCASP1_DAT, A0
        stw     .D1T1   A0, *+A4[3]
        mvk     .S1     4, A0
        stw     .D1T1   A0, *+A4[4]
        mvkl    .S1     LINKRLD, A0
        mvkh    .S1     LINKRLD, A0
        or      .L1     A0, A6, A0
        stw     .D1T1   A0, *+A4[5]
        zero    .L1     A0
        stw     .D1T1   A0, *+A4[6]
        mvk     .S1     1, A0
        stw     .D1T1   A0, *+A4[7]
        b       .S2     B3
        nop     5
