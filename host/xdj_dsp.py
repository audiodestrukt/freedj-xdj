#!/usr/bin/env python3
"""The XDJ-1000MK2's DSP (TI C6747) from the PC, through FreeDJ's USB shell:
the shell reads and writes the SH7724's memory, and the DSP's host port
(UHPI) is in it at 0xB8000000 (HPIC; HPIA at +0x40000; HPID at +0xC0000,
HPIA left alone). For bringing our own code up on the DSP while stock's
program still runs on it (after a takeover).

  xdj_dsp.py peek ADDR [N]     N words of DSP memory (default 8)
  xdj_dsp.py poke ADDR VALUE
  xdj_dsp.py map               which parts of L2 change, read twice
  xdj_dsp.py probe             run cdj2000/dsp/probe_c6747.s on the DSP

What stock's DSP program uses (cdj-nxs2's snapshot of a running one,
extract/dsp-module-xdj1000mk2/profile/ram_0.bin, and the deck): its vectors
at 0x11800000 (ISTP), live state all through L2 to 0x11818000, its stack
near 0x11837620, its code in SDRAM at 0xC0000000. 0x11818000-0x11820400
is unused: on the deck it holds power-on garbage (stock zeroes what it
uses on either side), and the probe goes there.
"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from xdj_freedj import FreeDJ

HPIC, HPIA, HPID = 0xB8000000, 0xB8040000, 0xB80C0000
HWOB, DSPINT = 0x00010001, 0x00020002
INT15_VEC = 0x118001E0               # stock's ISTP (0x11800000) + 15 * 32
STOCK_VEC_MVKH = 0x006002EA          # its INT15 vector's MVKH 0xC005 (at +8)
PROBE_AT, PROBE_OUT, PROBE_MAGIC = 0x11818000, 0x11818400, 0x54444A46
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Dsp:
    def __init__(self, f): self.f = f
    # The shell's DR/DW set HPIA and move the word in one command: as two
    # (LW, then RL) FreeDJ's own DSP traffic moves HPIA in between. Older
    # images lack them; then the two-command way.
    def rd(self, a):
        r = self.f.cmd(f'{a:x}DR').strip()
        if len(r) == 8: return int(r, 16)
        self.f.lw(HPIA, a); return self.f.rl(HPID)
    def wr(self, a, v):
        if self.f.cmd(f'{a:x},{v:x}DW').strip() == '': return
        self.f.lw(HPIA, a); self.f.lw(HPID, v)
    def rds(self, a, n): return [self.rd(a + 4 * i) for i in range(n)]


def branch_vec(to):
    """An interrupt vector fetch packet: B0 = to; B B0; NOP 5."""
    return [0x2A | (to & 0xFFFF) << 7, 0x6A | (to >> 16) << 7, 0x362, 0x8000, 0, 0, 0, 0]


def probe(d):
    img = open(os.path.join(ROOT, 'cdj2000/build/dsp_probe.bin'), 'rb').read()
    words = [int.from_bytes(img[i:i + 4].ljust(4, b'\0'), 'little') for i in range(0, len(img), 4)]
    vec = d.rds(INT15_VEC, 8)
    print('INT15 vector', ' '.join(f'{w:08x}' for w in vec))
    if vec[2] != STOCK_VEC_MVKH:
        print('not stock\'s vector: the DSP has been touched since the power cycle; power cycle first')
        return 1
    for i, w in enumerate(words): d.wr(PROBE_AT + 4 * i, w)
    back = d.rds(PROBE_AT, len(words))
    print('probe loaded' if back == words else f'readback differs: {back}')
    if back != words: return 1
    for i, w in enumerate(branch_vec(PROBE_AT)): d.wr(INT15_VEC + 4 * i, w)
    print('INT15 vector', ' '.join(f'{w:08x}' for w in d.rds(INT15_VEC, 8)))
    d.f.lw(HPIC, HWOB | DSPINT)
    for _ in range(6):
        time.sleep(0.3)
        m, c = d.rd(PROBE_OUT), d.rd(PROBE_OUT + 4)
        print(f'magic {m:08x}  counter {c:08x}  HPIC {d.f.rl(HPIC):08x}')
    ok = d.rd(PROBE_OUT) == PROBE_MAGIC
    print('OUR CODE RUNS ON THE DSP' if ok else 'no magic: the vector was not taken (or the DSP is stuck)')
    return 0 if ok else 1


def main():
    a = sys.argv[1:]
    if not a: print(__doc__); return 2
    n = lambda x: int(x, 0)
    with FreeDJ() as f:
        d = Dsp(f)
        if a[0] == 'peek':
            base, cnt = n(a[1]), n(a[2]) if len(a) > 2 else 8
            for i in range(0, cnt, 8):
                print(f'{base + 4 * i:08x}', ' '.join(f'{w:08x}' for w in d.rds(base + 4 * i, min(8, cnt - i))))
        elif a[0] == 'poke': d.wr(n(a[1]), n(a[2]))
        elif a[0] == 'map':
            for base in range(0x11800000, 0x11840000, 0x1000):
                x, y = d.rds(base, 4), d.rds(base, 4)
                print(f'{base:08x}', ' '.join(f'{w:08x}' for w in x), '<- changing' if x != y else '')
        elif a[0] == 'probe': return probe(d)
        else: print(__doc__); return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())
