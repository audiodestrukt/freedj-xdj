#!/usr/bin/env python3
"""Needle search on the emulated XDJ-1000MK2: the panel multiplexes the touch
screen into the report (raw X/Y at 0x16-0x19); touching the overview band
jumps the playhead there.  Verifies panel touch decode -> engine needle seek, and that tapping the
detailed waveform cycles its zoom.

Touch is an XDJ-1000MK2 feature (the CDJ-2000 has no touch screen and its
24-byte panel frame can't carry 0x16-0x19), so this is a no-op pass there.

  python3 tools/test_touch.py build-xdj1000mk2/main.bin
"""
import math, os, re, select, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env

SECONDS = 60
# The XDJ skin (common/xdj_skin.h): the overview 102..621 x 406..448, the
# enlarged waveform 152..628 x 163..317, the TRACK readout an inert spot.
OV_Y, OV_X0, OV_W = 427, 102, 519
WAVE_Y = 240
INERT = (130, 372)
W, H = 800, 480


def sine():
    pcm = bytearray()
    for i in range(44100 * SECONDS):
        v = int(14000 * math.sin(2 * math.pi * 220 * i / 44100))
        pcm += struct.pack("<hh", v, v)
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(pcm)) + bytes(pcm)


def main(image):
    if MACHINE == "cdj2000":
        print("ok   no touch screen on the CDJ-2000 (skipped)\n\nall passed")
        return 0
    os.makedirs("build", exist_ok=True)
    stick = "build/test_touch_stick.img"
    make_image(stick, {"/Contents/Touch.wav": sine(),
                       "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz("/Contents/Touch.wav", 120.0, beats=120)})
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    env = dict(os.environ, CDJ_DSP_AUDIO="1", CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", **dsp_idle_env())
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-touch-{os.getpid()}.mon")
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_touch.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out = [""]
    def pump(secs):
        end = time.time() + secs
        while time.time() < end:
            r, _, _ = select.select([p.stdout], [], [], 0.02)
            if r: out[0] += (p.stdout.read() or b"").decode(errors="replace")
    def wait_for(pat, secs):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pat, out[0])
            if m: return m
            pump(0.1)
        return None
    def touch(x, y, ms):
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(f"{x}:{y}:{ms}:tap".encode(), ("127.0.0.1", kport))
    mons = socket.socket(socket.AF_UNIX)
    for _ in range(50):
        try: mons.connect(mon); break
        except OSError: time.sleep(0.1)
    mons.setblocking(False)
    def dump(name):
        path = os.path.abspath(f"build/test_touch_{name}.ppm")
        if os.path.exists(path): os.unlink(path)
        mons.send(f"screendump {path}\n".encode())
        for _ in range(60):
            if os.path.exists(path) and os.path.getsize(path) >= W * H * 3: break
            time.sleep(0.05)
        time.sleep(0.2)
        try: mons.recv(65536)
        except BlockingIOError: pass

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
    try:
        check("the track loads", bool(wait_for(r"deck: loaded Touch\.wav", 25)))
        # Touch the overview 0.75 across -> ~45 s into a 60 s track.
        tx = OV_X0 + OV_W * 3 // 4
        for _ in range(3):                      # the panel filter wants a few down frames
            touch(tx, OV_Y, 400); pump(0.5)
            if re.search(r"deck: needle seek to (\d+) ms", out[0]): break
        m = wait_for(r"deck: needle seek to (\d+) ms", 3)
        ms = int(m.group(1)) if m else -1
        want = (tx - OV_X0) * SECONDS * 1000 // OV_W   # ~45000 ms
        check("touching the overview needle-seeks there", m is not None and abs(ms - want) < 2500,
              f"seek {ms} ms, wanted ~{want} ms")
        # A touch somewhere inert (the TRACK readout) does nothing.
        before = len(re.findall(r"needle seek", out[0]))
        touch(*INERT, 400); pump(0.8)
        after = len(re.findall(r"needle seek", out[0]))
        check("a touch off the overview does not seek", after == before, f"{before}->{after}")

        # Tapping the detailed waveform cycles its zoom: 0 -> 1 -> 2 -> 0.
        touch(400, WAVE_Y, 300); check("waveform tap zooms in (level 1)", bool(wait_for(r"deck: wave zoom 1", 3)))
        dump("zoom")
        touch(400, WAVE_Y, 300); check("another tap zooms further (level 2)", bool(wait_for(r"deck: wave zoom 2", 3)))
        touch(400, WAVE_Y, 300); check("a third tap wraps back to default (level 0)", bool(wait_for(r"deck: wave zoom 0", 3)))
        check("no fault", "fatal" not in out[0])
    finally:
        p.kill(); p.wait()
        try: os.unlink(mon)
        except OSError: pass
    print("\n".join(l for l in out[0].splitlines() if "needle" in l or "loaded" in l or "wave zoom" in l))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
