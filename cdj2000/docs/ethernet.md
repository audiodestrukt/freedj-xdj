# The CDJ-2000's Ethernet, and Link on it

As the emulators model it (cdj-nxs2-qemu `hw/cdj/common/cdj_ether.c`) and the
Renesas SH7763 manual describes it; our own notes for our own driver
(`main/netstack.cpp`).

## The controller

- The SH7763's E-DMAC + EtherC at **0xFEF00000** (E-DMAC registers from
  0x000, EtherC from 0x100), with a PHY behind it (RTL8201CP on the board,
  reached by bit-banging MDIO through PIR at 0x120; we don't touch it yet,
  the PHY's power-on defaults negotiate).
- The E-DMAC walks rings of descriptors in memory. With EDMR.DL = 00 each is
  16 bytes: word 0 status (bit 31 TACT/RACT = the controller owns it, bit 30
  TDLE/RDLE = the last in the ring, bits 29/28 the frame position, 11 = a
  whole frame), word 1 the buffer length in its high half (RD1's low half is
  the received length), word 2 the buffer's **physical** address.
- EDMR.DE set: frames are not byte-swapped (the CPU is little-endian, and
  the descriptors are always in its order).
- MAHR/MALR hold our MAC address; the receiver takes broadcast, multicast
  and frames to that address.
- **PSR bit 0 (LMON) reads 0 when a cable is in**, on the SH7763 boards (the
  model notes the NXS2 is the other way round).
- ⚠ Registers the model leaves alone but real hardware may want set (FIFO
  sizes FDR, thresholds TFTR/FCFTR, RFLR) are left at reset values.

## Our stack

ARP (answers, a gratuitous announce at start, learns from every IPv4 frame),
IPv4, UDP with checksums, six sockets. A datagram too big for one frame
goes out in IP fragments (an NFS READ answers 8 or 32 KB); none are taken
in (requests are small). A socket queues 40 datagrams: a player's NFS
client keeps 32 READs in flight, and the 8 we queued before dropped the
rest, each drop a client timeout. TCP is the passive half only, for the
dbserver (12523 and 1051, `main/dbserver.cpp`): six connections, in-order
data, go-back-N from the oldest unacknowledged byte; a port nobody listens
on answers with a reset. The address is
link-local, **169.254.x.y from the MAC** (what a player on a cable with no
DHCP server ends up with); ⚠ no clash probe or DHCP yet. ⚠ The MAC is made
up (02:cd:20:00:20:01) until the deck's own is read from its flash.

## Link

freedj-esp's own Pro DJ Link code (`p4/deck/main/prolink.cpp`), compiled
unchanged on `shim/` (ESP-IDF's FreeRTOS, esp_timer, esp_log and lwIP socket
headers over our stack) as a cooperative task beside the main loop
(`main/coop.cpp`). `tools/test_link.py` runs our image on a private QEMU
segment (multicast on loopback only) beside an XDJ-1000MK2 played from a
real one's packets, and checks the announce, the keep-alives, ARP, our
status to it, and that we follow it as the tempo master.

## The stick over NFS

`main/nfsd.cpp` serves the stick the way a player serves its USB: portmap
on UDP 111 names mountd v1 and nfsd v2, both on UDP 2049; EXPORT lists
"/C/" (UTF-16LE) for 169.254.0.0/255.255.0.0; MNT of any name gives the
root. NFS: NULL, GETATTR, LOOKUP (names in UTF-16LE, or plain bytes;
matched without regard to case), READ (up to 32 KB), READDIR, STATFS.
A file handle is "FDJ2", the entry's first cluster (0 = the root), its
size and a directory flag: no table to keep. One read position is kept
between READs so a file read front to back doesn't walk its cluster chain
from the start each time.

The status names the loaded track by its rekordbox ID, which
`main/pdb.cpp` reads from the stick's `PIONEER/rekordbox/export.pdb` (the
track table: ID and analysis path, matched to rekordbox::scan's tracks).
A peer asks our dbserver for the track's path and beat grid (25 ms on the
emulator), as from a player; one without dbserver support reads the same
export over NFS for the path. The NFS task answers every waiting request
for up to 6 ms a turn (one a turn was one 8 KB READ per main-loop pass,
0.4 MB/s on the deck), and logs its READs, the time on the stick and any
dropped datagrams every 5 s while it serves.
`tools/test_nfs.py` checks it all from a peer on the segment;
`tools/test_nfs_freedj.py` runs freedj-3000's own NFS client against it
through a UDP relay.

**FOLLOWed for real (2026-11-24):** `tools/emu_djlink.py` puts the
emulated deck on a tap in djlink0, beside a freedj-3000 `--follow 2`. The
mirror found track 41 in our export.pdb, read the 10.6 MB WAV over NFS in
2.4 s (4.4 MB/s) with the stick's 120-beat grid, and its playhead stayed
on our beat packets within ±1.2 ms; paused at 49 551 ms, it held at
49 549.8, and it resumed with PLAY.

⚠ The USB reads run in the NFS task between yields: a 32 KB READ is 64
sectors read while the panel and audio wait. Fine on the emulator; on a
deck, measure it against the audio ring.

## Traps found on the way

- libgcc for this toolchain is position-independent: its routines call each
  other through the GOT, so the linker script has to keep `.got` in the
  image. Without it a 64-bit division returned garbage and a float-to-int64
  conversion jumped to address 0.
- GCC's SH-4A code switches the FPU's precision with `fpchg` from a
  double-precision default: FPSCR.PR must be 1 at entry (start.S sets it,
  and every cooperative task starts with it).
