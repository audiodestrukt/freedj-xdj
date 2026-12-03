#!/usr/bin/env python3
"""DHCP on the emulated deck: our main board image on a private Ethernet
segment (QEMU's socket netdev, as test_link.py) with this script as the
segment's DHCP server.

  - the deck comes up link-local at once (no server needed: a cable straight
    to another player; test_link.py runs it so) and asks for a lease beside it: DHCPDISCOVER, from
    0.0.0.0, with its MAC and the board's name
  - it takes the offer (DHCPREQUEST naming the offer and this server)
  - once ACKed it moves to the leased address: Pro DJ Link keepalives come
    from it, to the lease's subnet broadcast
  - a NAK on renewal sends it back to link-local, and it asks again

  python3 tools/test_dhcp.py build/main.bin      (BOARD=xdj1000mk2 for that image)
"""
import os, select, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_link import QEMU, MACHINE, NAME, OUR_MAC, OUR_IP, IMAGE, Segment, csum, dsp_idle_env

SERVER_MAC, SERVER_IP = bytes.fromhex("020000000067"), bytes([192, 168, 68, 1])
LEASE_IP, MASK, BCAST = bytes([192, 168, 68, 200]), bytes([255, 255, 252, 0]), bytes([192, 168, 71, 255])
LEASE_S = 8                     # short, so the test sees a renewal: at 4 s
LONG_S = 7200                   # a router's: the lease must hold (the timers' 32-bit range)


def parse(f):
    """(src ip, dst ip, sport, dport, payload) of a UDP/IPv4 frame, else None."""
    if len(f) < 42 or f[12:14] != b"\x08\x00" or f[23] != 17: return None
    ihl = (f[14] & 15) * 4
    u = f[14 + ihl:]
    sport, dport, ulen = struct.unpack("!HHH", u[:6])
    return f[26:30], f[30:34], sport, dport, u[8:ulen]


def options(b):
    o, i = {}, 240
    while i < len(b) and b[i] != 255:
        if b[i] == 0: i += 1; continue
        o[b[i]] = b[i + 2:i + 2 + b[i + 1]]; i += 2 + b[i + 1]
    return o


def reply(req, mtype, yiaddr=LEASE_IP, lease=None):
    """A BOOTREPLY to `req`, broadcast (the deck asked for that: flags 0x8000)."""
    b = bytearray(240)
    b[0], b[1], b[2] = 2, 1, 6
    b[4:8] = req[4:8]                                   # xid
    b[10:12] = req[10:12]
    b[16:20] = yiaddr
    b[20:24] = SERVER_IP
    b[28:44] = req[28:44]                               # chaddr
    b[236:240] = bytes([99, 130, 83, 99])
    b += bytes([53, 1, mtype, 54, 4]) + SERVER_IP
    if mtype != 6:
        b += bytes([51, 4]) + struct.pack("!I", lease or LEASE_S) + bytes([1, 4]) + MASK + bytes([3, 4]) + SERVER_IP
    b += bytes([255]) + bytes(300 - len(b) - 1 if len(b) < 300 else 0)
    u = struct.pack("!HHHH", 67, 68, 8 + len(b), 0) + bytes(b)
    ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(u), 0, 0, 64, 17, 0, SERVER_IP, b"\xff\xff\xff\xff")
    ip = ip[:10] + struct.pack("!H", csum(ip)) + ip[12:]
    return b"\xff" * 6 + SERVER_MAC + b"\x08\x00" + ip + u


def main(image):
    seg = Segment()
    env = dict(os.environ, **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", "none",
                          "-serial", "stdio", "-serial", "null",
                          "-netdev", f"socket,id=djlink,mcast={seg.group}:{seg.port},localaddr=127.0.0.1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_dhcp.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
    out = ""
    seen = {"ll_keepalive": False, "discover": None, "request": None, "renew": None,
            "lease_keepalive": False, "ll_after_nak": False, "rediscover": False}
    nak_sent_at = None
    t0 = time.time()
    try:
        while time.time() - t0 < 30:
            r, _, _ = select.select([p.stdout, seg.rx], [], [], 0.02)
            if p.stdout in r:
                out += (p.stdout.read() or b"").decode(errors="replace")
            while True:
                try: f = seg.rx.recv(2048)
                except BlockingIOError: break
                if f[6:12] != OUR_MAC: continue
                if f[12:14] == b"\x08\x06" and len(f) >= 42 and f[28:32] == OUR_IP:     # ARP from the link-local address
                    if not seen["request"]: seen["ll_keepalive"] = True
                    if nak_sent_at: seen["ll_after_nak"] = True
                    continue
                u = parse(f)
                if not u: continue
                src, dst, sport, dport, data = u
                if (sport, dport) == (68, 67) and len(data) >= 240:
                    o = options(data); t = o.get(53, b"\0")[0]
                    if t == 1:
                        if nak_sent_at: seen["rediscover"] = True
                        elif not seen["discover"]: seen["discover"] = (src, o)
                        seg.send(reply(data, 2))                        # OFFER
                    elif t == 3:
                        ciaddr = data[12:16]
                        if ciaddr == LEASE_IP:                          # renewing
                            if not seen["renew"]:
                                seen["renew"] = (src, ciaddr)
                                seg.send(reply(data, 5))                # ACK the first renewal
                            elif not nak_sent_at:
                                seg.send(reply(data, 6)); nak_sent_at = time.time()   # NAK the second
                        else:
                            if not seen["request"]: seen["request"] = o
                            seg.send(reply(data, 5, lease=LONG_S if nak_sent_at else None))   # ACK (long after the NAK)
                            if nak_sent_at and not seen.get("long_at"): seen["long_at"] = time.time()
                elif dport == 50000 and data[:10] == b"Qspt1WmJOL":
                    if src == OUR_IP and not seen["request"]: seen["ll_keepalive"] = True
                    if src == LEASE_IP and dst == BCAST and data[0x2c:0x30] == LEASE_IP: seen["lease_keepalive"] = True
                    if nak_sent_at and src == OUR_IP: seen["ll_after_nak"] = True
            if seen.get("long_at") and time.time() - seen["long_at"] > 4: break
        d = seen["discover"]
        check("link-local at once: announced (ARP) before any lease", seen["ll_keepalive"])
        check("DHCPDISCOVER from 0.0.0.0 with the board's name", d is not None and d[0] == bytes(4) and d[1].get(12) == NAME,
              str(d and (d[0].hex(), d[1].get(12))))
        check("DHCPDISCOVER carries the MAC as client id", d is not None and d[1].get(61) == b"\x01" + OUR_MAC)
        q = seen["request"]
        check("DHCPREQUEST names the offer and this server", q is not None and q.get(50) == LEASE_IP and q.get(54) == SERVER_IP)
        check("the console reports the lease", "dhcp: 192.168.68.200/255.255.252.0" in out)
        check("keepalives move to the leased address and its subnet broadcast", seen["lease_keepalive"])
        check("Pro DJ Link logs the new address", "on the network as 192.168.68.200" in out)
        check("renews at half the lease, from the leased address", seen["renew"] is not None and seen["renew"][0] == LEASE_IP)
        check("a NAK sends it back to link-local", seen["ll_after_nak"] and "dhcp: refused" in out)
        check("and it asks again", seen["rediscover"])
        tail = out[out.rfind("lease 7200 s"):] if "lease 7200 s" in out else ""
        check("a router's 2-hour lease holds (no drop after it)", bool(tail) and "lease gone" not in tail)
        check("no fault", "fatal" not in out and "BL-masked" not in open("build/test_dhcp.qemu.log").read())
    finally:
        p.kill(); p.wait()
    print("\n".join(l for l in out.splitlines() if "dhcp" in l or "network as" in l))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
