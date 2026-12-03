#!/usr/bin/env python3
"""Sync test over the real network: this PC plays a Pro DJ Link tempo master
(player 3) on the LAN and measures how the deck follows it.

It sends what a playing master sends: keepalives (50000), status 5x a second
flagged playing + master + on air (50002), and a beat packet on every beat
(50001), at a steady tempo from a precise clock. The deck, with SYNC on and
playing, broadcasts its own beat packets; each one is timed here against the
master's beat grid:

  - tempo: the deck's effective BPM (track BPM x pitch) against ours
  - phase: how far its beat lands from our nearest beat, in ms (+ = late)
  - bar:   whether its beat-in-bar matches ours

Load a track, press SYNC, then PLAY on the deck.

  python3 host/xdj_synctest.py [--bpm 126] [--secs 180] [--iface eno1]
"""
import argparse, fcntl, math, select, socket, struct, time

MAGIC = b"Qspt1WmJOL"
PLAYER = 3
# A playing master's status and beat (XDJ-1000MK2 firmware 1.45), as
# cdj2000/tools/test_link.py has them; player, tempo and beat filled in here.
STATUS = bytes.fromhex(
    "5173707431576d4a4f4c0a58444a2d313030304d4b3200000000000000000001050101000100000001030100000000010000000100000004"
    "00000000000000000000000000000001000000000000000000000000000000000000000000000000000000000000ffff0100060400000000"
    "000000040100000000000003312e3435000000000000000100e4fffa001000008000313d7fffffff00100000000901ff0000000001ff0400"
    "00000000000000000000000000000100000000000000000000100000001000000000026b1f03000012345678000000010101010100000000"
    "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "0000000500000000000000000003000000000000")
UNITY = 0x100000


def iface_addr(name):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    ip = fcntl.ioctl(s.fileno(), 0x8915, struct.pack("256s", name.encode()[:15]))[20:24]       # SIOCGIFADDR
    mac = fcntl.ioctl(s.fileno(), 0x8927, struct.pack("256s", name.encode()[:15]))[18:24]      # SIOCGIFHWADDR
    mask = fcntl.ioctl(s.fileno(), 0x891b, struct.pack("256s", name.encode()[:15]))[20:24]     # SIOCGIFNETMASK
    return ip, mac, mask


def sock(iface, port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.setsockopt(socket.SOL_SOCKET, 25, iface.encode())                 # SO_BINDTODEVICE: one copy, one wire
    s.bind(("", port))
    s.setblocking(False)
    return s


def keepalive(ip, mac):
    p = bytearray(0x36)
    p[0:10] = MAGIC; p[0x0a] = 0x06; p[0x0c:0x0c + 11] = b"SYNC MASTER"
    p[0x20] = 1; p[0x21] = 2; p[0x22:0x24] = (0x36).to_bytes(2, "big")
    p[0x24] = PLAYER; p[0x25] = 1; p[0x26:0x2c] = mac; p[0x2c:0x30] = ip; p[0x30] = 1; p[0x34] = 1
    return bytes(p)


def status(bpm, beat, bib, sync_n):
    p = bytearray(STATUS)
    p[0x21] = p[0x24] = PLAYER
    p[0x84:0x88] = sync_n.to_bytes(4, "big")               # sync counter: our master claim, newer than any heard
    p[0x89] = 0xe4                                          # playing, master, sync, on air
    p[0x8c:0x90] = UNITY.to_bytes(4, "big")
    p[0x92:0x94] = int(round(bpm * 100)).to_bytes(2, "big")
    p[0xa0:0xa4] = beat.to_bytes(4, "big")
    p[0xa6] = bib
    return bytes(p)


def beat_pkt(bpm, bib):
    p = bytearray(0x60)
    p[0:10] = MAGIC; p[0x0a] = 0x28; p[0x0b:0x0b + 11] = b"SYNC MASTER"
    p[0x1f] = 1; p[0x21] = PLAYER; p[0x22:0x24] = (0x60 - 0x24).to_bytes(2, "big")
    ms = 60000.0 / bpm
    for i, c in enumerate((1, 2, 5 - bib, 4, 9 - bib, 8)):
        p[0x24 + 4 * i:0x28 + 4 * i] = int(c * ms + 0.5).to_bytes(4, "big")
    p[0x3c:0x54] = b"\xff" * 24
    p[0x54:0x58] = UNITY.to_bytes(4, "big")
    p[0x5a:0x5c] = int(round(bpm * 100)).to_bytes(2, "big")
    p[0x5c] = bib; p[0x5f] = PLAYER
    return bytes(p)


def stats(xs):
    if not xs: return "-"
    m = sum(xs) / len(xs)
    sd = math.sqrt(sum((x - m) ** 2 for x in xs) / len(xs))
    return f"mean {m:+6.1f} ms  sd {sd:4.1f}  min {min(xs):+6.1f}  max {max(xs):+6.1f}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bpm", type=float, default=126.0)
    ap.add_argument("--secs", type=float, default=180)
    ap.add_argument("--iface", default="eno1")
    ap.add_argument("--deck", default="192.168.68.66")
    a = ap.parse_args()
    ip, mac, mask = iface_addr(a.iface)
    bcast = socket.inet_ntoa(bytes(i | (~m & 255) for i, m in zip(ip, mask)))
    sk, sb, ss = sock(a.iface, 50000), sock(a.iface, 50001), sock(a.iface, 50002)
    period = 60.0 / a.bpm
    print(f"master: player {PLAYER} at {socket.inet_ntoa(ip)} on {a.iface}, {a.bpm:.2f} BPM ({period * 1000:.1f} ms a beat), to {bcast}")
    print("on the deck: load a track, SYNC on, PLAY\n", flush=True)
    t0 = time.perf_counter() + 0.5
    k = 0                                   # our next beat: t0 + k * period, beat-in-bar k % 4 + 1
    next_ka = next_st = time.perf_counter()
    end = t0 + a.secs
    window, last_report = [], time.perf_counter()
    tempos, bars_ok, bars_n = [], 0, 0
    total = []
    sync_n = 1                              # as a player claiming master: above the largest counter heard
    while time.perf_counter() < end:
        now = time.perf_counter()
        if now >= next_ka:
            sk.sendto(keepalive(ip, mac), (bcast, 50000)); next_ka = now + 1.5
        if now >= next_st:
            ss.sendto(status(a.bpm, k, k % 4 + 1, sync_n), (bcast, 50002)); next_st = now + 0.2
        tk = t0 + k * period
        if now >= tk:
            sb.sendto(beat_pkt(a.bpm, k % 4 + 1), (bcast, 50001)); k += 1
        # Others' status: claim master above any sync counter heard, as a
        # player taking it does.
        while True:
            try: d, (src, _) = ss.recvfrom(1024)
            except BlockingIOError: break
            if src != socket.inet_ntoa(ip) and len(d) >= 0x8a and d[:10] == MAGIC and d[0x0a] == 0x0a:
                sync_n = max(sync_n, int.from_bytes(d[0x84:0x88], "big") + 1)
        # The deck's beats.
        while True:
            try: d, (src, _) = sb.recvfrom(256)
            except BlockingIOError: break
            t = time.perf_counter()
            if src != a.deck or len(d) < 0x60 or d[:10] != MAGIC or d[0x0a] != 0x28: continue
            pitch = int.from_bytes(d[0x54:0x58], "big") / UNITY
            bpm = int.from_bytes(d[0x5a:0x5c], "big") / 100 * pitch
            n = round((t - t0) / period)                     # our nearest beat
            err = (t - (t0 + n * period)) * 1000
            window.append(err); total.append(err); tempos.append(bpm)
            bars_n += 1; bars_ok += d[0x5c] == n % 4 + 1
        if time.perf_counter() - last_report >= 5:
            last_report = time.perf_counter()
            if window:
                print(f"{len(window):3d} deck beats  tempo {tempos[-1]:7.2f} BPM  phase {stats(window)}  bar {bars_ok}/{bars_n}", flush=True)
            else:
                print("  (no beats from the deck yet: is it playing?)", flush=True)
            window, bars_ok, bars_n = [], 0, 0
        # Wait on the deck's beat socket until just before our next event
        # (spin the last stretch), so its beats are timed as they land.
        nxt = min(next_ka, next_st, t0 + k * period) - time.perf_counter()
        if nxt > 0.002: select.select([sb], [], [], nxt - 0.0015)
    settled = total[len(total) // 3:]
    print(f"\nall {len(total)} deck beats; last two thirds: phase {stats(settled)}")


if __name__ == "__main__":
    main()
