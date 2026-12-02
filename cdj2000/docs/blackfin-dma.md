# The Blackfin's DMA: screen-link packet loss and swap timing

CDJ-2000 only. The XDJ-1000MK2 has no Blackfin: the SH7724 draws through its
own LCDC (`main/screen_lcdc.cpp`).

**Status (2026-12-02): open.** Both problems below pass in the emulator and
are expected to fail on a real deck. Nothing here is fixed yet.

## Summary

The display processor's program (`gui/gui.c`) loses screen-link packets on
real hardware: it arms SPORT1's receive DMA for one packet at a time and
re-arms only between frames. This is the same class of failure the earlier
CDJ-2000 emulator work hit ("the screen stayed black"). The emulator used
here hides it. Separately, the framebuffer swap is never confirmed before
the old buffer is redrawn.

## How it was handled before (cdj2000-emulator)

The earlier work ran the **stock** Blackfin firmware in a patched GNU
Blackfin simulator. Every fix was in the **simulator**, none in Blackfin code,
because the stock firmware was right and the model was wrong. See
<https://github.com/cdj2k-revival/cdj2000-emulator/blob/main/patches/README.md>
("`dv-bfin_dma.c` — DMA interrupt delivery", "`dv-bfin_ppi.c` — the link's
frame ceiling") and the "A later reproducible communication failure"
paragraph of its `RUNNING.md`.

1. **DMA interrupt delivery** (patch 02, `dv-bfin_dma.c`). Upstream raised the
   interrupt before setting `DMA_DONE`, raised it on every row of a 2D
   transfer, and never cleared it: the DMA3 handler read a zero status and
   re-entered for ever. Fixed: DONE before the interrupt, one interrupt at the
   last 2D row, level-sensitive until DONE/ERR is acknowledged in
   `IRQ_STATUS` (so a short pulse can't be lost and leave a receive task
   asleep).
2. **SIC interrupt-mask write order** (patch 07). A duplicate interrupt
   cancelled a freshly armed payload receive. After the fix the stock GUI
   opened UTILITY and a 128-test native/input/transport suite passed.
3. **Link delivery** (`dv-bfin_ppi.c`). Frame ceiling 512 -> 4096 bytes, 16
   recyclable slots instead of 8, and the last announced answer handed over
   again when the firmware re-arms for it. "Fresh-only" delivery (patch 05)
   stayed diagnostic-only.
4. **`BFIN_SPORT_RX_US`** (off by default) delays an armed receive's
   arrival. At 200 us on the record receives the screen stayed black until
   t94: losing a packet between arm and handler leaves the screen black.

The detailed trace (`NXS_GUI_STALL.md`) is referenced by that repo's README
and RUNNING.md but was never committed, and the commit those docs cite
(`69d0d88`) was squashed away on merge.

**What carries over:** the QEMU Blackfin model used here
(`cdj-nxs2/hw/cdj/bfin/bf531.c`) already has fix 1's semantics, and
`gui.c` polls `DMA_DONE` rather than taking the interrupt, so 1 and 2 don't
affect us. Fix 4's lesson does: our own code has the arm/handler gap.

## Problem 1: packets lost while the receiver is unarmed

- `rx_arm()` sets DMA3 (SPORT1 RX) for exactly one 512-byte packet
  (`SL_PACKET`), FLOW stop: the channel halts when the packet is in.
- `rx_poll()` re-arms only from the main loop, which spends most of its time
  in `draw()`, a full 480x255 software render. The receiver is unarmed for
  the whole draw.
- The main board has no flow control: `main/screen.cpp` `send()` waits only
  for its own transmitter, then sends the next packet. A state packet and up
  to three peak packets go out back to back, ~1.4 ms each.

**Why the emulator passes:** `bf531.c` keeps a 16-packet queue
(`sport1_q`) on the Blackfin side and hands the next packet over whenever DMA3
is re-armed. Nothing is ever dropped.

**On a deck:** the SPORT receive FIFO holds a few words.

- Packets arriving during `draw()` overflow (ROVF) and are dropped.
- A re-arm landing mid-packet captures the tail of one packet and the head
  of the next; `take()` rejects it (`SL_MAGIC` not at offset 0).
- Under back-to-back traffic every later capture can stay misaligned, so
  `have_state` / `have_track` never set and **the splash stays up**: the old
  black-screen failure again.

## Problem 2: framebuffer swap not confirmed

- DMA0 feeds the PPI in 2D autobuffer mode. After `draw()`, `gui.c` writes the
  new buffer to `DMA0_START_ADDR`; ~33 ms later it draws into the buffer that
  was on screen.
- On a BF531 the start address is reloaded at the start of a work unit (a
  frame) and lines then scan out progressively. Nothing confirms the scanner
  has moved before the old buffer is overwritten. Safe only while the panel
  runs at ~60 Hz, and the panel's timing (`PPI_DELAY`, its sync timers) is not
  set yet.
- **Why the emulator passes:** `ppi_frame()` copies a whole frame at once and
  reads `DMA0_START_ADDR` at the *end* of the unit, so a swap is always
  clean and tearing cannot appear.

## Fix plan

1. **Keep DMA3 receiving at all times.** 2D autobuffer ring: X = 256
   halfwords (one packet), Y = N rows (e.g. 8), FLOW autobuffer. Between draws
   consume each completed row, tracked from `DMA3_CURR_Y` (or `CURR_ADDR`).
   On a bad magic, scan forward for the next `SL_MAGIC` to resynchronise. If
   a draw can outlast N packets, either raise N or break `draw()` into bands
   with an `rx_poll()` between them.
2. **Confirm the swap.** Set `DI_EN` on DMA0 and poll `DMA0_IRQ_STATUS`
   `DMA_DONE` after writing the new start address (clear it, wait for the
   next one) before drawing into the previous buffer.
3. **Make the emulator strict enough to catch it.** Add an option to
   `bf531.c` that drops SPORT1 packets arriving while DMA3 is unarmed (and
   models a mid-packet arm), instead of queueing 16; add a CDJ test that loads
   a track under heavy peak traffic and checks the screen leaves the splash.
   Land this first so the test fails before fixes 1 and 2.

## Still open before a real deck

- `gui.c` doesn't set up the Blackfin's PLL or SDRAM controller (the
  emulator has SDRAM from power-on).
- The panel's sync (`PPI_DELAY`, HSYNC/VSYNC timers) isn't matched.
- The main board's end doesn't set up the link's serial engine (docs/screen.md).
