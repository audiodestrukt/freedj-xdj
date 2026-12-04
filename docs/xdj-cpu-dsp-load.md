# XDJ-1000MK2: where the SH-4's time goes, and the move to the DSP

Written 2026-12-03, from measurements on the real deck (console lines
`deck: ... fill`, `loop: worst us ...`, and the on-screen `fps CPU DSP`
meters added in 0215acc).

## The short version

- **The SH-4 was never cheap.** Before the meters existed we had no number
  for it; the first reading (80-88 % playing) is not a regression from the
  DSP work. The screen alone is ~56 %.
- **Stems on the SH-4 only "worked" one stem at a time.** Decoding one stem
  cost ~27 % of the SH-4 (FLAC 17 %, rate conversion 10 %). Three would be
  ~80 % on top of the screen and the MP3: impossible. So the SH-4 version
  decoded only the stems you had on, and switched over when you changed the
  mix -- which is exactly where the full-track blip on unmute came from
  (nothing decoded yet for the stem you just turned on).
- **The DSP version decodes all three stems all the time**, so mutes are
  instant and there is no blip. That part is done and verified on the deck.
- **What's left on the SH-4 for stems is moving data, not decoding it**:
  ~21 % for reading pages off the stick and pushing/pulling them over the
  host port, ~8 % for copying decoded audio into the stem buffers.
- **We have no general-purpose DMA in use.** Every byte from the USB stick
  and every word over the DSP host port is moved by the CPU (see below).

## Where the time goes (playing, stems on, 5 s window)

| What | SH-4 time | Notes |
|---|---|---|
| Screen redraw | 18.5 ms/frame x 30 fps = **~56 %** | same when paused; 9.5 ms measured for a full redraw in isolation, so roughly half is recoverable |
| Stems: page in from USB + host port both ways | 1037 ms / 5 s = **~21 %** | about half each |
| Stems: decoded audio into the stem buffers | 389 ms / 5 s = **~8 %** | block copies (this commit series) cut it from frame-at-a-time |
| MP3 decode, varispeed, key lock, mix | the rest | still on the SH-4 |
| Network, panel, shell | small | |

DSP (C6747 at 300 MHz): ~0 % idle (it only feeds the DAC), and the stems'
FLAC decode on top of that while playing.

## Update: USB by DMA (c696f15)

The stick is now read by DMA, as stock does (DMAC0 ch0 on USB1's D0FIFO,
DMARS 0xAB), and stem pages come in the background while the main loop
draws. On the deck, stems playing: the USB driver's CPU time went from
1378 ms to 531 ms per 5 s, the stems' page work from 1.3-1.9 s to
0.5-1.0 s, the longest stem step from 26 ms to 4-7 ms. What's left: the
MP3's and the FAT chain's reads (still synchronous, by DMA), and the
host-port copies to and from the DSP.

## Is there DMA? (as of f30f6dc)

No -- not for any of the hot paths:

- **USB (stick reads, `cdj2000/main/usb.cpp` `bulk_in`)**: programmed I/O.
  The CPU spins on the FIFO ready bit, then copies each 512-byte packet out
  of the controller's FIFO itself, in <= 1 KB transfers. A 50 KB stem page
  is ~37 ms of CPU, most of it *waiting on the stick*, and that wait counts
  as busy. The USB controller has a DMA FIFO port we never set up.
- **DSP host port (HPI, `cdj2000/main/dsp_c6747.cpp`)**: one 32-bit word at
  a time through HPID with auto-increment, ~11.6 MB/s write / 11.2 MB/s
  read. Pages go one way, 4096-frame blocks of decoded audio come back.
- **Ethernet**: the only DMA we use, and it's built into the Ethernet MAC
  (E-DMAC descriptor rings), not the general DMAC.
- **Screen**: CPU drawing with store queues (the burst writes that made
  30 fps possible at all; see `docs/performance.md`).

The SH7724 has a general DMAC that could do the USB FIFO and the host port
copies with the CPU free in the meantime. That was never wired up: the
port went straight from "make it work" to "make it work on the deck", and
PIO was enough to make it work.

## Bugs found on the way (deck-only; the emulator showed none)

1. **McASP underrun after takeover.** Stopping stock's DMA left the DAC's
   serialiser stalled; it needs TI's restart order (EDMA event enabled
   before the serialiser clear) or the first request is lost.
2. **Dirty DSP cache lines over the next program.** A reload writes the
   new DSP image over the old one in SDRAM; the old program's dirty L1D/L2
   lines were written back afterwards, over the new FLAC CRC tables, so
   every stem page failed its CRC-8 (pads: NO MATCH). Fixed in c1501af:
   the program flushes before handing back to the monitor. Diagnosed with
   a word-sum on both sides of the host port (equal) plus the failing
   byte (0).
3. **HPI peek racing FreeDJ's own traffic.** Separate address/data shell
   commands got their address moved in between; DR/DW do both in one
   command.

The emulator models no caches, no McASP underrun and runs slower than the
deck, which is why all three only appeared on hardware.

## Plan, in order

1. **Screen: 18.5 -> ~10 ms/frame.** Biggest single cost; directly raises
   fps. Redraw only what changed, keep the static chrome.
2. **The audio engine on the DSP**: MP3 decode, varispeed, key lock and the
   stem mix (what Tom's build does: 3 stems + key lock at 14 % DSP). The
   SH-4 then streams compressed file bytes one way; nothing comes back, no
   stem buffers on the SH-4, the 8 % copy and the MP3 decode go away.
3. ~~DMA for the USB reads~~ done (c696f15). The host port could use the
   DMAC too, if anything heavy still crosses it after 2.
5. Screen ideas from the other FreeDJ builds: OpenDeck on iOS drops to
   10 fps when paused with nothing touched and parks idle threads
   (freedj-3000 a750498); the P4 deck stopped busy-waiting on its screen
   flushes (freedj-esp 2bf72a7). Here: redraw only what changed (the
   static chrome once), and idle pacing when paused.
4. AES67 with PTPv2 as the 48 kHz clock and ASRC from 44.1 kHz (needs the
   PHY's timestamps; not started).
