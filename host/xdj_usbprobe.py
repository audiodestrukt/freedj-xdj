#!/usr/bin/env python3
"""Read the deck's USB0 function controller state (payloads/usbprobe.c):
which pipe carries the HID shell's endpoints, how stock reads it (CFIFO or
a DMA FIFO), and its interrupt enables. Read-only apart from the scratch gap
and the GD pointer, both restored.

  make -C host/payloads usbprobe.bin && python3 host/xdj_usbprobe.py
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xdj_bigscreen as b
from xdj_shell import Shell, uncached

OUT = 0x08080D00
NAMES = {0x00: 'SYSCFG', 0x04: 'SYSSTS0', 0x08: 'DVSTCTR0', 0x20: 'CFIFOSEL', 0x22: 'CFIFOCTR',
         0x28: 'D0FIFOSEL', 0x2A: 'D0FIFOCTR', 0x2C: 'D1FIFOSEL', 0x2E: 'D1FIFOCTR',
         0x30: 'INTENB0', 0x32: 'INTENB1', 0x36: 'BRDYENB', 0x38: 'NRDYENB', 0x3A: 'BEMPENB',
         0x40: 'INTSTS0', 0x42: 'INTSTS1', 0x46: 'BRDYSTS', 0x48: 'NRDYSTS', 0x4A: 'BEMPSTS',
         0x4C: 'FRMNUM', 0x50: 'USBADDR', 0x5C: 'DCPCFG', 0x5E: 'DCPMAXP', 0x60: 'DCPCTR', 0x64: 'PIPESEL'}
TYPES = {0: '-', 1: 'bulk', 2: 'intr', 3: 'iso'}


def main():
    code = b.padded(open(os.path.join(b.PAYLOADS, 'usbprobe.bin'), 'rb').read())
    with Shell(verbose=False) as s:
        print('version', s.handshake())
        gap = s.read(uncached(b.GAP_LO), b.GAP_HI - b.GAP_LO)
        try:
            s.write_long(uncached(b.SCREEN_MBOX), b.SENTINEL)
            s.write_bytes(uncached(b.CODE), code)
            b.hook_run(s, uncached(b.CODE), timeout=10)
            if s.read_long(uncached(b.SCREEN_MBOX)) != b.MAGIC:
                raise RuntimeError('probe did not report')
            raw = s.read(uncached(OUT), (0x38 + 54) * 2)
        finally:
            s.blast_write(uncached(b.GAP_LO), gap)
            s.write_long(uncached(b.GD_SLOT), b.GD_ORIGINAL)
            print('GD %#x, gap restored' % s.read_long(uncached(b.GD_SLOT)))
    h = struct.unpack('<%dH' % (len(raw) // 2), raw)
    for o in range(0, 0x70, 2):
        if o in NAMES:
            print(f'  {NAMES[o]:<10} {h[o // 2]:#06x}')
    print('  pipe  CFG     BUF     MAXP    PERI    CTR     -> ep dir type')
    for n in range(9):
        cfg, buf, maxp, peri, ctr, tag = h[0x38 + 6 * n: 0x38 + 6 * n + 6]
        ep, d, t = cfg & 0xF, 'IN' if cfg & 0x10 else 'OUT', TYPES[cfg >> 14]
        print(f'  {tag:<5} {cfg:#06x}  {buf:#06x}  {maxp:#06x}  {peri:#06x}  {ctr:#06x}  -> ep{ep} {d} {t}')


if __name__ == '__main__':
    sys.exit(main())
