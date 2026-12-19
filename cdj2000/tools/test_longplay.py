#!/usr/bin/env python3
"""The XDJ-700's DSP keeps playing a long track (issue #6).

The XDJ-700's C6747 has 32 MB of SDRAM, where 0xC2000000 is 0xC0000000 again.
FreeDJ's track ring used to sit at 0xC2000000, so the decode wrote over the
DSP program about 6 s into a track and the DSP stopped.  cdj-nxs2-qemu gives
the xdj700 machine its 32 MB, wrapping as on the deck, so this plays a 60 s
track for PLAY_S (default 52) seconds, past one whole fill of the XDJ-700's
8 MB ring (47 s): the DSP's count of halves must go on rising at 44.1 kHz all
the way, the position with it, and the console must never print
"dsp: stalled" (main/dsp_c6747.cpp's watchdog).

Graded so that a slow host cannot fail it (deck_time.py): it plays until the
track is past PLAY_S - 3 s, however long that takes; the DSP's halves and
the position must rise in every 5 s summary (a frozen DSP stops both); the
rate, 44.1 kHz and 5 s of track in 5 s, off CI always, on CI only for the
summaries where the emulator kept up.

On the XDJ-1000MK2 (64 MB, its ring at 0xC2000000) the same must hold.

  BOARD=xdj700 python3 tools/test_longplay.py build-xdj700/main.bin
"""
import math, os, re, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, BOARD
from deck_time import realtime_check

assert BOARD in ("xdj1000mk2", "xdj700"), "an XDJ board: BOARD=xdj700 or xdj1000mk2"
IDLE_FILE = "build/dsp_c6747" + ("_xdj700" if BOARD == "xdj700" else "") + ".idle"
if not os.path.exists(IDLE_FILE):                # before the XDJ-700 had its own DSP build
    IDLE_FILE = "build/dsp_c6747.idle"
AUDIO = "/Contents/Tones/Long tone.wav"
TRACK_S = 60


def wav(seconds):
    """A 440/660 Hz stereo WAV: one second, repeated (the content is not checked)."""
    sec = b"".join(struct.pack("<hh", int(12000 * math.sin(2 * math.pi * 440 * i / 44100)),
                               int(12000 * math.sin(2 * math.pi * 660 * i / 44100))) for i in range(44100))
    pcm = sec * seconds
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 4 + 8 + len(fmt) + 8 + len(pcm)) + b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt \
        + b"data" + struct.pack("<I", len(pcm)) + pcm


class Deck:
    """One emulated deck with the stick, its console read as it goes."""

    def __init__(self, image, name, extra_env=None):
        os.makedirs("build", exist_ok=True)
        self.name = name
        stick = f"build/{name}_stick.img"
        make_image(stick, {AUDIO: wav(TRACK_S), "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(AUDIO, 120.0)}, size_mb=32)
        idle = open(IDLE_FILE).read().strip()
        k = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); k.bind(("127.0.0.1", 0)); self.kport = k.getsockname()[1]; k.close()
        env = dict(os.environ, CDJ_DSP_AUDIO="1", CDJ_PANEL_KEYSOCK=str(self.kport), CDJ_REPORT="1",
                   CDJ_C6747_IDLE=f"{idle}:0:0xffffffff:4", **(extra_env or {}))
        self.log = f"build/{name}.qemu.log"
        self.p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", "none",
                                   "-serial", "stdio", "-serial", "null", "-audio", "none",
                                   "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                                   "-device", "usb-storage,drive=usbstk,port=1"],
                                  stdout=subprocess.PIPE, stderr=open(self.log, "w"), stdin=subprocess.DEVNULL, env=env)
        os.set_blocking(self.p.stdout.fileno(), False)
        self.out = ""
        self.fails = []

    def pump(self, secs):
        end = time.time() + secs
        while time.time() < end:
            self.out += (self.p.stdout.read() or b"").decode(errors="replace")
            time.sleep(0.05)

    def wait_for(self, pattern, secs):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pattern, self.out)
            if m:
                return m
            self.pump(0.1)
        return None

    def key(self, msg):
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(msg.encode(), ("127.0.0.1", self.kport))

    def reports(self, after=0):
        """(halves, position ms) from each 5 s summary after console offset @after."""
        return [(int(h), int(ms)) for h, ms in re.findall(r"dsp: (\d+) halves sent to the DAC, at (\d+) ms", self.out[after:])]

    def check(self, name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""), flush=True)
        if not ok:
            self.fails.append(name)
        return ok

    def load_and_play(self):
        """Boots, waits for the track to load and presses PLAY; True once it plays."""
        self.check("the DSP runs our program", self.wait_for(r"dsp: running", 15) is not None)
        self.check("the track is loaded", self.wait_for(r"deck: loaded Long tone\.wav \(60\.0 s", 20) is not None)
        self.wait_for(r"panel: link up", 10)
        self.key("0x10:0x01:200")
        return self.check("PLAY plays", self.wait_for(r"deck: play at 0 ms", 5) is not None)

    def steady(self, r, what):
        """Every 5 s summary in @r.  Exact: the halves and the position rose.
        In real time: as 5 s of playing.  A host hiccup can cost the position
        a ring's worth of a 5 s window (130 ms once on the XDJ-1000MK2); a
        frozen DSP costs all of it."""
        still, slow, kept = [], [], True
        for (h0, p0), (h1, p1) in zip(r, r[1:]):
            rate = (h1 - h0) * 16 / 5.0
            if h1 <= h0 or p1 <= p0:
                still.append(f"{h0}->{h1} halves, {p0}->{p1} ms")
            if abs(rate - 44100) > 441 * 2 or abs((p1 - p0) - 5000) > 300:
                slow.append(f"{h0}->{h1} halves, {p0}->{p1} ms")
            kept = kept and abs(rate - 44100) <= 441 * 2
        self.check(f"{what}: the DSP sends and the track moves, every 5 s",
                   len(r) >= 2 and not still, "; ".join(still[:4]) if still else f"{len(r)} summaries, {r[0][1]} to {r[-1][1]} ms")
        realtime_check(self.check, f"{what}: every 5 s the DAC gets 44100 frames a second and the track moves 5 s", kept,
                       len(r) >= 2 and not slow, "; ".join(slow[:4]) if slow else f"{len(r)} summaries")

    def finish(self):
        self.p.kill(); self.p.wait()
        self.out += (self.p.stdout.read() or b"").decode(errors="replace")
        log = open(self.log).read()
        print("\n--- console (tail)\n" + "\n".join(self.out.strip().splitlines()[-60:]))
        print("\n--- qemu log (c6747)\n" + "\n".join(l for l in log.splitlines() if "c6747" in l)[-3000:])
        print(f"\n{'all passed' if not self.fails else str(len(self.fails)) + ' failed'}")
        return 1 if self.fails else 0


def main(image):
    play_s = int(os.environ.get("PLAY_S", "52"))
    d = Deck(image, "test_longplay")
    try:
        if d.load_and_play():
            start, end = len(d.out), time.time() + play_s * 6
            while time.time() < end:                    # until past play_s - 3 s of the track
                d.pump(1)
                r = d.reports(start)
                if r and r[-1][1] >= (play_s - 3) * 1000 or "dsp: stalled" in d.out[start:]:
                    break
            d.pump(1)
            r = d.reports(start)
            d.steady(r, f"{play_s} s of playing")
            d.check(f"the track plays past {play_s - 3} s", bool(r) and r[-1][1] >= (play_s - 3) * 1000, str(r[-1:]))
            d.check("the DSP never stalls", "dsp: stalled" not in d.out and "the DSP stopped" not in d.out,
                    (re.search(r"dsp: stalled.*", d.out) or re.search(r"$", "")).group(0))
        log = open(d.log).read()
        d.check("no fault on either processor", "BL-masked" not in log and "core stopped" not in log and "fatal" not in d.out)
    finally:
        rc = d.finish()
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
