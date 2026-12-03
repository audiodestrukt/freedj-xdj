#!/usr/bin/env python3
"""Boot FreeDJ's full firmware on the physical XDJ-1000MK2, from RAM.

  1. fast-upload cdj2000/build-xdj1000mk2/main.bin (make BOARD=xdj1000mk2
     SQ=1) to 0x14800000, hash-verified (payloads/fastload.c);
  2. write payloads/takeover.c to 0x14900000 and read it back;
  3. point GD at it and send GD. The takeover stops stock (interrupts, DMA,
     Ethernet DMA, caches), copies the image to DRAM base 0x08000000 and
     jumps to 0x08000800, as the bootloader would.

Nothing writes flash. After step 3 the deck is FreeDJ's: stock's USB shell
is gone until a power cycle, which boots stock again. Rehearsed in the
emulator by host/test_takeover_emu.py.

  python3 host/xdj_takeover.py          # dry run: build and check only
  python3 host/xdj_takeover.py --run    # take the deck over
"""
import argparse, os, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xdj_bigscreen as b
from xdj_fastload import fast_upload
from xdj_probe import reports
from xdj_shell import Shell, uncached

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
IMG = os.path.join(ROOT, 'cdj2000', 'build-xdj1000mk2', 'main.bin')
STAGE, TAKEOVER, ARGS = 0x14800000, 0x14900000, 0x148FFF00


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--run', action='store_true')
    ap.add_argument('--no-build', action='store_true', help='use main.bin as it is')
    ap.add_argument('--sq', type=int, choices=(0, 1), default=1, help='store-queue blitter (SQ=1, the deployable build) or plain stores')
    a = ap.parse_args()
    if not a.no_build:
        subprocess.run(['make', '-s', '-C', os.path.join(ROOT, 'cdj2000'), 'BOARD=xdj1000mk2', f'SQ={a.sq}'], check=True)
    b.make('fastload.bin', 'takeover.bin')
    img = b.padded(open(IMG, 'rb').read())
    take = b.padded(open(os.path.join(b.PAYLOADS, 'takeover.bin'), 'rb').read())
    if STAGE + len(img) > TAKEOVER:
        raise RuntimeError('image overlaps the takeover')
    print(f'image {len(img)} bytes -> staged {STAGE:#x}, copied to 0x08000000, entered 0x08000800')
    print(f'takeover {len(take)} bytes at {TAKEOVER:#x}')
    if not a.run:
        print('dry run; pass --run to take the deck over')
        return 0
    with Shell(verbose=False) as s:
        print('version', s.handshake())
        if s.read(uncached(b.GAP_LO), 0x100) != b'\xff' * 0x100:
            raise RuntimeError('scratch gap is not 0xFF filler; check it before running')
        print('-- fast upload of the image --')
        fast_upload(s, STAGE, img)
        print('-- takeover code --')
        s.write_bytes(uncached(TAKEOVER), take)
        if s.read(uncached(TAKEOVER), len(take)) != take:
            raise RuntimeError('takeover readback mismatch; nothing run')
        s.write_long(uncached(ARGS + 0), uncached(STAGE))
        s.write_long(uncached(ARGS + 4), len(img))
        gd = uncached(b.GD_SLOT)
        s.write_long(gd, uncached(TAKEOVER))
        if s.read_long(gd) != uncached(TAKEOVER):
            raise RuntimeError('GD hook readback failed')
        print('-- GD: handing the deck to FreeDJ --')
        for rep in reports('GD'):
            os.write(s.fd, rep)
    print('done: watch the panel. Power-cycle to return to stock.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
