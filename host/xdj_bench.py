#!/usr/bin/env python3
"""Run payloads/bench.bin on the deck and report render timings.

Uploads the benchmark into the scratch gap, runs it via the GD redirect, reads
the 5 result words it leaves in the mailbox, restores GD and the gap, and
prints fill / waveform render times in microseconds with the implied frame rate.
TMU2 ticks at Pphi/4 = 10.416667 MHz on the XDJ-1000MK2.
"""
import struct, sys, time
from xdj_shell import Shell, uncached

GD_SLOT = 0x08088be4
GD_ORIGINAL = 0x09249376
STAGING = 0x08080A00
ENTRY = 0x08080A00
MBOX = 0x08080F00
GAP_LO, GAP_HI = 0x08080A00, 0x08080F30
SENTINEL = 0xB5BBB9CE
MAGIC = 0x4A444631
TICKS_PER_US = 41666667 / 4 / 1e6     # 10.4167

def main():
    blob = open('payloads/bench.bin', 'rb').read()
    if len(blob) % 4:
        blob += b'\x00' * (4 - len(blob) % 4)
    s = Shell(sys.argv[1] if len(sys.argv) > 1 else None, verbose=False, timeout=20)
    gd = uncached(GD_SLOT)
    gap_orig = None
    try:
        s.handshake(b'1.45')
        if s.read_long(gd) != GD_ORIGINAL:
            raise RuntimeError('GD not stock; abort')
        gap_orig = s.read(uncached(GAP_LO), GAP_HI - GAP_LO)
        s.write_long(uncached(MBOX), SENTINEL)
        s.write_bytes(uncached(STAGING), blob)
        if s.read(uncached(STAGING), len(blob)) != blob:
            raise RuntimeError('upload readback mismatch')
        s.write_long(gd, uncached(ENTRY))
        s.exchange('GD')
        w = [s.read_long(uncached(MBOX) + 4 * i) for i in range(11)]
        if w[0] != MAGIC:
            raise RuntimeError(f'mailbox[0]={w[0]:#x}, expected MAGIC; run did not complete')
        fill_ticks, filln, wave_ticks, waven = w[1], w[2], w[3], w[4]
        fill_us = fill_ticks / TICKS_PER_US / filln
        wave_us = wave_ticks / TICKS_PER_US / waven
        print(f'full-screen 800x480 uncached fill : {fill_us:8.0f} us/frame  '
              f'({1e6/fill_us:5.1f} fps, {filln} samples)')
        print(f'waveform render (bg+wave+playhead) : {wave_us:8.0f} us/frame  '
              f'({1e6/wave_us:5.1f} fps, {waven} samples)')
        cfill_us = w[5] / TICKS_PER_US / w[6]
        print(f'full-screen 800x480 CACHED  fill  : {cfill_us:8.0f} us/frame  '
              f'({1e6/cfill_us:5.1f} fps, {w[6]} samples)')
        print(f'  -> cached vs uncached speedup: {fill_us/cfill_us:.1f}x')
        f32_us = w[7] / TICKS_PER_US / w[8]
        print(f'full-screen 800x480 32-bit  fill  : {f32_us:8.0f} us/frame  '
              f'({1e6/f32_us:5.1f} fps, {w[8]} samples)')
        print(f'  -> 32-bit vs 16-bit speedup: {fill_us/f32_us:.1f}x')
        sq_us = w[9] / TICKS_PER_US / w[10]
        print(f'full-screen 800x480 STORE-QUEUE    : {sq_us:8.0f} us/frame  '
              f'({1e6/sq_us:5.1f} fps, {w[10]} samples)')
        print(f'  -> store-queue vs 16-bit speedup: {fill_us/sq_us:.1f}x')
        print(f'30 fps budget = 33333 us/frame; 60 fps = 16667 us')
    finally:
        try:
            if gap_orig is not None:
                s.blast_write(uncached(GAP_LO), gap_orig)
            s.write_long(gd, GD_ORIGINAL)
            print('GD restored' if s.read_long(gd) == GD_ORIGINAL else 'GD RESTORE FAILED -- power-cycle')
        finally:
            s.close()

if __name__ == '__main__':
    main()
