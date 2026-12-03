# XDJ-1000MK2 rendering performance (measured on real hardware)

Measured 2026-12-02 on a live deck via an injected benchmark (`host/payloads/bench.c`,
run with `host/xdj_bench.py`), timing native SH-4A code with TMU2 (Pphi/4 =
10.4167 MHz). Numbers are per full 800x480 frame.

| Operation | us/frame | fps | vs 16-bit |
| --- | ---: | ---: | ---: |
| Full-screen fill, 16-bit stores, uncached (P2) | 138,000 | 7.2 | 1.0x |
| Full-screen fill, 32-bit stores, uncached (P2) | 91,500 | 10.9 | 1.5x |
| Full-screen fill, 16-bit stores, **cached** (P1) | 181,000 | 5.5 | 0.8x |
| Full-screen fill, **store queues** (SQ burst) | 17,100 | 58.4 | 8.1x |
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

> **Correction (2026-12-03):** stock runs with `CCR = 0x105` (I-cache and a
> copy-back operand cache); the 0 below was a misread. See
> `docs/xdj-runtime-2026-12-03.md`.

The stock firmware runs with the caches **disabled** (`CCR=0`) and the MMU off
(`MMUCR.AT=0`), so every access is effectively uncached -- which is why the "P1
cached" test was actually *slower* (181 ms): with no cache, that alias is just a
second uncached path. So the fix is not "use P1".

## The levers (in order of impact)

1. **Burst writes via SH-4 store queues (SQ) -- MEASURED, 8.1x -> 58 fps.** The
   fast path: assemble 32 bytes in a queue at `0xE0000000` and `pref` to burst
   them to DRAM. With `MMUCR.AT=0`, the physical target is
   `{QACR[4:2], sqaddr[25:5], 0}`. **Gotcha:** address bit 5 selects SQ0 vs SQ1,
   and each has its own QACR -- set `QACR0 == QACR1` to the framebuffer's 64 MB
   region (bits [28:26]) so consecutive bursts alternate the two queues
   correctly. The framebuffer stride (1600 B) is a multiple of 32, so every row
   start is burst-aligned. This is the port's answer for solid fills.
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
- **Yes, with store queues.** A full-screen SQ fill is 58 fps on its own; the
  write path is no longer the limiter. Remaining frame cost is the draw *compute*
  (waveform columns, glyph blits), addressable with partial/dirty-region redraw.


## Firmware integration

`deck_draw.c`'s `fill()` has the store-queue fast path for wide spans, built in
with `make BOARD=xdj1000mk2 SQ=1` (the deployable XDJ image). It is **off by
default** so the emulator suite runs the proven plain pixel path: QEMU's SQ
model does not order writeback against the normal stores drawn *on top* of a
fill in the same frame (overview marker, beat boxes), so it cannot faithfully
validate SQ. That ordering is a real hardware concern too -- SQ writeback is
asynchronous -- so `fill()` issues a drain read of the filled row after the
bursts, before any overlay store. The SQ burst sequence itself is validated on
real hardware by `host/xdj_bench.py` (8.1x). Validating the *integrated*
`fill()` on the panel is pending a full-screen-on-hardware path.
