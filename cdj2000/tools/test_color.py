#!/usr/bin/env python3
"""The colour-detail waveform (rekordbox PWV5) on the emulated deck: a track
with a colour .EXT is loaded, and the waveform ahead of the playhead is drawn
in the analysis colours (R/G/B bands here) instead of the flat blue used when
a track has no colour.  Verifies the whole path: readColorWave -> engine ->
the screen link / LCDC -> deck_draw's PWV5 tinting.

  python3 tools/test_color.py build/main.bin
"""
import os, re, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz, pwv5
from pdbimage import export_pdb
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env

if MACHINE == "cdj2000":
    W, H, HEAD_X, WAVE_Y0, WAVE_Y1 = 480, 255, 200, 26, 126
else:
    W, H, HEAD_X, WAVE_Y0, WAVE_Y1 = 800, 480, 330, 48, 268
SECONDS = 60


def sine():
    pcm = bytearray()
    for i in range(44100 * SECONDS):
        import math
        v = int(16000 * math.sin(2 * math.pi * 220 * i / 44100))
        pcm += struct.pack("<hh", v, v)
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(pcm)) + bytes(pcm)


def ppm(path):
    d = open(path, "rb").read()
    head, rest = d.split(b"\n", 1); size, rest = rest.split(b"\n", 1); _, px = rest.split(b"\n", 1)
    assert head == b"P6" and size == f"{W} {H}".encode(), size
    return px


def at(px, x, y):
    i = (y * W + x) * 3
    return px[i], px[i + 1], px[i + 2]


def main(image):
    os.makedirs("build", exist_ok=True)
    stick = "build/test_color_stick.img"
    d = "/PIONEER/USBANLZ/P001/00000001/"
    make_image(stick, {"/Contents/Color.wav": sine(),
                       d + "ANLZ0000.DAT": anlz("/Contents/Color.wav", 120.0, beats=120),
                       d + "ANLZ0000.EXT": pwv5(SECONDS),
                       "/PIONEER/rekordbox/export.pdb": export_pdb(
                           [(1, "/Contents/Color.wav", d + "ANLZ0000.DAT", "Color", 7)], keys=[(7, "8A")])})
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"cdj2000-color-{os.getpid()}.mon")
    env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(kport))
    if MACHINE == "cdj2000":
        env.update(CDJ_BF531_FLASH="build/gui.flash", CDJ_DSP_AUDIO="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_color.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out = [""]
    def pump(secs):
        end = time.time() + secs
        while time.time() < end:
            out[0] += (p.stdout.read() or b"").decode(errors="replace"); time.sleep(0.05)
    def wait_for(pat, secs):
        end = time.time() + secs
        while time.time() < end:
            if re.search(pat, out[0]): return True
            pump(0.1)
        return False
    mons = socket.socket(socket.AF_UNIX)
    def dump(name):
        path = os.path.abspath(f"build/test_color_{name}.ppm")
        if os.path.exists(path): os.unlink(path)
        mons.send(f"screendump {path}\n".encode())
        for _ in range(60):
            if os.path.exists(path) and os.path.getsize(path) >= W * H * 3: break
            time.sleep(0.05)
        time.sleep(0.2)
        try: mons.recv(65536)
        except BlockingIOError: pass
        return ppm(path)

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else "")); 
        if not ok: fails.append(name)
    try:
        for _ in range(50):
            try: mons.connect(mon); break
            except OSError: time.sleep(0.1)
        mons.setblocking(False)
        check("the track loads", wait_for(r"deck: loaded Color\.wav", 25))
        pump(2.0)
        a = dump("loaded")
        reds = sum(1 for x in range(HEAD_X + 2, W) for y in range(WAVE_Y0, WAVE_Y1)
                   if at(a, x, y)[0] > 180 and at(a, x, y)[1] < 100 and at(a, x, y)[2] < 100)
        greens = sum(1 for x in range(HEAD_X + 2, W) for y in range(WAVE_Y0, WAVE_Y1)
                     if at(a, x, y)[1] > 150 and at(a, x, y)[0] < 120 and at(a, x, y)[2] < 120)
        blues = sum(1 for x in range(HEAD_X + 2, W) for y in range(WAVE_Y0, WAVE_Y1)
                    if at(a, x, y)[2] > 180 and at(a, x, y)[0] < 120 and at(a, x, y)[1] < 120)
        # The musical key, read from export.pdb's keys table, shown on screen.
        check("the track's key is read from export.pdb (key 8A)", "key 8A" in out[0], "console")
        if MACHINE == "cdj2000":                        # "KEY 8A", the key in lime
            keypx = sum(1 for x in range(184, 304) for y in range(160, 186)
                        if at(a, x, y)[1] > 180 and at(a, x, y)[2] < 110 and at(a, x, y)[0] > 120)
            check("and the KEY readout is drawn", keypx > 15, f"{keypx} lime px at KEY")
        else:                                           # XDJ: at the title bar's right, a white badge then the key
            keypx = sum(1 for x in range(690, 797) for y in range(62, 97) if min(at(a, x, y)) > 220)
            check("and the KEY readout is drawn", keypx > 120, f"{keypx} white px at the title bar's right")
        check("the waveform is drawn in the analysis colours: red bands", reds > 60, f"{reds} red px")
        check("green bands", greens > 60, f"{greens} green px")
        check("blue bands", blues > 60, f"{blues} blue px")
        check("no fault", "BL-masked" not in open("build/test_color.qemu.log").read()
              and "SPORT1 RX queue full" not in open("build/test_color.qemu.log").read())
    finally:
        p.kill(); p.wait()
        try: os.unlink(mon)
        except OSError: pass
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
