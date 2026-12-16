#!/usr/bin/env python3
"""Our deck's dbserver (main/dbserver.cpp) on the emulated deck, end to end:
the port query on TCP 12523, then 1051's greeting, setup, menus (root,
every track, a playlist, a track's metadata and info) and blobs (the beat
grid), as freedj-3000's client and the players ask them (its
crates/dbserver).  This script is the peer: keep-alives, so our deck talks
to it, and a TCP client on raw frames, so nothing leaves QEMU's segment.

  [BOARD=xdj1000mk2] python3 tools/test_dbserver.py build/main.bin
"""
import os, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from pdbimage import export_pdb
from test_link import QEMU, MACHINE, IMAGE, Segment
from test_nfs import Peer, TRACKS

MAGIC = 0x872349ae


class Tcp:
    """One connection from the peer: in-order data only, as our deck sends it."""
    def __init__(self, peer, sport, port):
        self.peer, self.sport, self.port = peer, sport, port
        self.seq, self.rcv, self.data, self.flags = 7000, 0, b"", 0

    def segments(self):
        keep = []
        for t in self.peer.tcp:
            if struct.unpack("!H", t[2:4])[0] != self.sport: keep.append(t); continue
            seq, fl, hl = struct.unpack("!I", t[4:8])[0], t[13], (t[12] >> 4) * 4
            self.flags |= fl
            if fl & 0x02: self.rcv = seq + 1; continue
            body = t[hl:]
            if body and seq == self.rcv:
                self.data += body; self.rcv += len(body)
                self.peer.tcp_seg(self.sport, self.port, self.seq, self.rcv, 0x10)
            if fl & 0x01 and seq + len(body) == self.rcv: self.rcv += 1
        self.peer.tcp[:] = keep

    def connect(self):
        self.peer.tcp_seg(self.sport, self.port, self.seq, 0, 0x02)
        end = time.time() + 3
        while time.time() < end and not self.rcv: self.peer.pump(0.02); self.segments()
        if not self.rcv: return False
        self.seq += 1
        self.peer.tcp_seg(self.sport, self.port, self.seq, self.rcv, 0x10)
        return True

    def send(self, b):
        self.peer.tcp_seg(self.sport, self.port, self.seq, self.rcv, 0x18, b)
        self.seq += len(b)

    def read(self, n, secs=3):
        end = time.time() + secs
        while len(self.data) < n and time.time() < end: self.peer.pump(0.02); self.segments()
        got, self.data = self.data[:n], self.data[n:]
        return got


def field(v):
    if isinstance(v, str):
        w = v.encode("utf-16-be") + b"\0\0"
        return b"\x26" + struct.pack(">I", len(w) // 2) + w
    if isinstance(v, bytes): return (b"\x14" + struct.pack(">I", len(v)) + v) if v else b""
    return b"\x11" + struct.pack(">I", v)


def message(txid, kind, args):
    tags = bytes(0x02 if isinstance(a, str) else 0x03 if isinstance(a, bytes) else 0x06 for a in args).ljust(12, b"\0")
    return (field(MAGIC) + field(txid) + b"\x10" + struct.pack(">H", kind) + b"\x0f" + bytes([len(args)]) + field(tags)
            + b"".join(field(a) for a in args))


def read_field(c):
    tag = c.read(1)
    if not tag: raise EOFError("no reply")
    t = tag[0]
    if t == 0x0f: return c.read(1)[0]
    if t == 0x10: return struct.unpack(">H", c.read(2))[0]
    if t == 0x11: return struct.unpack(">I", c.read(4))[0]
    if t == 0x14: return c.read(struct.unpack(">I", c.read(4))[0])
    if t == 0x26: return c.read(2 * struct.unpack(">I", c.read(4))[0]).decode("utf-16-be").rstrip("\0")
    raise ValueError(f"field tag 0x{t:02x}")


def read_message(c):
    magic, txid, kind, argc, tags = (read_field(c) for _ in range(5))
    assert magic == MAGIC, hex(magic)
    args = []
    for i in range(argc):
        if i < len(tags) and tags[i] == 3 and args and args[-1] == 0: args.append(b""); continue
        args.append(read_field(c))
    return txid, kind, args


def main(image):
    files = {}
    for tid, audio, where in TRACKS:
        files[audio] = b"RIFF" + struct.pack("<I", 36 + 4000) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 2, 44100, 176400, 4, 16) + b"data" + struct.pack("<I", 4000) + bytes(4000)
        files[where] = anlz(audio, 120.0, beats=64)
    # Track 41's .EXT (PWV3 detail, PWV5 colour detail) and .2EX (PWV7 3-band):
    # the sections the dbserver serves to a player, as they sit in the files.
    def section(tag, entry, entries, extra):
        hdr = 20 + len(extra)
        return tag + struct.pack(">IIII", hdr, hdr + len(entries), entry, len(entries) // entry) + extra + entries
    def pmai(*secs):
        body = b"".join(secs)
        return b"PMAI" + struct.pack(">II", 28, 28 + len(body)) + b"\0" * 16 + body
    pwv3 = section(b"PWV3", 1, bytes((i * 7) & 0xff for i in range(1500)), struct.pack(">I", 0x00960000))
    pwv5 = section(b"PWV5", 2, bytes((i * 13) & 0xff for i in range(3000)), struct.pack(">I", 0x00960305))
    pwv7 = section(b"PWV7", 3, bytes((i * 5) & 0xff for i in range(4501)), struct.pack(">I", 0x00960000))
    files[TRACKS[0][2][:-3] + "EXT"] = pmai(pwv3, pwv5)
    files[TRACKS[0][2][:-3] + "2EX"] = pmai(pwv7)
    files["/PIONEER/rekordbox/export.pdb"] = export_pdb([(41, TRACKS[0][1], TRACKS[0][2], "Zebra"), (77, TRACKS[1][1], TRACKS[1][2], "Alpha")],
                                                       playlists=[(9, 0, 0, 0, "Warm up")], playlist_entries=[(9, 77, 1), (9, 41, 2)])
    stick = "build/test_dbserver_stick.img"
    os.makedirs("build", exist_ok=True)
    make_image(stick, files)
    seg = Segment()
    mon = os.path.abspath("build/test_dbserver.monitor.sock")
    if os.path.exists(mon): os.unlink(mon)
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1,id=usbstkdev",
                          "-netdev", f"socket,id=djlink,mcast={seg.group}:{seg.port},localaddr=127.0.0.1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_dbserver.qemu.log", "w"), stdin=subprocess.DEVNULL)
    os.set_blocking(p.stdout.fileno(), False)
    out = []
    peer = Peer(seg, p, out)
    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
    try:
        t0 = time.time()
        while time.time() - t0 < 20 and not (peer.keepalive and "dbserver: 2 tracks" in "".join(out)): peer.pump(0.1)
        peer.pump(1.0)
        check("the dbserver starts with the export's tracks and playlist", "dbserver: 2 tracks, 1 playlist node" in "".join(out))

        q = Tcp(peer, 41000, 12523)
        ok = q.connect()
        if ok: q.send(struct.pack(">I", 15) + b"RemoteDBServer\0")
        port = q.read(2)
        check("the port query on 12523 names 1051", ok and port == b"\x04\x1b", port.hex())
        q.segments()
        check("and closes", bool(q.flags & 0x01))

        c = Tcp(peer, 41001, 1051)
        check("1051 takes a connection", c.connect())
        c.send(field(1))
        check("and echoes the greeting", read_field(c) == 1)
        txid = [0]
        def ask(kind, args):
            txid[0] += 1
            c.send(message(txid[0], kind, args))
            return read_message(c)
        dmst = lambda menu=1: struct.unpack(">I", bytes([3, menu, 3, 1]))[0]
        def menu(kind, args):
            _, k, a = ask(kind, args)
            if k != 0x4000: return k, []
            n = a[1]
            c.send(message(txid[0], 0x3000, [dmst(), 0, n, 0, n, 0]))
            rows = []
            while True:
                _, k2, a2 = read_message(c)
                if k2 == 0x4201: break
                if k2 == 0x4101: rows.append(a2)
            return k, rows
        _, k, a = ask(0x0000, [3])
        check("setup answers 0x4000 with our player number (2)", k == 0x4000 and a[1] == 2, f"0x{k:04x} {a}")
        k, rows = menu(0x1000, [dmst(), 0, 0xffffff])
        check("the root menu lists TRACK, PLAYLIST and FILENAME", [r[3].strip("￺￻") for r in rows] == ["TRACK", "PLAYLIST", "FILENAME"],
              str([r[3] for r in rows]))
        k, rows = menu(0x1004, [dmst(), 0])
        check("all tracks, by title, as track rows with the export's tempo", [(r[1], r[3], r[6], r[15]) for r in rows] == [(77, "Alpha", 0x10004, 12000), (41, "Zebra", 0x10004, 12000)],
              str([(r[1], r[3], hex(r[6]), r[15]) for r in rows]))
        k, rows = menu(0x1105, [dmst(), 0, 0, 1])
        check("the playlist tree's root holds the playlist", [(r[1], r[3], r[6]) for r in rows] == [(9, "Warm up", 8)], str(rows))
        k, rows = menu(0x1105, [dmst(), 0, 9, 0])
        check("and the playlist its tracks in order", [r[1] for r in rows] == [77, 41], str([r[1] for r in rows]))
        k, rows = menu(0x2002, [dmst(), 41])
        check("metadata: the title row first, then the tempo", len(rows) == 16 and rows[0][3] == "Zebra" and rows[4][1] == 12000, str([(r[1], r[3]) for r in rows[:5]]))
        k, rows = menu(0x2102, [dmst(), 41])
        path = [r[3] for r in rows if r[6] == 0]
        check("track info: the path NFS reads, in the row of type 0", path == [TRACKS[0][1]], str(path))
        _, k, a = ask(0x2204, [dmst(8), 41])
        blob = a[3] if len(a) > 3 and isinstance(a[3], bytes) else b""
        n = struct.unpack("<I", blob[4:8])[0] if len(blob) >= 8 else -1
        e1 = blob[20 + 16:20 + 32]
        check("the beat grid: 64 beats from the ANLZ file, 16 bytes each",
              k == 0x4602 and n == 64 and len(blob) == 20 + 64 * 16 and e1[0] == 2 and struct.unpack("<HI", e1[2:8]) == (12000, 500), f"0x{k:04x}, {n} beats")
        le = lambda t: struct.unpack("<I", t.ljust(4, b"\0"))[0]
        _, k, a = ask(0x2904, [dmst(8), 41, 0])
        blob = a[3] if len(a) > 3 and isinstance(a[3], bytes) else b""
        check("the detail waveform: CDJ-3000's 20-byte header, then PWV3's 1500 entries",
              k == 0x4a02 and a[2] == len(blob) and blob[:20] == struct.pack("<IIIII", 1500, 1, 1500, 150, 0xffffffff)
              and blob[20:] == pwv3[24:], f"0x{k:04x}, {len(blob)} bytes")
        _, k, a = ask(0x2904, [dmst(8), 77, 0])
        check("no .EXT: 'no data' for the detail", k == 0x4a02 and a[1] == 0x32, f"0x{k:04x} {a[:3]}")
        for tag, ext, sec in ((b"PWV5", b"EXT", pwv5), (b"PWV7", b"2EX", pwv7)):
            _, k, a = ask(0x2c04, [dmst(8), 41, le(tag), le(ext)])
            blob = a[3] if len(a) > 3 and isinstance(a[3], bytes) else b""
            pad = (len(sec) + 3) & ~3
            check(f"{tag.decode()} from the .{ext.decode()}: its padded length, then the section as in the file",
                  k == 0x4f02 and a[1] == 0 and a[2] == len(blob) and blob == struct.pack("<I", pad) + sec + bytes(pad - len(sec)),
                  f"0x{k:04x}, {len(blob)} bytes")
        _, k, a = ask(0x2c04, [dmst(8), 41, le(b"PWV4"), le(b"EXT")])
        check("a section the file lacks (PWV4): 'no data'", k == 0x4f02 and a[1] == 0x32, f"0x{k:04x} {a[:3]}")
        _, k, a = ask(0x2c04, [dmst(8), 41, le(b"PWV5"), le(b"../")])
        check("a file name that isn't one: 'no data'", k == 0x4f02 and a[1] == 0x32, f"0x{k:04x} {a[:3]}")
        _, k, a = ask(0x2104, [dmst(8), 41])
        check("an empty cue list (it must be answered)", k == 0x4702 and a[2] == 0, f"0x{k:04x} {a}")
        _, k, a = ask(0x2b04, [dmst(8), 41, 0])
        check("no extended cues: 'no data', as a player", k == 0x4e02 and a[1] == 0x32, f"0x{k:04x} {a}")
        _, k, a = ask(0x1002, [dmst(), 0])
        check("a menu we don't serve (ARTIST) is unavailable", k == 0x4003, f"0x{k:04x}")
        _, k, a = ask(0x0000, [3])
        check("and the session goes on after it", k == 0x4000)
        peer.pump(1.0)
        check("the deck keeps sending status while serving", len(peer.statuses) >= 5, f"{len(peer.statuses)}")

        # The stick pulled out (main/stick.cpp): the dbserver forgets its
        # tracks and playlists, and keeps answering, with nothing.
        m = socket.socket(socket.AF_UNIX)
        for _ in range(50):
            try: m.connect(mon); break
            except OSError: time.sleep(0.1)
        m.sendall(b"device_del usbstkdev\n")
        t0 = time.time()
        while time.time() - t0 < 10 and "usb: stick removed" not in "".join(out): peer.pump(0.1)
        m.close()
        check("the stick pulled out is seen", "usb: stick removed" in "".join(out))
        k, rows = menu(0x1004, [dmst(), 0])
        check("then all tracks is empty", k == 0x4000 and rows == [], f"0x{k:04x} {[r[3] for r in rows]}")
        k, rows = menu(0x1105, [dmst(), 0, 0, 1])
        check("and so is the playlist tree", k == 0x4000 and rows == [], f"0x{k:04x} {[r[3] for r in rows]}")
        _, k, a = ask(0x0000, [3])
        check("and the session goes on", k == 0x4000)
    except Exception as e:
        check(f"no exception ({type(e).__name__}: {e})", False)
    finally:
        p.kill(); p.wait()
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
