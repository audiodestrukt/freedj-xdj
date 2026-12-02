# XDJ-1000MK2 rendering performance (measured on real hardware)

Measured 2026-12-02 on a live deck via an injected benchmark (`host/payloads/bench.c`,
run with `host/xdj_bench.py`), timing native SH-4A code with TMU2 (Pphi/4 =
10.4167 MHz). Numbers are per full 800x480 frame.

| Operation | us/frame | fps | vs 16-bit |
| --- | ---: | ---: | ---: |
| Full-screen fill, 16-bit stores, uncached (P2) | 138,000 | 7.2 | 1.0x |
| Full-screen fill, 32-bit stores, uncached (P2) | 91,500 | 10.9 | 1.5x |
| Full-screen fill, 16-bit stores, **cached** (P1) | 181,000 | 5.5 | 0.8x |
| Waveform render (bg band + columns + playhead) | 125,000 | 8.0 | - |

30 fps budget is 33,333 us/frame; 60 fps is 16,667 us.

## What this means

**The emulator hides this completely.** All 8 emulator suites pass, but the
emulator does not model DRAM write latency. On real silicon, FreeDJ's rendering
model -- a full software redraw into an **uncached** framebuffer every frame --
runs at ~7-11 fps, 3-4x short of 30 fps.

Root cause: the framebuffer write path is ~5.5 MB/s with 16-bit uncached stores.
Each store is an unbuffered single DRAM transaction (~360 ns). The firmware's
`screen_lcdc.cpp` points the LCDC at framebuffers `0xB7000000`/`0xB7100000`,
which are **P2 (non-cacheable)**, and `deck_draw.c`'s `fill()` writes one 16-bit
pixel per store -- the slowest possible combination.

**Naive caching makes it worse** (181 ms): a pure fill with no reuse hits the
write-allocate penalty -- each cache line is read from DRAM before being
overwritten, doubling traffic. So the fix is not "use P1".

## The levers (in order of impact)

1. **Burst writes via SH-4 store queues (SQ).** The architecturally-correct fast
   path: assemble 32 bytes and burst them to DRAM via `0xE0000000` + `pref`,
   bypassing the cache. Potentially 5-10x. NOT YET MEASURED -- SQ setup depends
   on the stock MMU state (MMUCR.AT / QACR0/1), so validate it at the deck with
   power-cycle access, not remotely. This is the key experiment.
2. **32-bit stores (two pixels/store).** 1.5x, free, correct in any pixel format.
   Adopted in `deck_draw.c fill()` (see that change). The dominant cost in a
   frame is the solid background fills, which this speeds up directly.
3. **Partial / dirty-region redraw.** Most of the screen is static between
   frames; only the waveform band scrolls and a few readouts change. Redrawing
   only changed regions is a large win and is independent of the write path.
4. **Do not use write-allocate cached memory for the framebuffer.**

## Open question for the port

Can the SH7724 sustain 30 fps for the full deck UI? Based on these numbers:
- Not with the current full-redraw + uncached + 16-bit model (~7 fps).
- 32-bit stores alone: ~11 fps for a full fill -- still short.
- Store queues + 32-bit + partial redraw together are the plausible path to
  30 fps. SQ throughput is the decisive unknown to measure next at the deck.
