#!/usr/bin/env python3
"""BEAT SYNC end to end on the emulated deck: a stick with a 120 BPM track, a
made-up XDJ-1000MK2 on the private segment playing as tempo master at 126.05
BPM (real-firmware capture packets), and our deck told to PLAY then SYNC.

Checks that before SYNC the deck plays at its own 120 BPM (a master on the
network does not drag it on its own), and after SYNC it follows the master:
its beats close from 500 ms to ~476 ms (126.05 BPM), the pitch field reads
+5.04 %, and its beats line up in time with the master's (continuous phase
pull, not a snap).

  python3 tools/test_sync.py build/main.bin      (CDJ_QEMU= another qemu)
"""
import os, re, select, shutil, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from panel_keys import key_msg
from test_link import (QEMU, Segment, OUR_MAC, OUR_IP, PEER_MAC, PEER_IP, MAGIC, MACHINE,
                       IMAGE, STATUS, BEAT, udp_frame, dsp_idle_env)

MASTER_BPM = 126.05


def track():
    if shutil.which("ffmpeg"):
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=440:duration=60:sample_rate=44100",
                        "-ac", "2", "-b:a", "192k", "build/sync.mp3"], check=True)
        return "/Contents/beat.mp3", open("build/sync.mp3", "rb").read()
    pcm = b"\0\0\0\0" * 44100 * 60
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return "/Contents/beat.wav", (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt
                                  + b"data" + struct.pack("<I", len(pcm)) + pcm)


def main(image):
    os.makedirs("build", exist_ok=True)
    path, data = track()
    stick = "build/test_sync_stick.img"
    make_image(stick, {path: data, "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(path, 120.0, beats=200)})
    seg = Segment()
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    env = dict(os.environ, CDJ_DSP_AUDIO="1", CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", "none",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-netdev", f"socket,id=djlink,mcast={seg.group}:{seg.port},localaddr=127.0.0.1",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_sync.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out, beats, mbeats = "", [], []     # our deck's beats (time, bpm, pitch, bar); master beat send-times
    st = {"ka": None, "next_ka": 0.0, "next_st": 0.0, "next_mb": 0.0, "n": 0, "mbeat": 1}

    def feed_master(now):
        """Answer the deck's ARP/keepalive and play the peer as tempo master."""
        if st["ka"] is None:
            return
        if now >= st["next_ka"]:                       # the peer announces itself
            st["next_ka"] = now + 1.5
            k = bytearray(st["ka"])
            k[0x0c:0x20] = b"XDJ-1000MK2".ljust(20, b"\0")
            k[0x24] = 1; k[0x26:0x2c] = PEER_MAC; k[0x2c:0x30] = PEER_IP
            seg.send(udp_frame(b"\xff" * 6, bytes([169, 254, 255, 255]), 50000, 50000, bytes(k)))
        if now >= st["next_st"]:                       # its status (playing, master, sync)
            st["next_st"] = now + 0.2
            st["n"] += 1
            s = bytearray(STATUS)
            s[0xa0:0xa4] = struct.pack("!I", st["mbeat"])
            s[0xc8:0xcc] = struct.pack("!I", st["n"])
            seg.send(udp_frame(OUR_MAC, OUR_IP, 50002, 50002, bytes(s)))
        if now >= st["next_mb"]:                        # and its beats, broadcast
            st["next_mb"] = now + 60 / MASTER_BPM
            st["mbeat"] += 1
            b = bytearray(BEAT)
            b[0x5c] = (st["mbeat"] - 1) % 4 + 1
            seg.send(udp_frame(b"\xff" * 6, bytes([169, 254, 255, 255]), 50001, 50001, bytes(b)))
            mbeats.append(now)

    def pump(secs):
        nonlocal out
        end = time.time() + secs
        while time.time() < end:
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
                if f[12:14] == b"\x08\x06" and struct.unpack("!H", f[20:22])[0] == 1 and f[38:42] == PEER_IP:
                    seg.send(f[6:12] + PEER_MAC + b"\x08\x06" + f[14:20] + b"\x00\x02" + PEER_MAC + PEER_IP + f[22:32])
                    continue
                if f[12:14] != b"\x08\x00" or f[23] != 17:
                    continue
                u = f[14 + (f[14] & 15) * 4:]
                dport = struct.unpack("!H", u[2:4])[0]
                d = u[8:struct.unpack("!H", u[4:6])[0]]
                if dport == 50000 and d[:10] == MAGIC and d[0x0a] == 0x06:
                    st["ka"] = d                         # learn the deck's keepalive, start playing master
                if dport == 50001 and d[:10] == MAGIC and d[0x0a] == 0x28 and len(d) >= 0x60:
                    beats.append((time.time(), struct.unpack("!H", d[0x5a:0x5c])[0] / 100,
                                  struct.unpack("!I", d[0x54:0x58])[0] / 0x100000, d[0x5c]))
            feed_master(time.time())

    def wait_for(pattern, secs):
        end = time.time() + secs
        while time.time() < end:
            if re.search(pattern, out): return True
            pump(0.1)
        return False

    def key(msg):
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(msg.encode(), ("127.0.0.1", kport))

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)

    def grade(label, pitch, period_ms):
        b = beats[2:]
        gaps = [1000 * (y[0] - x[0]) for x, y in zip(b, b[1:])]
        mean = sum(gaps) / len(gaps) if gaps else 0
        check(f"{label}: a beat every {period_ms:.1f} ms", len(gaps) >= 8 and abs(mean - period_ms) < period_ms * 0.015,
              f"{len(b)} beats, mean {mean:.1f} ms")
        check(f"{label}: pitch {pitch:+.2%}", bool(b) and all(abs(x[2] - 1 - pitch) < 0.001 for x in b),
              f"{sorted(set(round(x[2] - 1, 4) for x in b))}")

    try:
        check("the track loads", wait_for(r"deck: loaded beat\.(mp3|wav)", 25), path)
        check("hears the master at 126.05 BPM", wait_for(r"master 1 @ 126\.05 BPM", 10))
        key("0x10:0x01:200")
        check("PLAY plays", wait_for(r"deck: play at 0 ms", 5))
        beats.clear(); pump(8)
        grade("not synced, plays its own 120 BPM", 0.0, 500.0)      # master present, SYNC off: unchanged
        key(key_msg("sync", 200))
        check("SYNC engages", wait_for(r"deck: sync on", 3))
        pump(4)                                                     # let tempo + phase converge
        beats.clear(); mb0 = len(mbeats); pump(8)
        grade("synced to the master", MASTER_BPM / 120.0 - 1.0, 60000.0 / MASTER_BPM)
        # Phase: each of our beats should sit near a master beat in time.
        mb = mbeats[mb0:]
        per = 60.0 / MASTER_BPM
        offs = []
        for t, *_ in beats[2:]:
            near = min((t - m for m in mb), key=abs, default=0.0)
            offs.append((near + per / 2) % per - per / 2)
        rms = (sum(o * o for o in offs) / len(offs)) ** 0.5 * 1000 if offs else 999
        check("our beats are phase-aligned to the master", rms < 60, f"{rms:.0f} ms RMS")
        check("no fault", "fatal" not in out and "BL-masked" not in open("build/test_sync.qemu.log").read())
    finally:
        p.kill(); p.wait()
    print("\n--- console\n" + "\n".join(l for l in out.splitlines() if not l.startswith("panel:")))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
