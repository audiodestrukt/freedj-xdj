# The CDJ-2000's USB host, and the stick on it

As the emulators model it (cdj-nxs2-qemu `hw/cdj/common/usb_r8a66597.c`) and
Renesas's manuals describe the module (the SH7724/SH7763 "USB 2.0
host/function module", an R8A66597-family controller). Our own notes for our
own driver (`main/usb.cpp`).

## The controller

- At **0xFE400000**, one root port. Host mode: SYSCFG DCFM, pull-downs
  (DRPD), the clock (SCKE) and the module (USBE) on.
- A device arriving raises INTSTS1 **BCHG** (enabled in INTENB1); a bus reset
  is DVSTCTR0 **USBRST**, then UACT for SOFs.
- **Control transfers** on the DCP (pipe 0): the setup packet comes from
  USBREQ (bRequest << 8 | bmRequestType), USBVAL, USBINDX, USBLENG and goes
  out on DCPCTR **SUREQ**; INTSTS1 SACK (acknowledged) or SIGN (not). The
  data stage: DCPCFG DIR for its direction, PID = BUF in DCPCTR, the bytes
  through **CFIFO** (CFIFOSEL names the pipe; ISEL to write the DCP), BRDY
  or BEMP per pipe. The status stage: DCPCTR **CCPL** with PID = BUF, the
  opposite direction. DCPMAXP holds the device address (DEVSEL, bits 15:12)
  and the packet size.
- **Bulk** on pipes 1 (OUT) and 2 (IN): PIPESEL then PIPECFG (type, CNTMD,
  SHTNAK, DIR, endpoint), PIPEBUF, PIPEMAXP (DEVSEL, packet size); SQCLR in
  PIPEnCTR for DATA0. OUT: write CFIFO, BVAL, PID = BUF, wait BEMP. IN: a
  transaction count (PIPEnTRE TRENB, PIPEnTRN) so the controller stops at the
  end of a reply, PID = BUF, wait BRDY, read CFIFOCTR's length, read CFIFO.
- The stock firmware moves sector data with the DMAC (D0FIFO); ours reads
  CFIFO by hand, **1 KB (two sectors) per command**, one pipe buffer's worth.
  Slow, but the same transfers the hardware does. ⚠ Faster reads (bigger
  transfers, the DMAC) come when audio needs them.

## Mass storage

Bulk-only transport (31-byte CBW, 13-byte CSW) with SCSI TEST UNIT READY,
READ CAPACITY(10) and READ(10). 512-byte blocks only.

## Files

`main/fat.cpp`: FAT12/16/32, read-only, long names (UCS-2 folded to ASCII,
others as '?'), case-insensitive lookup, a partition table or none.
`main/files.cpp`: stdio's `fopen`/`fread`/`fseek`/`fclose` and dirent's
`opendir`/`readdir` on it, the stick at **/usb**, so freedj-esp's
`rekordbox.cpp` (the analysis files: track paths and beat grids) builds
unchanged. `main/runtime.cpp` gives the C++ library a heap.

`tools/test_usb.py` builds its own stick image (`tools/fatimage.py`, written
from the FAT layout, not by the code under test) and checks the whole chain
on the emulator.

## Which block, on which deck

| Deck | Stick host (`BOARD_USB_BASE`) | HID shell, function mode (`BOARD_SHELL_USB_BASE`) |
|---|---|---|
| CDJ-2000 (SH7763) | 0xFE400000 | none |
| XDJ-1000MK2 (SH7724) | USB1, 0xA4D90000 (the stick DMA's D0FIFO) | USB0, 0xA4D80000 |
| XDJ-700 (SH7724) | **USB0**, 0xA4D80000 (SYSCFG 0x04E1 on stock 1.15) | **USB1**, 0xA4D90000 (SYSCFG 0x0411) |

The XDJ-700's roles were read off a running deck (freedj-xdj#1) and are the
ones `host/payloads/fastload.c`'s XDJ-700 build uses on real hardware. The
MK2's DMA read path is set up for USB1 (DMARS 0xAB), so the XDJ-700 reads its
stick by the CPU.

## Hot-plug

`main/stick.cpp` polls the port from the main loop (one register read every
50 ms):

- **Absent.** The port idle: UACT off, no SOFs, as stock leaves an empty port
  (DVSTCTR0 0x0000), the pull-downs on. A device plugged in pulls a data line
  up (SYSSTS0.LNST J: every device, high-speed ones too, attaches at full
  speed first). Held for 200 ms (USB 2.0 7.1.7.3 asks for 100 ms of debounce),
  the stick is reset, enumerated, mounted and scanned, and its first track
  loaded. A device that can't be used (not mass storage, no FAT) gets two
  tries, then is left alone until the line has been empty for half a second.
- **Mounted.** Gone is any of: INTSTS1 **DTCH** (enabled in INTENB1, cleared
  once the stick is ready, since the bus reset's SE0 may latch it), or two
  failed reads in a row -- confirmed by a TEST UNIT READY that gets no status
  wrapper -- or that TEST UNIT READY, sent every 2 s, missed twice in a row
  (in case DTCH never latches and nothing is reading). Then the deck is
  emptied (`engine::eject`), the dbserver serves nothing, the FAT reader
  forgets the stick's sectors, and the port goes back to idle (`usb::close`),
  so the next stick shows on the line.

A stick in at the takeover is found at boot as before: stock enumerated it, so
its line reads SE0 at high speed, and DVSTCTR0.RHST still holds the speed.

## Tracks

The rekordbox analysis (PIONEER/USBANLZ) lists the analysed tracks first,
with their grids, cues and export.pdb IDs. Then every other MP3, WAV and FLAC on the
stick, by name within each folder, up to 3000 and 8 folders deep: a stick
rekordbox never saw loads too, without a beat grid. Left out: names starting
with '.' (macOS's `._` shadows, `.Trashes`), and the root's `PIONEER`,
`CDJMODS`, `System Volume Information` and `$RECYCLE.BIN`.

`tools/test_hotplug.py` boots the emulator with the port empty, then plugs in
a plain stick through QEMU's monitor, pulls it, and plugs in a rekordbox one.
