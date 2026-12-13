# The WebHID loader

How the browser installer at
<https://audiodestrukt.github.io/freedj-xdj/installer/> loads FreeDJ onto a
physical XDJ-1000MK2 over USB, with no host tools installed.

Source: `web/installer/index.html` (the page) and `web/installer/installer.js`
(all the logic). It is a straight port of `host/xdj_takeover.py` and
`host/xdj_freedj.py reload` to [WebHID](https://developer.mozilla.org/en-US/docs/Web/API/WebHID_API),
so the two paths stay in step — read those Python tools alongside this.

**RAM only. Nothing is written to flash; a power cycle boots stock 1.45 again.**


## What you need

- The deck on stock firmware **1.45** (the page checks `?V` and stops otherwise),
  or FreeDJ already running (it reloads).
- The rear USB port (the one rekordbox uses) cabled to the computer.
- A Chromium browser (Chrome/Edge): WebHID is Chromium-only. On Linux the
  browser needs read/write on the deck's `hidraw` node — a udev rule for
  vendor `2b73`.

The deck enumerates as a HID device, VID `0x2B73` PID `0x0011`. The page asks
for it with `navigator.hid.requestDevice({filters:[{vendorId, productId}]})`,
which shows the browser's own device picker — the user grants access per site.


## The transport

Everything rides the stock firmware's USB **service shell** — the same ASCII
command channel the diagnostic tools use — carried in 64-byte HID reports.
`installer.js`'s `Deck` class wraps it:

- `send(cmd)` writes `cmd + "\r\0"` as one or more 64-byte output reports.
- Input reports arrive on the `inputreport` event into a queue; `exchange()`
  sends a command and collects reply reports until the reply ends in `\r\n`
  (2 s cap). `drain()` throws away whatever is waiting.

On top of that, three stock-shell primitives:

| Command | Meaning |
|---|---|
| `ADDR,NBR` | read `N+1` bytes from `ADDR` (hex), returned as hex tokens |
| `ADDR,VALUE LW` | write the 32-bit `VALUE` to `ADDR` |
| `GD` | jump through the GD command-table pointer |

`GD` is the lever: `GD` dereferences a function pointer in a RAM command
table, so **overwriting that pointer and sending `GD` runs code of our
choosing**. The slot is `GD_SLOT = 0x08088be4`; its stock value is
`GD_ORIGINAL = 0x09249376`.

### Uncached aliasing

Every address is sent through the SH-4 **P2 uncached alias**:
`unc(a) = 0xA0000000 | (a & 0x1FFFFFFF)`. Uploads, the GD pointer value,
readbacks and the mailbox all go through P2, so writes reach DRAM and fetches
see them with no cache maintenance from the shell.


## Picking a deck

A dropdown offers **Auto-detect** (the default), **XDJ-1000MK2** and
**XDJ-700 (experimental)**. Each deck is a `DECKS` entry in `installer.js`
carrying its USB product id, stock version, firmware directory, and takeover
constants (the `GD` lever and the scratch gap), and its own fast loader build
(`fw/<board>/fastload.bin`: the loader is linked at its scratch gap and reads
that deck's USB function controller). TAKEOVER/ARGS are shared; STAGE, where
the image waits, is shared unless a deck sets `stage`: both decks are the
same SH7724, but their stock firmware uses its RAM differently (see below).

- **Auto-detect** reads `?V` and routes: a stock version that matches a
  deck → that deck's takeover; anything else → identify only (report what it
  said, write nothing). `FREEDJ` doesn't say which deck it is, so to reload a
  deck already running FreeDJ, pick it from the menu.
- Picking a deck forces its constants and filters the USB chooser to its id
  (the XDJ-700's is `0x0008`).
- A deck marked `experimental` (the XDJ-700) logs a warning first. Its
  constants came from static analysis of stock v1.15; the takeover has since
  worked on one real deck (freedj-xdj#1). Because everything is RAM-only, a wrong value makes the
  deck hang at worst — a power cycle restores stock — so it is safe to try.

## Path A — takeover from stock 1.45

Driven by `takeover()` in `installer.js`. Byte-for-byte the steps in
`host/xdj_takeover.py`.

1. **Check the scratch area is untouched.** Read 0x100 bytes at
   `GAP_LO = 0x08080A00` and require every byte is `0xFF`. This gap
   (`0x08080A00`..`0x08080F84`) is filler in the stock image; if it is not all
   `0xFF`, something else is using it and the loader aborts **without writing
   anything**. The original gap bytes are saved so they can be put back.

2. **Fast-upload the image** (`fastUpload()`), because plain `LW` is one 32-bit
   word per USB frame (~1 ms) — minutes for a ~1 MB image. Instead:
   - Write the small loader `fw/fastload.bin` into the gap at `CODE = 0x08080B00`
     with `LW` writes.
   - Fill a parameter block at `PARAMS = 0x08080A00`: destination `STAGE`
     (`0x14800000`), image length, and an idle-timeout in CPU ticks
     (`TICKS_PER_MS = 10416.7`).
   - Arm a mailbox: write a sentinel to `SCREEN_MBOX = 0x08080F00`.
   - Point `GD_SLOT` at `CODE`, read it back to confirm, then send `GD`.
   - The loader now **owns the USB pipe**. The page sends 150 `?V` pad reports
     and then one more that the loader must swallow; if stock still answers
     `?V`, the loader didn't take the pipe and the upload aborts with nothing
     sent.
   - The page streams a 16-byte header (`HDR_MAGIC` twice, dest addr, length)
     then the image 64 bytes per report. The loader writes it straight to
     `0x14800000` and, when done, hashes what it stored and posts
     `MAGIC = 0x4A444631` to the mailbox with the byte count, hash, and a
     status code in `PARAMS+12..24`.
   - The page computes the same hash in JS (`hostSum`: `s = rotl(s,5) + (w ^ i)`
     over 32-bit words — `payloads/checksum.c`) and **refuses to continue
     unless status is ok, the full length arrived, and the hashes match**.
   - A `finally` block always restores `GD_SLOT` to `GD_ORIGINAL` and blast-
     writes the saved gap bytes back, whether the upload succeeded or threw.

3. **Write the takeover stub** `fw/takeover.bin` to `TAKEOVER = 0x14900000`
   with `LW`, read it back, and compare — abort on any mismatch.

4. **Hand off arguments** at `ARGS = 0x148FFF00`: the image address `STAGE` and
   its length.

5. **Jump.** Point `GD_SLOT` at `TAKEOVER`, confirm the readback, and send `GD`.
   The stub stops stock, copies the staged image into DRAM and enters FreeDJ.
   From here the stock shell is gone; the deck is FreeDJ's until a power cycle.


## Path B — reload while FreeDJ runs

If `?V` answers `FREEDJ`, `reload()` runs instead — matching
`host/xdj_freedj.py reload`. FreeDJ's own shell has a block-write command, so
there's no fast-loader dance:

- `ADDR,LEN FL` → FreeDJ replies `FL go`; the page streams the bytes 64 at a
  time; FreeDJ replies `FL <hash>`, checked against `hostSum`.
- Load `main.bin` to `STAGE` and `takeover.bin` to `TAKEOVER` this way, write
  the two `ARGS` words with `LW`, then send `<TAKEOVER>GO` to restart into the
  new image.

FreeDJ's shell (`cdj2000/main/hidshell.cpp`) serves the same function
controller stock enumerated, set per board as `BOARD_SHELL_USB_BASE`: USB0
on the XDJ-1000MK2, USB1 on the XDJ-700. Reload is tested on the MK2; on the
XDJ-700 it needs a FreeDJ image built with that setting (the published one is),
and has not yet run on a real deck.


## How the firmware gets onto the page

GitHub Pages CI has no SH-4 toolchain, so the binaries are built locally and
committed. `web/publish.sh`:

1. Refuses to run with uncommitted changes under `cdj2000/ p4/ src/ host/`.
2. Builds each deck's `main.bin` (`SQ=1` — **mandatory for the deck**; SQ=0
   fades the panel) plus the board-agnostic `fastload.bin` and `takeover.bin`.
3. Writes the XDJ-1000MK2 into `web/installer/fw/` (the directory the page
   loads by default) and each other deck into `fw/<board>/` (so the XDJ-700 is
   `fw/xdj700/`), each with its own `manifest.json` (commit, date, image
   length and hash).
4. Commits `fw/`. You then `git push`; `.github/workflows/pages.yml` deploys
   `web/` on a push to `main`.

On load the page fetches `manifest.json` to show the build string, and before
flashing it re-hashes the downloaded `main.bin` against `manifest.image_hash`
and stops if they differ (a stale/corrupt download).

Republish with:

```
PUBLISH_TRAILER="<attribution lines>" web/publish.sh && git push
```


## Tests

`host/test_web_installer.mjs` (`make test-web`, or `node --test
host/test_web_installer.mjs`; Node 20+, no dependencies, no deck) runs
locally in a few seconds; run it before changing the page, its firmware or
the payloads. It checks two things:

- **The per-deck constants agree.** `DECKS` in `installer.js`, the
  fast-loader build settings in `host/payloads/Makefile` and `fastload.c`,
  `web/publish.sh`, and the literal addresses inside each committed
  `fw/**/fastload.bin` and `takeover.bin` (each loader must be linked at its
  deck's scratch gap and poll its deck's HID controller), and each manifest
  against its image.
- **The page behaves.** `installer.js` runs unmodified against a simulated
  deck: stock's shell (`$CDJ`, `?V`, `BR`, `LW`, `GD`), both USB
  controllers, a fast loader that only runs if the binary written is built
  for that deck (else the deck crashes, or the loader hears nothing, as on
  hardware), the takeover, and FreeDJ's own `FL`/`GO`. Every flow runs on
  both decks, the XDJ-1000MK2 and the XDJ-700: the full install (and where
  it may write), picking the deck from the menu, the other deck's loader, a
  loader on the wrong USB controller, a corrupted upload, `?stage=`, the
  refusals that must write nothing, and the FreeDJ reload. On top of that,
  staging in the XDJ-700's live RAM, and every diagnostic mode (`?memtest`
  tests its 4 KB at `0x080f5000`, after the XDJ-700's scratch gap: on a deck
  where that is not `0xFF` it stops before writing). The deck models carry
  what the hardware showed; a new deck or a new finding goes into `MODELS`
  there.

## Safety properties

- **No flash writes** anywhere in either path; stock returns on a power cycle.
- The takeover path **won't touch a deck whose scratch gap isn't stock-fresh**,
  and restores both the GD pointer and the gap in a `finally`.
- Every upload is **hash-verified end to end**; a mismatch aborts before any
  jump, so bad bytes are never executed.
- The downloaded image is checked against the published manifest hash.

## Status

As of this writing the WebHID path had been exercised in the emulator and its
hashes/parser checked against the Python tools, but not yet run against the
physical deck from a browser. The Python `xdj_takeover.py` path is the proven
one on hardware.

The **XDJ-700** target is more provisional still: its takeover constants come
from static analysis of stock v1.15 (the `GD` lever at `0x0806dd40`, the
`0x08b2b34c` stub it points to, the dispatch table at `0x0806dc34`, and a
scratch gap chosen from a 48 KB `0xFF` run) and are verified only in the
emulator. [Ben Versluis](https://github.com/benversluis) then brought it up
on a real XDJ-700 (stock 1.15; issue #1, pull request #2), which confirmed the
USB product id (`0x0008`), the `?V` reply (`1.15`) and that the scratch gap is
free in live RAM, and found three differences from the MK2 — his work, with
the diagnostics and the simulated-deck tests that found them:

- **USB controller.** Its USB0 (`0xA4D80000`) is in host mode (the front
  USB-A port); the HID shell is on USB1 (`0xA4D90000`), with the same pipe
  setup as the MK2 (HID OUT on pipe 6, replies on pipe 7). The fast loader is
  built for it as `fastload_xdj700.bin` (`host/payloads/Makefile`).
- **Loader addresses.** The fast loader is position-dependent, so it is linked
  at the XDJ-700's scratch gap (code `0x080f4500`, params `0x080f4400`,
  mailbox `0x080f4900`), not the MK2's.
- **Staging RAM.** Stock dies after the image lands at `0x14800000` or
  `0x14000000`: on this deck that range is in use, though it reads as zeros.
  The XDJ-700 stages at `0x0A000000`, inside a ~51 MB zeroed block
  (`0x09500000..0x0C840000`) stock left alone with no track loaded. That is
  one deck's observation, not a proof: if an install times out while
  "waiting for the loader to report", staging is the first suspect.

The page has read-only and test modes for this, from the URL: `?debug`
(trace every command), `?probe` / `?probe=pipes` (USB controller
registers), `?memtest` (sample the staging range, and a 4 KB fast upload
away from it), `?memtest=long` (the same, kept running as long as a full
upload), `?memtest=aa` (map main DRAM) and `?stage=0x…` (stage elsewhere).
