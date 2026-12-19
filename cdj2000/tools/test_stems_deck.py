#!/usr/bin/env python3
"""OverCue-prepared stems on the emulated XDJ-1000MK2: a stick OverCue
prepared (CDJMODS/), a track with stems loaded from the browse list; the
stems must be found, aligned to the deck's own decode, and drawn as PERFORM's
pads, a pad tap must mute its stem, and the deck must play on.

Needs the prepared stick image at ~/.local/share/opendeck-test/cdj2-stems.img
(STEMS_IMG= another); skipped without it.

  BOARD=xdj1000mk2 python3 tools/test_stems_deck.py build-xdj1000mk2/main.bin
"""
import os, re, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_link import QEMU, BOARD, MACHINE, dsp_idle_env
from test_browse import ppm, W, H

IMG = os.environ.get("STEMS_IMG", os.path.expanduser("~/.local/share/opendeck-test/cdj2-stems.img"))
TRACK = "Davani"                        # 002 - Davani - Brand New Funk.mp3: has stems on that stick
PERFORM = (725, 31)                     # the top row's fifth key (common/xdj_skin.h)
PADS = [(113, 135), (113, 187), (113, 239), (113, 291)]   # xdj_stem(0..3)'s middles
if BOARD == "xdj700": PADS = [(598, 174 + 42 * i) for i in range(4)]   # xdj_perform_stem(0..3)'s: the column beside its PERFORM keys
BLUE = (0x2f, 0x7f, 0xe0)


def px(img, x, y):
    i = (y * W + x) * 3
    return tuple(img[i:i + 3])


def near(a, b, tol=24):
    return all(abs(p - q) <= tol for p, q in zip(a, b))


def main(image):
    if MACHINE == "cdj2000":
        print("ok   no touch screen on the CDJ-2000 (skipped)\n\nall passed"); return 0
    if not os.path.exists(IMG):
        print(f"ok   no prepared stick at {IMG} (skipped)\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-stems-{os.getpid()}.mon")
    env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={IMG},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_stems_deck.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out = [""]

    def pump(secs):
        end = time.time() + secs
        while time.time() < end:
            out[0] += (p.stdout.read() or b"").decode(errors="replace"); time.sleep(0.05)

    def wait_for(pat, secs, since=0):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pat, out[0][since:])
            if m: return m
            pump(0.1)
        return None

    def send(m): socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(m.encode(), ("127.0.0.1", kport))
    def tap(xy): send(f"{xy[0]}:{xy[1]}:150:tap"); pump(0.6)
    mons = socket.socket(socket.AF_UNIX)

    def dump(name):
        path = os.path.abspath(f"build/test_stems_deck_{name}.ppm")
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
        check("the stick's library is read", bool(wait_for(r"usb: \d+ analysed tracks", 40)))
        # The knob opens the root menu: to All Tracks, in, then down the
        # list to the track, and push it.
        def turn_to(label, tries):
            for _ in range(tries):
                mark = len(out[0])
                send("0x0E:1:0:rot")
                m = wait_for(r"deck: browse (\d+)/(\d+) ([^\n]*)", 4, mark)
                if not m: return False
                if label in m.group(3): return True
            return False
        turn_to("All Tracks", 4)
        mark = len(out[0])
        send("0x11:0x01:150")
        wait_for(r"deck: browse all tracks", 4, mark)
        found = turn_to(TRACK, 40)
        check("the track is in the browse list", found)
        mark = len(out[0])
        send("0x11:0x01:150")
        check("and loads", bool(wait_for(r"deck: loaded [^\n]*" + TRACK, 15, mark)))
        check("its stems are found on the stick", bool(wait_for(r"stems: found, aligning", 5, mark)))
        m = wait_for(r"stems: (ready, ([+-]\d+) frames[^\n]*correlation ([\d.]+)|refused: [^\n]*)", 120, mark)
        check("they align to the deck's decode", bool(m and m.group(1).startswith("ready")), m.group(1) if m else "no verdict")

        tap(PERFORM)
        check("PERFORM puts the stem pads up", bool(wait_for(r"deck: perform on", 3)))
        pump(1.0)
        img = dump("pads")
        cols = [px(img, x, y - 18) for x, y in PADS]
        check("DRUMS, VOCAL and HARMONICS are lit", all(near(c, BLUE) for c in cols[:3]), f"{cols}")

        mark = len(out[0])
        tap(PADS[0])
        check("a tap on DRUMS mutes the drums", bool(wait_for(r"stems: drums off, vocal on, harmonics on", 3, mark)))
        pump(1.0)
        img = dump("muted")
        check("and its pad goes dark", not near(px(img, PADS[0][0], PADS[0][1] - 18), BLUE) and near(px(img, PADS[1][0], PADS[1][1] - 18), BLUE))

        # Play with the drums out: the deck keeps time.
        mark = len(out[0])
        send("0x10:0x01:150")
        pump(12.0)                      # two 5 s summary lines at least
        lines = re.findall(r"deck: [^\n]*?([\d.]+)/[\d.]+ s [^\n]*playing(?:  stems (\d+)%)?", out[0][mark:])
        times = [float(t) for t, _ in lines]
        served = [int(k) for _, k in lines if k]
        detail = f"{len(times)} position reports" + (f", {times[0]:.2f} -> {times[-1]:.2f} s" if times else "")
        check("it plays on in time with a stem muted", len(times) >= 2 and times[-1] - times[0] > 3.0, detail)
        # QEMU's SH-4 FPU is software and far slower than the deck's, so the
        # stems lag the playhead here at times (the original fills in); the
        # real deck's share is measured on the deck's console.
        # (the first report may be the lead: the stems start a little ahead of the playhead)
        check("then from the stems, not the original", bool(served) and served[-1] >= 50, f"stems served {served} %")

        mark = len(out[0])
        tap(PADS[3])
        check("FULL MIX brings every stem back", bool(wait_for(r"stems: drums on, vocal on, harmonics on", 3, mark)))
    finally:
        p.kill()
        p.wait()
        open("build/test_stems_deck.console", "w").write(out[0])
    print(f"\n{'FAILED' if fails else 'all passed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "build-xdj1000mk2/main.bin"))
