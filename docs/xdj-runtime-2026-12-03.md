# FreeDJ on the XDJ-1000MK2: making it run properly (2026-12-03)

How FreeDJ, after a takeover, went from a slow, jittery deck with missed
button presses to smooth playback with no pauses. Fixing each problem
exposed the next, so they are written up in the order they were found. All
of it was measured on a real deck, after a takeover (`host/xdj_takeover.py`,
`host/xdj_freedj.py reload`), with stock firmware 1.45 stopped.

| # | Symptom on the deck | Cause | Fix | Commit |
|---|---|---|---|---|
| 1 | Slow stick loads; PLAY had to be held down | Code ran uncached | I-cache on, image linked at P1 | 3e76a5b |
| 2 | Waveform jumping back and forth | Drawing into the buffer still on screen | Wait for the flip to latch | 3e76a5b |
| 3 | Playhead jitter (screen bouncing) | Reading stock's DSP memory as our audio ring | A clocked silent sink | a5f84ba |
| 4 | Whole picture shifting sideways, worse when USB data flowed | DRAM bandwidth: every data access uncached | Operand cache on | 335b318 |
| 5 | Stick no longer mounted | Timing that only worked because the code was slow | Real waits (FRDY, timed delays) | 7eea542 |
| 6 | Screen paused about once a second during playback | Stick read one 512-byte sector per SCSI command | 32 KB per command | 83ab223 |
| 7 | (not a bug) MP3 decoder swapped | backspin-dj/mpeg-decoders replaces minimp3 | | 83ab223 |

## 1. Uncached: about 25x slow

**Symptom.** USB loads were slow, and PLAY had to be held down before the
deck noticed it.

**Cause.** FreeDJ was linked at, and ran from, P2 (`0xA8000000`), the SH-4A's
uncached alias of DRAM. Every instruction fetch was a DRAM access. One pass
of the main loop took about 240 ms, nearly all of it the screen draw. The
panel is read once a pass, and a press shorter than a pass was never seen.
(`docs/performance.md` measured the same factor for the screen payload: 242
ms uncached against 9.5 ms cached.)

**Fix.**
- The image is linked at P1 (`LINK_ORG := 0x88000000`).
- `main/start.S` is still entered at P2 (`0xA8000800`; the takeover and the
  emulator both jump there). From P2, as the SH-4A requires for a CCR change,
  it turns the caches on, then jumps up to the P1 copy of itself.
- At this stage only the instruction cache was turned on
  (`CCR = ICI | ICE`, 0x900).

**Result.** Buttons respond at once. That exposed 2, 3 and 4.

## 2. The flip didn't wait for the frame

**Symptom.** The waveform jumped back and forth.

**Cause.** The screen double-buffers through the LCDC's two register sets:
- Load the hidden set's start address (`LDSA1R` / `LDSA1R_2`).
- Toggle `LDRCNTR.MRS`.

The switch only latches at the next frame start. Until then the old buffer is
still on screen. The slow build never drew the next frame that soon. The
fast one drew straight into the visible buffer, so old and new frames
showed by turns.

**Fix.** After each flip, `screen_lcdc.cpp` waits for the scan line
(`LDSR` bits 24:16) to wrap back to the top, 25 ms at most. This is the
vsync the screen payload found on this deck; `LDINTR`'s status bits are no
use, because stock's handler cleared them and nothing sets them now.

## 3. Playhead jitter: reading someone else's DSP memory

**Symptom.** Once the flip was fixed, the playhead and waveform still
bounced every frame.

**Cause.** The engine places the playhead at the decode position minus the
audio still queued for the DAC (`heardMs()` subtracts `dsp::queued()`).
`queued()` reads our DSP program's ring pointers over the C6747 host port.
But after a takeover our DSP program isn't running: stock's still is. A
reset from the host port hangs the bus (`RSCTRL`; never do this). So the
"ring pointers" were stock's own variables at those addresses, changing
every frame, and the playhead moved with them.

**Fix.** When our program didn't start, `dsp_c6747.cpp` leaves the host
port alone and a silent sink stands in. It takes 44.1 kHz of frames by the
TMU clock, so the deck plays, scrolls and keeps time without sound. Audio
on the deck is still open (see "Still open").

## 4. Picture shifting sideways: memory bandwidth

**Symptom.** The whole picture jumped left and right, and shifted further
whenever USB data was moving.

**Cause.** The LCDC fetches every scan line from DRAM. If the bus is busy,
its FIFO runs dry and the line comes out shifted. With only the I-cache on,
every load and store (stack, globals, the peaks, everything) was its own
DRAM transaction. The now-fast CPU issued them back to back:
- busy loops spinning on `tmu_us()`, with a stack push and pop each time;
- the USB FIFO copy loops.

Together they starved the LCDC. Stock runs with `CCR = 0x105` (both caches
on, copy-back), and the screen payload that drew cleanly on this deck ran
with stock's cache on. (`docs/performance.md` says stock runs with `CCR=0`.
That was a misread of the shell's byte reads; it is 0x105.)

**Fix.** `CCR = ICI | ICE | OCI | CB | OCE` (0x90D). A copy-back operand
cache needs everything the CPU shares with a DMA engine kept coherent:
- **Stack and heap:** moved to P1 (`board.h`). The heap's top had been left
  at a P2 address since step 1, so `runtime.cpp` thought the heap was about
  750 MB. That was a latent bug.
- **`.bss`:** zeroed through P2 in `start.S`, before the cache comes on. If
  it were zeroed cached, dirty lines of zeros could later be written back
  over what the Ethernet DMA had put there.
- **Ethernet:** the E-DMAC's descriptor rings and buffers are used through
  the P2 alias (`netstack.cpp`, `uncached()`).
- **Framebuffers, device registers, the DSP host port:** already P2.
- **The shell's `GO`:** jumps into a newly loaded image, so it first
  writes back and drops every dirty line. It does this through the OC
  address array (`0xF4000000 | way << 13 | line << 5`, written with V = 0),
  from P2. Without that, a stale line could land later over the new image.

The 30 fps cap I added first changed nothing and was removed: the screen
was already limited to 30 fps.

## 5. The stick stopped mounting: timing that relied on slow code

**Symptom.** With the operand cache on, the stick enumerated (device
descriptor, configuration) but every SCSI command stalled (`PIPECTR = 3`).

**Cause.** Two waits that had never really existed:
- **A delay that compiled to nothing.** The "let BSTS drop" pauses were
  loops of `(void)r16(SYSCFG)`. In C++, a cast to void doesn't read a
  volatile, and GCC warned: *conversion to void will not access object of
  type 'volatile uint16_t'*. The loops were empty. The slow code around
  them had covered the time.
- **No FRDY wait before writing the FIFO.** The R8A66597 port takes data
  only after FRDY says the selected pipe is on it. Linux's driver waits for
  it. Uncached, we never got there that early. Cached, the first words of
  the 31-byte CBW were dropped, and the stick rejected the command.

**Fix.** `tmu_delay_us(50)` for the pauses, and `fifo_write` waits up to
10 ms for FRDY.

**Lesson.** Making the code faster breaks waits that were never written
down. Look for empty or counted delay loops and for missing ready-flag
polls, and treat the compiler's volatile warnings as bugs.

## 6. Pauses once a second: one sector per SCSI command

**Symptom.** Playback ran at about 25 fps, then the screen froze and the
FPS meter fell to about 18, once a second or so.

**Measured.** `main.cpp` now times each stage of the main loop and logs the
worst pass in each 5 s summary (`loop: worst us panel … engine … screen …
shell … tasks …`). While playing:

```
loop: worst us panel 360 engine 226801 screen 24554 shell 13 tasks 4441
```

One `engine::service()` pass took 227 ms. Its decode-ahead has a 4 ms
budget, but the budget is only checked between `stream.service()` calls,
and one call could block on the file read underneath it.

**Cause.** The MP3 source reads through a 32 KB buffer (minimp3's I/O
callback over our stdio shim). At 320 kbps that refills about once every
0.8 s, which matches the period of the pauses. Each refill reached the
stick one sector at a time:
- `fat::read` copied through its one-sector cache (`sector()`), so 32 KB
  became 64 calls to `usb::read(lba, 1, …)`.
- `usb::read` capped a command at 2 sectors anyway.

Each sector was a complete Bulk-Only transaction: a 31-byte CBW out, 512
bytes in, a 13-byte CSW in, each with its own controller handshake. That
is 64 round trips per refill, about 227 ms. The decoder was never the
bottleneck. Two frames of MP3 decode cost little; the time was all spent
waiting on the stick.

The playhead showed the same thing: the track advanced 4.86 s in every
5 s, so the audio feed was falling behind.

**Fix.**
- `fat::read`: when the file position is sector-aligned and at least a
  sector is wanted, it reads as many whole sectors as are left in the
  cluster, straight into the caller's buffer, in one request. Only a
  partial head or tail goes through the sector cache.
- `usb::read`: up to 64 sectors (32 KB) per READ(10).
- `scsi()`: the data phase is read in 1 KB `bulk_in` pieces under the one
  command; the data toggle carries on between them.

**Result.** Measured on the deck, playing:

```
loop: worst us panel 1484 engine 30194 screen 25669 shell 2 tasks 4472
loop: worst us panel 1484 engine 29971 screen 26739 shell 2 tasks 41
```

| | Worst engine pass | Track advance per 5 s | Visible |
|---|---:|---:|---|
| Before (sector at a time) | 227 ms | 4.86 s | pause about once a second |
| After (32 KB per command) | 30 ms | 5.00 s | none reported |

**Was it the decoder or the block size?** The block size. Both changes
shipped in the same build (83ab223), so this rests on the measurements,
not on testing each change alone:
- The stall sat in the file read. The decode work per call (2 frames) is
  small.
- The pause period matched the 32 KB refill interval.
- The new decoder is minimp3's own algorithm (backspin derived it from
  minimp3), and its per-frame cost is about the same.

The 30 ms that remain are the one 32 KB read per refill, about 1 MB/s from
a full-speed stick. That is one dropped frame at 30 fps, every ~0.8 s.

## 7. MP3 decoder: backspin-dj/mpeg-decoders

minimp3 was replaced with backspin-dj/mpeg-decoders. It is Apache-2.0,
vendored at `p4/deck/main/third_party/mpeg-decoders` with its LICENSE,
NOTICE and the upstream commit in VERSION. It allocates nothing, needs no
`libm`, and is built `-std=c11 -ffp-contract=off`. It decodes one frame at
a time, so `stream.cpp`'s new `Mp3Source` now does what `minimp3_ex` did.
It uses the same numbers, so rekordbox's beat grids still land on the same
samples:
- **ID3v2:** skipped, using its syncsafe size, plus the footer if flagged.
- **Index:** one pass over the frame headers at open builds a table of
  frame offsets. It resyncs past junk; the first frame only counts if the
  next header follows it.
- **Xing/Info frame:** skipped. Its LAME delay + 529 is trimmed from the
  start, and its padding − 529 from the end, as `mp3dec_check_vbrtag` does.
- **Seek:** start 2 frames early, then go further back until 511 bytes of
  bit reservoir are behind the target. Decode from there and discard up to
  the exact sample.
- **Output:** float → int16 with rounding and clamping.

**Checked against minimp3_ex on the host** (a harness that includes
`stream.cpp` and decodes with both):

| Track | Length (frames, both) | Lag at 0 / 1 / 44100 / mid / near the end | Worst sample difference |
|---|---:|---|---:|
| Nostalgix – Look At Me | 7,089,232 | 0 / 0 / 0 / 0 / 0 | 1 LSB |
| ALRT – Attitude | 8,634,096 | 0 / 0 / 0 / 0 / 0 | 1 LSB |
| house.mp3 | 6,506,496 | 0 / 0 / 0 / 0 / 0 | 1 LSB |

**Emulator:** `test_perform.py` on the XDJ build, a 192 kbps MP3. It
loads, beat-jumps, plays, loops, slips and halves/doubles loops; "no
fault". One check fails: "auto-takes tempo master when playing alone".
That is network code. I couldn't establish whether it failed before this
change (the baseline build didn't link), so it is open.

## Tools added along the way

- **FPS meter:** bottom right of the deck screen, frames drawn in the last
  second (`dd_overlay`). It reads about 25 while playing: a frame costs
  19–26 ms to draw, then the loop's 10 ms panel pacing comes on top.
- **Loop probe:** each main-loop stage's worst pass per 5 s, in the console
  summary (`host/xdj_freedj.py console`).
- **`host/xdj_freedj.py`:** drains stale shell replies on connect. A reply
  left over from an earlier session had shifted every answer by one.

## Still open

- **Audio on the deck.** Our DSP program doesn't start after a takeover:
  - A reset from the host port hangs MAIN's bus.
  - Redirecting stock's INT15 vector (`0x118001E0`, `DSP_REDIRECT=1`) locks
    up the host port: `HPIA` stops taking writes.
  - Next: redirect into a few-word test program, to tell whether the
    redirect itself or our program's start-up is at fault.
- **The remaining 30 ms read.** Smaller reads spread over passes, or the
  read moved into its own coop task, would hide it.
- **`test_screen.py`:** two failures that predate this work ("one
  beat-in-bar box is lit" and the paused overview marker).
- **The CDJ-2000 emulator's stick:** "full device descriptor failed". This
  was already parked.
- **FLAC/ALAC** through backspin-dj/lossless-decoders. The ESP32 version
  never decoded FLAC: its browser lists the extension, and its TODO still
  has it.
