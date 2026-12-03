/* Emulator rehearsal of the takeover (host/test_takeover_emu.py): -kernel
 * entry at 0xA8000800 standing in for stock + the GD redirect. Writes the
 * takeover's args (image staged at 0x14800000, length from IMG_LEN) into the
 * scratch gap and jumps to the takeover at 0xB4900000, which copies the image
 * over this stub and starts it. Test only. */
    .text
    .space 0x800
    .global _stub
_stub:
    mov.l   .Largs, r1
    mov.l   .Lsrc, r0
    mov.l   r0, @r1
    mov.l   .Llen, r0
    mov.l   r0, @(4, r1)
    mov.l   .Ltake, r0
    jmp     @r0
    nop
    .align 2
.Largs: .long 0xB48FFF00
.Lsrc:  .long 0xB4800000
.Llen:  .long IMG_LEN
.Ltake: .long 0xB4900000
