# XDJ USB bootstrap handoff

Updated 2026-12-02. Workspace: `/home/dan/sandbox/audiodestrukt/freedj-xdj`.

Browser loader (WebHID, RAM only, runs the takeover below from Chrome):
<https://audiodestrukt.github.io/freedj-xdj/installer/> — source in `web/installer/`,
and how it works in [The WebHID loader](web-loader.md).

## Where we stopped

The physical XDJ-1000MK2 runs stock firmware **1.45**. Redirected execution
of an existing handler was shown earlier (`GD` pointer -> stock `?V`).

**Uploaded code now runs on the deck (2026-12-02).** Both a 24-byte
hand-assembled probe and a 60-byte payload compiled with the FreeDJ SH-4A
toolchain were uploaded into RAM, entered via the `GD` pointer redirect,
and returned cleanly to the stock parser, each confirmed by a mailbox marker
(`0x4A444631`). The compiled payload filled the deck's two live framebuffers
and a **solid red screen was observed on the panel**. The GD pointer and the
staging bytes were restored and verified after every run. Nothing writes flash.

Established in the process:

- **Staging:** `0x08080a00`, inside a 2164-byte `0xFF` filler gap
  (`0x0808097c`..`0x080811f0`). Static image is filler there; live RAM matched
  it byte-for-byte before writing; it took the writes and was restored after.
  Still "survived use", not "provably unowned" -- keep the save/restore.
- **Cache:** everything is addressed through the P2 uncached alias
  (`0xA0000000 | addr`) -- upload, readback, the GD pointer value, framebuffer
  stores, and the mailbox. Uploaded code fetched and ran from P2 with no cache
  maintenance, and framebuffer writes reached DRAM where the LCDC DMA scans.
- **Screen:** the stock LCDC (`0xFE940000`) is live; `LDSA1R`/`LDSA1R_2`
  read `0x14600000` / `0x146BB800` (P2 `0xB4600000` / `0xB46BB800`), stride
  `LDMLSR=0x640`, 800x480 RGB565 -- the same geometry FreeDJ's driver expects.
  A single fill flashes for ~1 frame; holding the CPU over a repeated fill
  keeps the image up with no watchdog reset seen at a few seconds.

Tools: `host/xdj_run.py` uploads an arbitrary blob, hooks `GD`, runs it,
checks the mailbox and restores, on top of `host/xdj_shell.py` (shared
transport; replies return early on CRLF). `host/payloads/screen_poke.c` is
the screen-fill payload. Remaining: a resident loader for fast bulk upload,
then takeover.

The longer-term goal is loading FreeDJ into RAM to test its USB support on
the physical deck. Rear-USB diagnostic loading and FreeDJ's USB-stick host
driver are separate pieces: the latter cannot currently provide repeated
rear-USB firmware uploads after takeover.

## Live verification in this session

Device discovery found `/dev/hidraw5`, VID/PID `2b73:0011`. The sandbox
reported it inaccessible, but running the existing probe with approved
execution outside the sandbox succeeded. Device access is therefore working
through that route; the earlier statement that this session could not
access the deck is superseded.

Command run from the repository root:

```sh
python3 host/xdj_probe.py --verify-145 --log /tmp/xdj-resume-probe.jsonl
```

Observed output:

```text
$CDJ b'E04\r\n'
?V b'1.45\r\n'
8088be0,7BR b'44 47 00 00 76 93 24 09 \r\n'
9249376,3BR b'0b 00 09 00 \r\n'
9249a36,5BR b'a1 52 0b 42 09 00 \r\n'
80897a4,fBR b'43 6f 6d 6d 75 6e 69 63 61 74 69 6f 6e 20 65 72 \r\n'
PASS: v1.45 shell table, empty GD handler, dispatch and reference string match. No memory writes performed.
```

The initial `$CDJ` response was `E04`; subsequent version and memory reads
worked. Its cause was not investigated. The raw exchange is preserved in
[usb-probe-2026-12-02.jsonl](usb-probe-2026-12-02.jsonl).
No device memory writes, hook changes, uploads, or flash operations were
performed in this resumed session.

## Existing tools and addresses

- `host/xdj_probe.py`: discovery, diagnostic handshake, version query, and
  optional known-byte checks. Uses Python's standard library and Linux hidraw.
- `host/xdj_hook_test.py`: temporarily routes `GD` to the stock version
  handler, verifies the response, then restores and checks the pointer in
  `finally`. It writes RAM only when invoked with `--run`.
- `host/xdj_analyze.py`: static command-table extraction from a local image.
- `research/shell-table-145.json`: extracted command table.
- `research/loader-findings.txt`: earlier static research; its claims that
  no live version or RAM writes have occurred are historical and superseded.

Addresses below are specific to the investigated 1.45 image:

| Item | Address / value |
| --- | --- |
| Command table | `0x08088af0`, parsed through `0xa8088af0` |
| GD handler pointer slot | `0x08088be4`, written through `0xa8088be4` |
| Original GD handler | `0x09249376` (`rts; nop`) |
| Stock version handler | `0x09248212` |
| Version table entry checked by hook test | `0xa8088b98`: `56 3f 00 00 12 82 24 09` |
| Parser dispatch | `0x09249a36` |
| LW handler | `0x09247a5c` |
| BW handler | `0x09247a3c` |
| Parsed arguments | `0x0b0001a8` |

The table has eight-byte entries: u16 command, u8 argument count, u8 radix,
u32 handler. `LW` stores its second argument to the first argument rounded
down to four-byte alignment. These details come from the earlier static
analysis; today's checks cover only the bytes shown above.

Transport: ASCII command followed by CR and NUL, padded/chunked into
64-byte HID reports, with a leading zero report selector for Linux writes.
Replies can arrive fragmented across many reports. `BR` uses an address and
a count-minus-one argument, e.g. `8088be0,7BR` reads eight bytes.

## Resume procedure

1. Work in this repository. Avoid simultaneous DJ/HID clients. Discover the
   device again; its hidraw number may change:
   `python3 host/xdj_probe.py --list`.
2. Run `--verify-145` with a fresh log filename (the tool opens logs with
   exclusive creation). If sandbox access fails, use the approved elevated
   execution route. Do not change firmware-specific pointers unless the
   live version and expected bytes match.
3. Treat the existing redirect test as an achieved milestone. If a repeat
   is needed, `python3 host/xdj_hook_test.py --run` performs a temporary RAM
   write and restores it. A failed restore requires a power cycle before
   further use, as reported by the tool.
4. Investigate stock allocation/boot code to establish a reserved region
   for a tiny payload and mailbox. Zero-filled RAM alone is not evidence
   that it is unused. Establish MMU/cache state and appropriate code/data
   aliases or cache maintenance before executing uploaded bytes.
5. Implement a bounded, returning probe: save affected bytes, upload and
   read back the payload, redirect GD last, invoke it, verify a mailbox
   marker, and restore/verify the original pointer and any temporary data.
   Preserve the stock calling convention and return path. This step is
   planned, not implemented or validated.
6. Once uploaded execution is proven, develop a small resident loader with
   bounded block upload, checksum, cache maintenance, and returning CALL.
   Keep stock USB/RTOS services alive for repeated development uploads.
7. Implement full takeover separately: reserve staging RAM, quiesce DMA
   and interrupts, relocate/copy the image, establish CPU state, and enter
   FreeDJ. Plan how to regain upload access after stock USB stops running.

The current FreeDJ image links at `0xa8000000` and enters at `0xa8000800`.
Uploading directly to that destination while stock firmware runs would
overwrite the running system. There is no validated takeover path yet.

## Build and source context

`make` selects the imported `cdj2000` target with `BOARD=xdj1000mk2`;
`make test` selects its emulator tests. Implementation is under `cdj2000/`,
with shared code under `src/` and `p4/`. See `cdj2000/README.md` for the
Docker toolchain and historical emulator results. Those results do not
establish real-board initialization or USB operation. No build or emulator
test ran during this resumed session. The prior task reported compilation
blocked by Docker Snap confinement; this has not been rechecked here.

Local stock image used for earlier static analysis (not included in repo):

```text
/home/dan/sandbox/cdj-nxs2/extract/xdj1000mk2/main_unpacked.bin
Recorded SHA256: 16928d8c34df9b22e51eb284eb003303690546f37ea3615e6b601b1e96b77571
Base: 0x08000000; little-endian SH-4A
```

The file's presence was confirmed in this session; its hash was not
recomputed. Earlier notes use `tools/xdj_*.py` paths; in this extracted
repository those scripts live under `host/`.

At handoff, repository contents were untracked in Git; no commit was made.
Previous task: `01a23511-82be-72d1-9e93-23afea1d8d9f`
(“Reverse-engineer XDJ-1000 USB”).

## 2026-12-02 session: rendering on the panel + upload speed

Confirmed on the live deck this session:

- **FreeDJ's waveform renderer ran on the panel.** `host/payloads/screen_wave.c`
  (a faithful standalone of deck_draw's draw_wave/draw_overview, colours and
  dd_xdj1000mk2 geometry, runtime-synth peaks, no font) was compiled with the
  SH-4A toolchain, uploaded, run via the GD redirect, and drew the waveform +
  overview on the 800x480 panel, then returned. ~1.1 KB, staged in the gap.
- **Framebuffers:** stock LCDC live at `0xFE940000`; `LDSA1R`/`LDSA1R_2` =
  `0x14600000` / `0x146BB800` (P2 `0xB4600000` / `0xB46BB800`), stride `0x640`.
- **Fast upload:** `Shell.blast_write` pipelines `LW` reports without waiting
  per reply (drain IN every 64), ~870 words/s = 3.4 KiB/s, vs ~10 words/s
  word-by-word. Integrity by on-deck checksum (`host/payloads/checksum.c`),
  not a 265 KB readback. Tools: `host/xdj_run.py` (blob runner, --entry),
  `host/xdj_bigscreen.py` (blast + checksum + run), `host/xdj_speedtest.py`.

Open issues / next:

- **The full real screen (dd_draw + 257 KB font = 265 KB) is NOT yet shown.**
  It builds (`host/payloads/screen_full.c`, entry via -lgcc at link addr) and
  the upload/verify path works, but it needs a large free staging region and
  the one tried (`0x0A900000`) was not actually free this boot -- the precheck
  (sample the span for 0xAA) correctly aborted before writing. Coarse 0xAA
  scans give false positives; a used byte anywhere in the span would crash.
- **A long CPU hold wedged the stock shell once** (REP=10 full-screen redraws);
  recovered by power cycle. Keep holds short; work promptly after power-on.
- **Resident fast-loader (step 6) findings:** shell has no block-write and
  executes only one command per HID report, so blast already saturates the
  ~1 ms USB frame. More speed needs a resident handler reading the raw report
  buffer (dense hex/report, ~10x ceiling). The parser (`0x09249a36` dispatch)
  receives the line buffer as an argument; the raw USB report buffer lives in
  the USB read loop (not yet located). Working RAM is around `0x0b00xxxx`
  (parsed args `0x0b0001a8`, state byte `0x0b0017f8`).

## Next on-deck run: the full screen, timed (prepared 2026-12-02)

The blocker above (no known-free 300 KB staging region) is now handled on
the deck instead of guessed:

- `host/payloads/scan.c` finds the longest run of `0xAA` words on the deck,
  dense (every word), in 2 MB chunks so no CPU hold is long; runs are joined
  across chunks.
- `host/payloads/Makefile` builds the payloads reproducibly (the port's
  Docker toolchain) and links `screen_full` at the base the scan picked.
- `host/payloads/screen_full.c` was rebuilt against today's `dd_frame` (the
  old positional initialiser would now put `1` in the colour pointer and
  crash), clears its own `.bss` (staging RAM reads `0xAA`), uses the
  store-queue blitter, scrolls the waveform, and times every `dd_draw` with
  TMU2 under a frame count and a tick budget.
- `host/xdj_bigscreen.py --run`: preflight -> scan -> build at that base ->
  re-check span -> upload (~80 s) -> re-check `.bss` still free -> on-deck
  checksum -> run -> print avg/min/max ms per frame and fps -> restore GD
  and the scratch gap. Any failed check aborts before the payload runs.
- `host/test_payload_emu.py` runs the same payload in the XDJ emulator under
  a stand-in for stock (`emu_stub.S`): passes (9 frames, mailbox, the deck
  screen on the panel). Not shown there: store-queue timing, real frame cost.

Procedure at the deck (power-cycle first, run promptly after boot):

```sh
python3 host/xdj_probe.py --list                 # find the hidraw node
python3 host/xdj_probe.py --verify-145 --log /tmp/xdj-$(date +%s).jsonl
python3 host/xdj_bigscreen.py                    # dry run: builds, prints the plan
python3 host/xdj_bigscreen.py --run --frames 30 --budget-ms 1000
```

Watch the panel: the FreeDJ deck screen should scroll for about a second,
then stock redraws over it. The printed ms/frame is the first real measure of
the whole UI's draw cost on the SH7724 (docs/performance.md predicted the
write path is solved by SQ and compute is what's left). If it passes, raise
`--frames` a little at a time; if the shell wedges, power-cycle.

### Result (2026-12-02, on the deck)

- No free 0xAA region exists this boot below 0x10000000 (longest runs
  0x508 bytes in 0x0A000000..0x0B000000, ~0 above): 0xAA is heap fill, not
  untouched RAM. Staged instead at **0x14800000** (just past stock's two
  framebuffers) with `--staging 0x14800000 --force`; it's real RAM (on-deck
  checksum matched) and stock survived the hold.
- Upload 266528 bytes in 67.4 s; checksum `0xecfa2511` MATCH.
- **dd_draw, full XDJ deck screen, with SQ fills: 228 ms/frame (min 227.9,
  max 228.8) = 4.4 fps.** The 1.5 s budget stopped it at 7 frames (1598 ms
  held). Shell answered `1.45` afterwards; GD restored.
- So the SQ fill path alone is not enough: the full frame is ~13x over a
  60 fps budget. Next: profile which dd_draw stages dominate (text/font,
  waveform columns, overview), and draw only what changed.

### Profile (2026-12-02, on the deck, caches off as stock leaves them)

`deck_draw.c` built with `-DDD_PROF` (stage marks, zero cost otherwise);
`xdj_bigscreen.py` prints the per-frame split. 241.7 ms/frame with the marks:

| stage | ms/frame | share |
|---|---|---|
| top bar | 9.4 | 3.9% |
| wave background fill (SQ) | 8.4 | 3.5% |
| **wave columns** | **126.9** | **52.5%** |
| grid / cue / hot cues | 2.0 | 0.8% |
| gap fills | 1.2 | 0.5% |
| **overview** | **57.8** | **23.9%** |
| info row | 35.9 | 14.9% |
| (inside text(): 38.3 ms, 10 calls, 3800 blend() calls) | | |

**Correction:** the shell's `BR` reads are byte reads, and control registers
don't answer them (they read 0). A 32-bit read (`host/payloads/regs.c`) shows
**CCR = 0x105**: stock runs with the I-cache and a *copy-back* operand cache
on. The payload was slow because it ran from P2 (uncached) while stock is
cached.

The first `--cached` attempt wrote CCR with OCI (and later cleared OCE),
which discarded stock's dirty cache lines and wedged the deck (power cycle).
`--cached` now leaves stock's cache settings alone: CCR |= ICI (from P2;
the I-cache holds no dirty data), `ocbi` over our own uploaded image, run from
the P1 alias, `ocbwb` the profile before returning.

### Cached result (2026-12-02, on the deck)

**9.5 ms/frame (min 9.1, max 9.8) = 106 fps**, 60 frames in a 567 ms hold,
25x the uncached 242 ms. Deck fine afterwards.

| stage | ms/frame | share |
|---|---|---|
| top bar | 0.51 | 5.4% |
| wave background fill | 0.49 | 5.2% |
| wave columns | 3.83 | 40.5% |
| grid / cue / hot cues | 0.12 | 1.2% |
| gap fills | 0.07 | 0.7% |
| overview | 2.61 | 27.6% |
| info row | 1.83 | 19.4% |
| (inside text(): 1.92 ms, 10 calls, 3787 blend() calls) | | |

The full redraw fits a 60 fps frame with room to spare. FreeDJ's own image
must run cached (P1, caches on) -- the takeover loader keeps stock's CCR.

## Fast loader (2026-12-02): ~54 KB/s, RAM-only

`host/payloads/fastload.c` + `host/xdj_fastload.py`; `xdj_bigscreen.py --fast`.
The 268 KB screen payload uploads in **4.9 s** (7.9 s including installing the
loader over the slow path) instead of 68 s. Verified by hash on every upload.
Nothing writes flash; the loader lives in the scratch gap only while it runs.

How it works (probed with `host/xdj_usbprobe.py`, read-only):

- The HID shell is the SH7724's own USB0 controller (0xA4D80000, function
  mode, full speed). HID OUT endpoint 6 = **pipe 6** (interrupt, 64-byte
  single buffer); stock's CPU reads it through **D1FIFO** (`D1FIFOSEL`
  0x0806) on a pipe-6 BRDY interrupt. Replies go out on pipe 7 (EP7 IN).
- The loader, entered through the GD redirect, masks interrupts (SR.IMASK=15)
  and does stock's handler's job in a loop: wait pipe-6 BRDY, clear it, read
  DTLN bytes from D1FIFO. The controller NAKs the host until the buffer is
  read, so the host is paced for free (one 64-byte report per 1 ms frame).
- Handover safety: after `GD` the host sends 150 harmless `?V` commands, then
  one more, and requires that it gets **no** reply (the loader is consuming
  the pipe) before sending the header and any data. If stock still answers,
  it aborts with no data sent. On hardware the loader took the pipe before
  stock read even one `?V` (151 skipped).
- Data: header report {`FDLK` x2, dest, length}, then 64 data bytes per
  report; the loader hashes what it stored (`checksum.c`'s position-sensitive
  hash, which replaced the plain sum) and restores D1FIFOSEL, BRDYSTS and SR.

A flash-resident loader was considered and rejected: reaching it after a
reboot needs a patch to stock's command table or boot path in flash, i.e. a
modified factory firmware, and gains nothing over re-uploading 568 bytes per
boot (~0.5 s).

Same session: the waveform view snaps to whole pixels and the beat ticks are
placed in microseconds with floor division (`deck_draw.c`), for the smearing
seen on the deck. The interrupted delta-upload experiment left checksum
arguments in the scratch gap; every tool then saved/restored that residue
faithfully until `xdj_bigscreen`'s 0xFF preflight caught it. Reset to filler.

## Takeover: FreeDJ's full firmware from RAM (2026-12-02)

`host/xdj_takeover.py --run`: fast-uploads `cdj2000/build-xdj1000mk2/main.bin`
(`make BOARD=xdj1000mk2 SQ=1`, 390 KB) to 0x14800000 in 6.8 s (hash-verified),
writes `payloads/takeover.c` to 0x14900000 (read back), and sends GD to it.
The takeover sets SR.BL + IMASK 15, stops DMAC0/DMAC1 (DMAOR = 0) and resets
the E-DMAC, turns the caches off with ICI|OCI (discarding stock's dirty lines
on purpose), copies the image to 0x08000000 and jumps to 0x08000800.
Rehearsed in the emulator (`host/test_takeover_emu.py`: FreeDJ boots after the
copy). DRAM is 256 MB up to 0x17FFFFFF with no mirroring (write/readback at
0x16F00000..0x17FFFF00), so FreeDJ's stack and framebuffers fit.

First run on the deck: upload and GD went through; stock's shell stopped
answering (as expected: the deck is FreeDJ's until a power cycle). Next:
FreeDJ runs entirely uncached (P2) -- the screen test showed that is ~25x
slow -- so link its .text at P1 with the I-cache on (data can stay P2).

### First boot on the deck (2026-12-02): FreeDJ's screen is up

The first two takeovers left the panel fading out (the stock image washing
away over seconds): FreeDJ's LCDC driver wrote a bare `1` to 0x474, which on
the SH7724 is **LDCNT2R** (bit 0 DO, bit 1 ME main LCD enable, bit 2 SE). That
cleared ME and switched the panel's signal off; the emulator only models bit
0. Fixed in `cdj2000/main/screen_lcdc.cpp` (OR in DO|ME, keep stock's bits).
An SQ=0 build faded the same way, so the store queues were not the cause.

With the fix (SQ=1 build) the panel shows FreeDJ's deck screen: the red
playhead and "no track". A snowy line at the top of the panel is open.
