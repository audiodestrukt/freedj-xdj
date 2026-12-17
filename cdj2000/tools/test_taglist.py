#!/usr/bin/env python3
"""The tag list on the emulated XDJ-1000MK2 (the XDJ-700 draws the same
screen): the TAG LIST touch key opens the list of tagged tracks; its first
row tags (or removes) the loaded track; a tagged row loads that track; the
TAG TRACK key tags the loaded track, or the highlighted one in a list; BACK
or TAG LIST again closes it; and the browse list marks a tagged track.

XDJ-only (the CDJ-2000 has no touch screen): a no-op pass there.

  python3 tools/test_taglist.py build-xdj1000mk2/main.bin
"""
import os, re, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env

W, H = 800, 480
BROWSE_Y0, ROW_H = 102, 28                # the XDJ skin's list (common/xdj_skin.h: xdj_band, XDJ_LIST_ROW)
TAG_LIST_KEY = (293, 30)                  # the second of the top row's five keys (xdj_key(1))
NAMES = ["01 trk", "02 trk", "03 trk"]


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
    stick = "build/test_taglist_stick.img"
    make_image(stick, files)
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-taglist-{os.getpid()}.mon")
    env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_taglist.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out = [""]
    def pump(secs):
        end = time.time() + secs
        while time.time() < end:
            out[0] += (p.stdout.read() or b"").decode(errors="replace"); time.sleep(0.05)
    def wait_n(pat, n, secs):        # the n-th line matching pat, once it is there
        end = time.time() + secs
        while time.time() < end:
            ms = list(re.finditer(pat, out[0]))
            if len(ms) >= n: return ms[n - 1]
            pump(0.1)
        return None
    def send(m): socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(m.encode(), ("127.0.0.1", kport))
    def tap(x, y, pat, n):           # a tap until it is taken (the panel filter wants a few down frames)
        for _ in range(3):
            send(f"{x}:{y}:400:tap"); pump(0.6)
            if len(re.findall(pat, out[0])) >= n: return True
        return bool(wait_n(pat, n, 3))
    def row(r): return BROWSE_Y0 + r * ROW_H + ROW_H // 2
    mons = socket.socket(socket.AF_UNIX)
    def dump(name):
        path = os.path.abspath(f"build/test_taglist_{name}.ppm")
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
        check("the first track auto-loads", bool(wait_n(r"deck: loaded 01 trk\.wav", 1, 25)))
        pump(1.0)

        # TAG LIST opens an empty list: the loaded track's row and a note.
        check("the TAG LIST key opens the tag list", tap(*TAG_LIST_KEY, r"deck: browse TAG LIST, 2 rows", 1))
        px = dump("empty")
        check("the tag list is drawn", bright(px, BROWSE_Y0, BROWSE_Y0 + 2 * ROW_H) > 150)
        check("its first row tags the loaded track", tap(400, row(0), r"deck: tagged 01 trk\.wav \(1 tagged\)", 1))
        check("TAG LIST again closes it", tap(*TAG_LIST_KEY, r"deck: tag list closed", 1))

        # Load track 3 from the browse list, then tag it with the TAG TRACK key.
        send("0x0E:2:0:rot")
        check("the knob opens browse at track 3", bool(wait_n(r"deck: browse 3/3 03 trk", 1, 4)))
        send("0x11:1:300")
        check("the knob's push loads it", bool(wait_n(r"deck: loaded 03 trk\.wav", 1, 6)))
        pump(1.0)
        send("0x13:8:400")
        check("TAG TRACK tags the loaded track", bool(wait_n(r"deck: tagged 03 trk\.wav \(2 tagged\)", 1, 4)))

        # The list now: remove-loaded, 01 trk, 03 trk. A tagged row loads its track.
        check("the tag list lists both", tap(*TAG_LIST_KEY, r"deck: browse TAG LIST, 3 rows", 1))
        px = dump("two")
        check("both rows are drawn", bright(px, BROWSE_Y0, BROWSE_Y0 + 3 * ROW_H) > 250)
        check("a tagged row loads its track", tap(400, row(1), r"deck: tag list load 1 01 trk\.wav", 1))
        check("... track 1 is loaded again", bool(wait_n(r"deck: loaded 01 trk\.wav", 2, 6)))
        pump(1.0)

        # Its first row now removes the loaded (tagged) track; BACK closes the list.
        check("the tag list opens again", tap(*TAG_LIST_KEY, r"deck: browse TAG LIST, 3 rows", 2))
        check("its first row removes the loaded track", tap(400, row(0), r"deck: untagged 01 trk\.wav \(1 tagged\)", 1))
        send("0x13:4:400")
        check("BACK closes the tag list", bool(wait_n(r"deck: tag list closed", 2, 4)))

        # The browse list marks the track still tagged; TAG TRACK on a row there untags it.
        send("0x0E:2:0:rot")
        check("browse marks a tagged track", bool(wait_n(r"deck: browse 3/3 \* 03 trk", 1, 4)))
        send("0x13:8:400")
        check("TAG TRACK on the highlighted row untags it", bool(wait_n(r"deck: untagged 03 trk\.wav \(0 tagged\)", 1, 4)))
        send("0x0E:3:0:rot")                    # once round: back on track 3, its mark gone
        check("... the mark goes", bool(wait_n(r"deck: browse 3/3 03 trk", 2, 4)))
        n = len(re.findall(r"deck: (un)?tagged ", out[0]))
        check("each press tags or untags once", n == 4, f"{n} tag changes, wanted 4")
        check("no fault", "fatal" not in out[0] and "BL-masked" not in open("build/test_taglist.qemu.log").read())
    finally:
        p.kill(); p.wait()
        try: os.unlink(mon)
        except OSError: pass
    print("\n".join(l for l in out[0].splitlines() if "tag" in l or "browse" in l or "loaded" in l))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
