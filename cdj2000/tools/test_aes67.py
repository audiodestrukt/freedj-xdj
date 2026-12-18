#!/usr/bin/env python3
"""The deck's AES67 stream asked for over the network (main/aes67.h, ODAS
requests on UDP 5002), end to end on the emulated deck: two listeners, A and
B, on test_link.py's private Ethernet segment, ask for it, switch it, stop it
and let a lease run out. Checks where the RTP goes after each step, that a
switch keeps the sequence and clock going, and that requests not for us, or
from a listener not holding it, change nothing.
  BOARD=xdj1000mk2 python3 tools/test_aes67.py build-xdj1000mk2/main.bin
"""
import os, re, select, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_link import QEMU, MACHINE, OUR_MAC, OUR_IP, MAGIC, IMAGE, Segment, csum

A = (bytes.fromhex("020000000002"), bytes([169, 254, 0, 2]))
B = (bytes.fromhex("020000000003"), bytes([169, 254, 0, 3]))
RTP_LEN = 12 + 192 * 6


def frame(src, dst_mac, dst_ip, sport, dport, payload):
    mac, ip_ = src
    u = struct.pack("!HHHH", sport, dport, 8 + len(payload), 0) + payload
    ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(u), 0, 0x4000, 64, 17, 0, ip_, dst_ip)
    ip = ip[:10] + struct.pack("!H", csum(ip)) + ip[12:]
    return dst_mac + mac + b"\x08\x00" + ip + u


def odas(kind, port=0, lease=6, player=2):
    return b"ODAS" + bytes([1, kind]) + struct.pack(">HH", port, lease) + bytes([player, 0])


def main(image):
    seg = Segment()
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", "none",
                          "-serial", "stdio", "-serial", "null",
                          "-netdev", f"socket,id=djlink,mcast={seg.group}:{seg.port},localaddr=127.0.0.1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_aes67.qemu.log", "w"), stdin=subprocess.DEVNULL)
    os.set_blocking(p.stdout.fileno(), False)
    out, rtp = "", []          # (time, dst ip, dst port, seq, timestamp)
    up = None
    # (seconds after the deck announces itself, who, request, what it is)
    script = [
        (1.0, A, odas(2, player=3), "a take for player 3"),
        (2.0, A, odas(2), "A takes (by player number)"),
        (3.5, B, odas(1), "B asks to keep"),
        (4.0, A, odas(1), "A keeps"),
        (5.0, B, odas(2, port=7000), "B takes, to port 7000"),
        (6.5, A, odas(0), "A asks to stop"),
        (8.0, B, odas(0, port=7000), "B stops"),
        (9.5, A, odas(1, lease=2), "A asks, lease 2 s"),
    ]
    marks, step = {}, 0
    t0 = time.time()
    try:
        while time.time() - t0 < 45 and not (up and time.time() > up + 14):
            r, _, _ = select.select([p.stdout, seg.rx], [], [], 0.01)
            if p.stdout in r:
                out += (p.stdout.read() or b"").decode(errors="replace")
            while True:
                try:
                    f = seg.rx.recv(2048)
                except BlockingIOError:
                    break
                if f[6:12] != OUR_MAC:
                    continue
                et = struct.unpack("!H", f[12:14])[0]
                if et == 0x0806 and struct.unpack("!H", f[20:22])[0] == 1:
                    for mac, ip in (A, B):                       # answer ARP for both listeners
                        if f[38:42] == ip:
                            seg.send(f[6:12] + mac + b"\x08\x06" + f[14:20] + b"\x00\x02" + mac + ip + f[22:32])
                elif et == 0x0800 and f[23] == 17:
                    ihl = (f[14] & 15) * 4
                    u = f[14 + ihl:]
                    sport, dport, ulen = struct.unpack("!HHH", u[0:6])
                    d = u[8:ulen]
                    if dport == 50000 and d[:10] == MAGIC and d[0x0a] == 0x06 and up is None:
                        up = time.time()
                    if sport == 5004 and len(d) == RTP_LEN and d[0] == 0x80:
                        seq, ts = struct.unpack("!HI", d[2:8])
                        rtp.append((time.time(), f[30:34], dport, seq, ts))
            if up and step < len(script) and time.time() >= up + script[step][0]:
                at, who, req, name = script[step]
                seg.send(frame(who, OUR_MAC, OUR_IP, 40000, 5002, req))
                marks[name] = time.time()
                step += 1
    finally:
        p.kill(); p.wait()

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
    def between(a, b, settle=0.3):
        ta = marks.get(a, 1e18) + settle
        tb = marks.get(b, 1e18) if b else 1e18
        return [x for x in rtp if ta <= x[0] < tb]
    def where(xs):
        return sorted({(".".join(map(str, x[1])), x[2]) for x in xs})
    check("comes up on the network", up is not None)
    check("sent all the requests", step == len(script), f"{step} of {len(script)}")
    pre = [x for x in rtp if x[0] < marks.get("A takes (by player number)", 1e18)]
    check("no stream before anyone asks (a take for player 3 is not for us)", not pre, f"{len(pre)} packets")
    s1 = between("A takes (by player number)", "B takes, to port 7000")
    check("A's take: to A on 5006 (5002 + 2 x player 2); B's keep ignored",
          len(s1) > 100 and where(s1) == [("169.254.0.2", 5006)], f"{len(s1)} packets, {where(s1)}")
    s2 = between("B takes, to port 7000", "B stops")
    check("B's take: to B:7000; A's stop (not the holder) ignored",
          len(s2) > 100 and where(s2) == [("169.254.0.3", 7000)], f"{len(s2)} packets, {where(s2)}")
    sw = [x for x in rtp if marks.get("B takes, to port 7000", 1e18) - 0.5 <= x[0] < marks.get("B takes, to port 7000", 1e18) + 0.5]
    jumps = [(b[3] - a[3]) & 0xffff for a, b in zip(sw, sw[1:])]
    tjumps = [(b[4] - a[4]) & 0xffffffff for a, b in zip(sw, sw[1:])]
    check("the switch keeps the sequence and the clock going",
          len(sw) > 10 and all(j == 1 for j in jumps) and all(t == 192 for t in tjumps),
          f"seq steps {sorted(set(jumps))}, clock steps {sorted(set(tjumps))}")
    s3 = between("B stops", "A asks, lease 2 s", 0.2)
    check("B's stop: nothing sent", not s3, f"{len(s3)} packets, {where(s3)}")
    t4 = marks.get("A asks, lease 2 s", 1e18)
    s4 = [x for x in rtp if t4 + 0.3 <= x[0] < t4 + 1.5]
    check("A's keep with nobody holding it: to A", len(s4) > 100 and where(s4) == [("169.254.0.2", 5006)], f"{len(s4)} packets")
    s5 = [x for x in rtp if x[0] >= t4 + 3.0]
    check("its 2 s lease runs out: nothing sent after", not s5, f"{len(s5)} packets")
    for line in ("taken", "stopped (its listener asked)", "lease over", "asks, the stream is held: ignored"):
        check(f"the console says {line!r}", line in out)
    print("\n--- console (aes67)\n" + "\n".join(l for l in out.splitlines() if l.startswith("aes67")))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
