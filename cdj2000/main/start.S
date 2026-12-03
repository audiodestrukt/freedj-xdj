/* Entry: the loader leaves SR = MD 1, BL 1, IMASK 15, bank 0, and SP at the
 * top of DRAM.  Set our own stack anyway, set the FPU's mode (the loader
 * leaves it in single precision, and GCC switches with fpchg from double),
 * zero .bss, run the static constructors, run main(). */
#include "board.h"
    .section .head, "a"
    .ascii  "freedj main image for the " BOARD_NAME "\0"

    .section .text.start, "ax"
    .global _start
_start:
#if BOARD_XDJ1000MK2
    /* Entered at P2 (0xA8000800), linked at P1 (0x88000800). Still at P2:
     * zero .bss through P2 (so no line of it sits dirty in the operand
     * cache over the Ethernet's DMA rings), then the caches on, as stock
     * runs them: CCR = ICI | ICE | OCI | CB | OCE (copy-back). Then on at
     * the cached alias. Device memory (the framebuffers, the DMA rings,
     * the host port) is reached through P2. With the operand cache off,
     * every stack access was a DRAM cycle: busy loops starved the LCDC and
     * the picture shifted sideways. */
    mov.l   p2bit, r3
    mov.l   bss_start, r1
    or      r3, r1
    mov.l   bss_end, r2
    or      r3, r2
    mov     #0, r0
4:  cmp/hs  r2, r1
    bt      5f
    mov.l   r0, @r1
    bra     4b
    add     #4, r1
5:  mov.l   ccr_reg, r1
    mov.l   ccr_on, r0
    mov.l   r0, @r1
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    mov.l   cached, r0
    jmp     @r0
    nop
    .align 2
ccr_reg:    .long 0xFF00001C
ccr_on:     .long 0x0000090D
p2bit:      .long 0x20000000
cached:     .long 1f
1:
#endif
    mov.l   stack_top, r15
    mov.l   fpscr_init, r0      /* the FPU as GCC's SH-4 code expects it at entry: */
    lds     r0, fpscr           /* double precision (PR), round to nearest, no traps */
#if !BOARD_XDJ1000MK2                   /* (the XDJ zeroed it at P2, above) */
    mov.l   bss_start, r1
    mov.l   bss_end, r2
    mov     #0, r0
1:  cmp/hs  r2, r1
    bt      2f
    mov.l   r0, @r1
    bra     1b
    add     #4, r1
2:
#endif
    mov.l   ctors_addr, r0  /* static constructors */
    jsr     @r0
    nop
    mov.l   main_addr, r0
    jsr     @r0
    nop
3:  bra     3b          /* main returned: stay here */
    nop

    .align 2
stack_top:  .long BOARD_STACK_TOP
fpscr_init: .long 0x00080000
bss_start:  .long _bss_start
bss_end:    .long _bss_end
main_addr:  .long main
ctors_addr: .long run_constructors

    .section .note.GNU-stack, "", @progbits
