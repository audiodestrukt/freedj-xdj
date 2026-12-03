#!/usr/bin/env python3
"""The touch browser on the emulated XDJ-1000MK2: turning the BROWSE knob opens
a track list over the deck; touching a row loads that track.  Verifies the
browse view (deck_draw), the engine's browse state, and touch->load routing.

XDJ-only (the CDJ-2000 has no touch screen): a no-op pass there.

  python3 tools/test_browse.py build-xdj1000mk2/main.bin
"""
import os, re, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env

W, H = 800, 480
BROWSE_Y0, ROW_H, ROWS = 102, 28, 7      # the XDJ skin's list (common/xdj_skin.h: xdj_band, XDJ_LIST_ROW)
NAMES = [f"{i:02d} trk" for i in range(1, 17)]   # 16 tracks: more than one window


def wav():
    pcm = b"\0\0\0\0" * 44100 * 4
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(pcm)) + pcm


def ppm(path):
    d = open(path, "rb").read()
    head, rest = d.split(b"\n", 1); size, rest = rest.split(b"\n", 1); _, px = rest.split(b"\n", 1)
    assert head == b"P6" and size == f"{W} {H}".encode(), size
    return px


def bright(px, y0, y1):            # count bright (text) pixels in a horizontal band
    return sum(1 for i in range(y0 * W * 3, y1 * W * 3, 3) if min(px[i], px[i+1], px[i+2]) > 170)


def main(image):
    if MACHINE == "cdj2000":
        print("ok   no touch screen on the CDJ-2000 (skipped)\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    files = {}
    for i, nm in enumerate(NAMES, 1):
        audio = f"/Contents/{nm}.wav"
        files[audio] = wav()
        files[f"/PIONEER/USBANLZ/P001/{i:08d}/ANLZ0000.DAT"] = anlz(audio, 120.0, beats=8)
    stick = "build/test_browse_stick.img"
    make_image(stick, files)
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-browse-{os.getpid()}.mon")
    env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_browse.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out = [""]
    def pump(secs):
        end = time.time() + secs
        while time.time() < end:
            out[0] += (p.stdout.read() or b"").decode(errors="replace"); time.sleep(0.05)
    def wait_for(pat, secs):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pat, out[0])
            if m: return m
            pump(0.1)
        return None
    def send(m): socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(m.encode(), ("127.0.0.1", kport))
    mons = socket.socket(socket.AF_UNIX)
    def dump(name):
        path = os.path.abspath(f"build/test_browse_{name}.ppm")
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
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
    try:
        for _ in range(50):
            try: mons.connect(mon); break
            except OSError: time.sleep(0.1)
        mons.setblocking(False)
        check("the first track auto-loads", bool(wait_for(r"deck: loaded 01 trk\.wav", 25)))
        dump("deck")
        # Turn the BROWSE knob: opens the list and moves the highlight.
        send("0x0E:1:0:rot")
        check("the knob opens the browse list", bool(wait_for(r"deck: browse 2/16", 4)))
        b = dump("browse")
        rowspx = bright(b, BROWSE_Y0, BROWSE_Y0 + ROWS * ROW_H)
        check("the track list is drawn", rowspx > 600, f"{rowspx} text px in the list")
        # Scroll past the 7-row window: select track 15 (index 14) -> the list
        # scrolls so browseTop = 14 - 7 + 1 = 8, and the row sits at window pos 6.
        send("0x0E:13:0:rot")
        check("the knob scrolls the list past one window", bool(wait_for(r"deck: browse 15/16", 4)))
        s2 = dump("scrolled")
        check("the scrolled list is still drawn", bright(s2, BROWSE_Y0, BROWSE_Y0 + ROWS * ROW_H) > 600)
        # Tap that selected row at its on-screen position (window index 6): the
        # tap->row math must add browseTop (8) back, landing on index 14 = track 15.
        WIN = ROWS - 1
        ty = BROWSE_Y0 + WIN * ROW_H + ROW_H // 2
        for _ in range(3):
            send(f"400:{ty}:400:tap"); pump(0.5)
            if re.search(r"deck: browse load 15", out[0]): break
        check("a tap in a scrolled list resolves to the right track (browseTop math)",
              bool(wait_for(r"deck: loaded 15 trk\.wav", 4)))
        check("browse load reports row 15 (not the window index)", bool(re.search(r"deck: browse load 15 ", out[0])))
        check("no fault", "fatal" not in out[0] and "BL-masked" not in open("build/test_browse.qemu.log").read())
    finally:
        p.kill(); p.wait()
        try: os.unlink(mon)
        except OSError: pass
    print("\n".join(l for l in out[0].splitlines() if "browse" in l or "loaded" in l))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
