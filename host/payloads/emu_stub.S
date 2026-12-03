/* Emulator harness for screen_full.c: stands in for the stock firmware.
 * Linked first at 0xA8000000 so the flat image's entry (0xA8000800) is _stub.
 * Sets the LCDC up the way stock leaves it (the two live framebuffers at
 * 0x14600000 / 0x146BB800, stride 0x640, display on), writes the payload's
 * arguments, calls _start, then parks. Test only: never uploaded to a deck.
 */
    .section .text.startup, "ax"   /* ahead of screen_full.c _start, which pins itself there too */
    .space 0x800
    .global _stub
_stub:
    mov.l   .Llcdc, r1
    mov.l   .Lfb0, r0
    mov.l   .Lo_sa1, r2
    add     r1, r2
    mov.l   r0, @r2              /* LDSA1R */
    mov.l   .Lfb1, r0
    mov.l   .Lo_sa2, r2
    add     r1, r2
    mov.l   r0, @r2              /* LDSA1R_2 */
    mov.l   .Lstride, r0
    mov.l   .Lo_mlsr, r2
    add     r1, r2
    mov.l   r0, @r2              /* LDMLSR */
    mov     #0, r0
    mov.l   .Lo_rcnt, r2
    add     r1, r2
    mov.l   r0, @r2              /* LDRCNTR: buffer 0 */
    mov     #1, r0
    mov.l   .Lo_cnt, r2
    add     r1, r2
    mov.l   r0, @r2              /* LDCNTR: display on */
    mov.l   .Largs, r2
    mov.l   .Lframes, r0
    mov.l   r0, @r2              /* A[0] frames */
    mov.l   .Lbudget, r0
    mov.l   r0, @(4, r2)         /* A[1] tick budget */
    mov.l   .Lentry, r0
    jsr     @r0
    nop
1:  bra     1b
    nop
    .align 2
.Llcdc:   .long 0xFE940000
.Lo_sa1:  .long 0x430
.Lo_sa2:  .long 0x2430
.Lo_mlsr: .long 0x438
.Lo_cnt:  .long 0x474
.Lo_rcnt: .long 0x478
.Lfb0:    .long 0x14600000
.Lfb1:    .long 0x146BB800
.Lstride: .long 0x640
.Largs:   .long 0xA8080A00
.Lframes: .long 9
.Lbudget: .long 0x7FFFFFFF
.Lentry:  .long _start
