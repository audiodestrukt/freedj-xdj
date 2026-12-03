# How the XDJ-1000MK2 screen gets 60 fps

Measured on the real deck, 2026-12-02. The tool is `host/xdj_bigscreen.py`
and the payload is `host/payloads/screen_full.c`. The procedure and the raw
logs are in `docs/usb-bootstrap-handoff.md`.

**Result:** the full FreeDJ deck screen is drawn in **9.5 ms**. With double
buffering and vsync it reaches the panel at **58.5 frames/s**, with no tearing
(293 of 293 flips locked to the frame start).

## There is no Blackfin and no serial screen link on the XDJ

The Blackfin display processor belongs to the **CDJ-2000**. There, the SH7763
main CPU never touches pixels. It sends a small deck *state* (`sl_state`:
position, tempo, cue points) in 512-byte packets over SPORT1 to an ADSP-BF531.
The Blackfin draws the 480×255 screen itself (`gui/gui.c`) and feeds it to the
panel over PPI DMA. That link's problems are in [blackfin-dma.md](blackfin-dma.md).

The **XDJ-1000MK2** has none of that. Its SH7724 (SH-4A) has an LCD
controller built in, at `0xFE940000`. The display path is simple:

```
SH-4A CPU --draws--> framebuffer in main DRAM --LCDC DMA, every 16.7 ms--> 800x480 panel
```

- The framebuffer is plain DRAM: 800×480 RGB565, 750 KB (`0xBB800` bytes).
  Stock uses two of them, at `0x14600000` and `0x146BB800`.
- The LCDC reads the buffer named by the selected register set by itself,
  about 60 times a second. That is about 45 MB/s of DRAM traffic that the CPU
  does not see.
- The CPU writes pixels straight into DRAM. Nothing is sent over a link, so
  there is no link bandwidth limit.

**The only slow link is USB, and it isn't in the display path.** The deck's
diagnostic shell takes 4 bytes per USB report, about 3.4 KB/s. That limit
applies only to *uploading the program* (267 KB, about 68 s). Once the
program is on the deck it runs at full CPU and memory speed.

## Why it was 4 fps at first and 106 fps now

| run | ms/frame | what changed |
|---|---|---|
| payload run from the P2 (uncached) alias | 228–242 | every instruction fetch and every peaks read went to DRAM |
| run from the P1 (cached) alias | **9.5** | I-cache and operand cache, as stock already has them |

Stock runs with **CCR = 0x105**: the instruction cache is on, and the operand
cache is on in copy-back mode. The shell's byte reads showed the register as
0, which is wrong; a 32-bit read (`host/payloads/regs.c`) shows the real
value.

The payload links at P1 and keeps stock's settings. It does three things:

- Sets CCR.ICI from P2. The I-cache never holds dirty data, so invalidating it
  is safe.
- Runs `ocbi` over its own freshly uploaded image.
- Runs `ocbwb` over the profile before it returns.

**It must never set OCI or clear OCE while stock is alive.** That throws away
stock's dirty cache lines, and it wedged the deck once.

Pixels still go to the framebuffer through the uncached P2 alias, so the LCDC
always sees them. Wide fills use the SH-4 store queues (`-DDD_SQ`): 32-byte
bursts, measured at 8× naive stores.

Where the 9.5 ms goes (on-deck profile, `-DDD_PROF`):

| stage | ms | share |
|---|---|---|
| waveform columns | 3.8 | 40% |
| overview | 2.6 | 28% |
| info row (text, 3800 anti-aliased pixels) | 1.8 | 19% |
| top bar | 0.5 | 5% |
| waveform background fill | 0.5 | 5% |
| ticks, cue, hot cues, gaps | 0.2 | 2% |

## Tear-free: double buffering on the LCDC

The first runs drew into the buffer on screen, so the panel scanned out a
half-drawn frame. The display reads top to bottom while the waveform is
redrawn left to right, so the boundary between them showed up as a moving
diagonal flicker.

**LCDC registers:**

- `LDRCNTR` bit 1 (MRS) selects which register set the LCDC scans:
  `LDSA1R` (`+0x430`) or its mirror `LDSA1R_2` (`+0x2430`).
- The selection takes effect at the next frame start.
- Stock leaves **both** sets pointing at `0x14600000`. It loads the hidden one
  only just before it flips.

**What the payload does each frame:**

1. Draw into the buffer that is not on screen.
2. Write that buffer's address into the register set that is not selected.
3. Toggle `LDRCNTR.MRS`.
4. Wait for the next frame start. The new set has now latched, the old buffer
   is off screen, and the payload can draw into it.

**Finding the frame start (vsync).** Hardware results:

| signal | what happened on the deck |
|---|---|
| `LDRCNTR.MRC` (bit 0) | never follows MRS; useless |
| `LDINTR` VSS (bit 1) | never set: its interrupt isn't enabled |
| `LDINTR` FS (bit 2, frame end) | set, but stock's frame-end interrupt handler clears it within microseconds; we saw it twice in 50 ms |
| **`LDSR` (`+0x46C`) bits 24:16** | **the current scan line, 0..0x1FF, read live.** When it wraps back to the top, a new frame has started. Stock can't clear it. |

The payload uses the scan-line wrap: 293 of 293 flips synced, 0 timeouts,
7.3 ms average wait. Drawing takes 9.5 ms of each 16.7 ms frame, so it holds
one frame per refresh: 58.5 frames/s shown. Stock's buffer selection is
restored before the payload returns.

## Known issues (as of this write-up)

- **Uneven scrolling and smeared beat ticks.** The XDJ layout is 6 ms per
  pixel. At 16.7 ms per frame, the waveform moves 2.78 pixels per frame, in
  uneven steps of 2, 3, 3.
  - Each frame also re-samples the waveform at a position that isn't on a
    pixel boundary, so the columns shimmer.
  - The beat ticks are placed from times rounded to whole milliseconds, then
    divided with truncation toward zero, so they drift a pixel against the
    waveform under them.
  - Fix: snap the drawing position to whole pixels, and place the ticks with
    the same microsecond arithmetic as the waveform. Steps of 2 and 3 pixels
    remain unless the zoom divides the frame time evenly. Thin 1-pixel lines
    moving 3 pixels a frame also blur on any LCD.
- **The payload holds the CPU.** Stock is frozen while it draws, which is fine
  for a test. FreeDJ proper owns the CPU, and gets a real frame-end interrupt
  instead of polling.
- **USB upload speed.** See "Speeding up uploads" in
  `docs/usb-bootstrap-handoff.md`.
