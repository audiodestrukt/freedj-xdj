#!/usr/bin/env python3
"""Hand-assembled SH-4A returning probe payload.

Layout, relative to the staging base (all little-endian):

      0x00  d0 02     mov.l   @(8,PC),r0      ; r0 = MAGIC   (literal at 0x0c)
      0x02  d1 03     mov.l   @(12,PC),r1     ; r1 = MAILBOX (literal at 0x10)
      0x04  21 02     mov.l   r0,@r1          ; *MAILBOX = MAGIC
      0x06  00 0b     rts
      0x08  00 09     nop                     ; delay slot
      0x0a  00 09     nop                     ; pad to 4-byte literal alignment
      0x0c  MAGIC
      0x10  MAILBOX   (a P2 uncached alias, so the store is immediately visible)
      0x14  mailbox word

r0 and r1 are caller-saved scratch under the SH ABI, and the stock GD handler
is invoked with jsr and takes no arguments, so clobbering them is safe and the
rts returns to the parser exactly as the stock `rts; nop` handler does.

PC-relative note: mov.l @(disp,PC),Rn resolves to (PC & ~3) + 4 + disp*4.
"""
import struct

MAGIC = 0x4A444631          # bytes 31 46 44 4a
SENTINEL = MAGIC ^ 0xFFFFFFFF   # pre-filled so "already magic" can't pass
CODE_LENGTH = 0x14          # code + literals, before the mailbox word
MAILBOX_OFFSET = 0x14
REGION_LENGTH = 0x18        # total bytes the probe touches


def build(staging, mailbox_alias):
    """Return the 0x18-byte region image for a payload based at `staging`."""
    if staging % 4:
        raise ValueError(f'staging {staging:#x} must be 4-byte aligned')
    if mailbox_alias % 4:
        raise ValueError(f'mailbox {mailbox_alias:#x} must be 4-byte aligned')
    code = bytes([
        0x02, 0xD0,   # mov.l @(8,PC),r0
        0x03, 0xD1,   # mov.l @(12,PC),r1
        0x02, 0x21,   # mov.l r0,@r1
        0x0B, 0x00,   # rts
        0x09, 0x00,   # nop
        0x09, 0x00,   # nop (alignment pad)
    ])
    image = code + struct.pack('<II', MAGIC, mailbox_alias) + struct.pack('<I', SENTINEL)
    assert len(image) == REGION_LENGTH, len(image)
    # Check the two PC-relative displacements actually land on the literals.
    for pc, disp, want in ((0x00, 2, 0x0C), (0x02, 3, 0x10)):
        assert (pc & ~3) + 4 + disp * 4 == want, (pc, disp, want)
    return image


def disassemble(image, base=0):
    """Verify the encoding with capstone, if available. Returns text or None."""
    try:
        from capstone import Cs, CS_ARCH_SH, CS_MODE_SH4A, CS_MODE_LITTLE_ENDIAN
    except ImportError:
        return None
    md = Cs(CS_ARCH_SH, CS_MODE_SH4A | CS_MODE_LITTLE_ENDIAN)
    lines = []
    for ins in md.disasm(image[:CODE_LENGTH], base):
        lines.append(f'  {ins.address:#06x}  {ins.bytes.hex():<8} {ins.mnemonic} {ins.op_str}')
    return '\n'.join(lines)


if __name__ == '__main__':
    import sys
    staging = int(sys.argv[1], 16) if len(sys.argv) > 1 else 0xA0000000
    mailbox = staging + MAILBOX_OFFSET
    image = build(staging, mailbox)
    print(f'staging {staging:#010x}  mailbox {mailbox:#010x}  magic {MAGIC:#010x}')
    print(f'region  {len(image)} bytes: {image.hex()}')
    text = disassemble(image, staging)
    print(text if text else '  (capstone unavailable; encoding not independently checked)')
