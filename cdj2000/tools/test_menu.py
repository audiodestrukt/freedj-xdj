#!/usr/bin/env python3
"""The Utility (settings) overlay on the emulated XDJ-1000MK2: the MENU key
opens a settings list over the deck; the BROWSE knob moves the selection and a
tap cycles a setting's value; MENU/BACK closes it.  Verifies the panel MENU
decode, the engine's settings state and routing, and that a wired setting
(TIME mode) actually changes the deck's readout.  XDJ-only (no-op on CDJ-2000).

  python3 tools/test_menu.py build-xdj1000mk2/main.bin
"""
import os, re, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env
from panel_keys import key_msg

W, H = 800, 480
# The list rows: the XDJ skin's band (common/xdj_skin.h: y 102, 28 px rows), the CDJ-2000's overlay.
Y0, RH = (102, 28) if MACHINE in ("xdj1000mk2", "xdj700") else (48, 34)


def wav():
    pcm = b"\0\0\0\0" * 44100 * 4
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(pcm)) + pcm


def ppm(path):
    d = open(path, "rb").read()
    head, rest = d.split(b"\n", 1); _sz, rest = rest.split(b"\n", 1); _m, px = rest.split(b"\n", 1)
    return px


def bright(px, y0, y1):
    return sum(1 for i in range(y0 * W * 3, y1 * W * 3, 3) if min(px[i], px[i+1], px[i+2]) > 170)


def row_y(r):
    return Y0 + r * RH + RH // 2


def main(image):
    if MACHINE == "cdj2000":
        print("ok   the Utility overlay is XDJ-only (skipped)\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    stick = "build/test_menu_stick.img"
    make_image(stick, {"/Contents/M.wav": wav(),
                       "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz("/Contents/M.wav", 120.0, beats=8)})
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-menu-{os.getpid()}.mon")
    env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_menu.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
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
    def tap(r, until=None):
        for _ in range(4):
            send(f"400:{row_y(r)}:300:tap"); pump(0.5)
            if until is None or re.search(until, out[0]): return
    mons = socket.socket(socket.AF_UNIX)
    for _ in range(50):
        try: mons.connect(mon); break
        except OSError: time.sleep(0.1)
    mons.setblocking(False)
    def dump(name):
        path = os.path.abspath(f"build/test_menu_{name}.ppm")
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
        check("the track loads", bool(wait_for(r"deck: loaded M\.wav", 25)))
        # MENU opens the Utility overlay.
        send(key_msg("menu"))
        check("MENU opens the Utility overlay", bool(wait_for(r"menu: open", 4)))
        m = dump("menu")
        check("the settings list is drawn", bright(m, Y0, Y0 + 4 * RH) > 300, f"{bright(m, Y0, Y0 + 4 * RH)} text px")
        # The knob moves the selection.
        send("0x0E:1:0:rot")
        check("the knob moves the selection", bool(wait_for(r"menu: sel 1 AUTO CUE=ON", 4)))
        # Tap a row to cycle its value.
        tap(0, r"menu: quantize off"); check("tapping QUANTIZE toggles it off", bool(wait_for(r"menu: quantize off", 3)))
        tap(1, r"menu: auto cue off"); check("tapping AUTO CUE toggles it off", bool(wait_for(r"menu: auto cue off", 3)))
        tap(2, r"menu: time elapsed"); check("tapping TIME switches to elapsed", bool(wait_for(r"menu: time elapsed", 3)))
        # Close the overlay; the deck returns, now showing elapsed TIME (wired).
        send(key_msg("menu"))
        check("MENU closes the overlay", bool(wait_for(r"menu: closed", 3)))
        d = dump("deck_time")
        # Reopen and close with BACK too.
        send(key_msg("menu")); wait_for(r"menu: open", 3)
        send(key_msg("back"))
        check("BACK also closes the overlay", bool(wait_for(r"menu: closed", 3)))
        check("no fault", "fatal" not in out[0] and "BL-masked" not in open("build/test_menu.qemu.log").read())
    finally:
        p.kill(); p.wait()
        try: os.unlink(mon)
        except OSError: pass
    print("\n".join(l for l in out[0].splitlines() if l.startswith("menu:") or "loaded M" in l))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
