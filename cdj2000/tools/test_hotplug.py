#!/usr/bin/env python3
"""A stick plugged in and pulled out while FreeDJ runs (main/stick.cpp), on
the emulated deck: it boots with the port empty; then, through QEMU's
monitor:

  - a device that can't be used (no FAT) is tried twice, then left alone
    until it is pulled out;
  - a stick of plain audio files (no rekordbox) is plugged in: mounted,
    scanned, its first track loaded and drawn on the screen;
  - PLAY, then the stick pulled out while playing: the deck stops and is
    emptied, and the screen goes back to the empty deck;
  - a rekordbox stick plugged in after it: mounted, its track loaded, nothing
    of the first stick's left.

  python3 tools/test_hotplug.py build/main.bin      (CDJ_QEMU= another qemu)
"""
import os, re, select, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env
from test_usb import wav
from test_screen import click_track, ppm, at, W, H, HEAD_X, WAVE_Y0, WAVE_Y1, TITLE

SOCK = "build/hotplug-monitor.sock"
PLAY = "0x10:0x01:200"                          # the PLAY key's panel bit (tools/test_screen.py)


class Deck:
    """The emulator, its console read as it comes, its monitor on a socket,
    its panel keys on a UDP port."""

    def __init__(self, image):
        if os.path.exists(SOCK):
            os.unlink(SOCK)
        keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        keys.bind(("127.0.0.1", 0))
        self.kport = keys.getsockname()[1]
        keys.close()
        env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(self.kport))
        if MACHINE == "cdj2000":
            env.update(CDJ_BF531_FLASH="build/gui.flash", CDJ_DSP_AUDIO="1", **dsp_idle_env())
        self.log = "build/test_hotplug.qemu.log"
        self.p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-audio", "none",
                                   "-monitor", f"unix:{SOCK},server,nowait", "-serial", "stdio", "-serial", "null"],
                                  stdout=subprocess.PIPE, stderr=open(self.log, "w"), stdin=subprocess.DEVNULL, env=env)
        self.out = b""
        for _ in range(50):
            if os.path.exists(SOCK):
                break
            time.sleep(0.1)
        self.mon = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.mon.connect(SOCK)

    def text(self, after=0):
        return self.out[after:].decode(errors="replace")

    def pump(self, seconds):
        until = time.time() + seconds
        while time.time() < until:
            r, _, _ = select.select([self.p.stdout], [], [], 0.1)
            if r:
                chunk = os.read(self.p.stdout.fileno(), 65536)
                if not chunk:
                    return
                self.out += chunk

    def wait_for(self, what, seconds, after=0):
        """True once `what` (a regex) is on the console past offset `after`."""
        until = time.time() + seconds
        while time.time() < until:
            if re.search(what, self.text(after)):
                return True
            self.pump(0.2)
        return re.search(what, self.text(after)) is not None

    def monitor(self, line):
        self.mon.sendall(line.encode() + b"\n")
        time.sleep(0.3)
        try:
            self.mon.setblocking(False)
            self.mon.recv(65536)                    # the monitor's echo and prompt: not checked
        except BlockingIOError:
            pass
        finally:
            self.mon.setblocking(True)

    def plug(self, n, img):
        self.monitor(f"drive_add 0 if=none,id=stk{n},file={img},format=raw,snapshot=on")
        self.monitor(f"device_add usb-storage,drive=stk{n},port=1,id=stkdev{n}")

    def pull(self, n):
        self.monitor(f"device_del stkdev{n}")

    def key(self, k):
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(k.encode(), ("127.0.0.1", self.kport))

    def screen(self, name):
        path = os.path.abspath(f"build/test_hotplug_{name}.ppm")
        if os.path.exists(path):
            os.unlink(path)
        self.monitor(f"screendump {path}")
        for _ in range(60):
            if os.path.exists(path) and os.path.getsize(path) >= W * H * 3:
                break
            time.sleep(0.05)
        time.sleep(0.2)
        return ppm(path)

    def stop(self):
        self.p.kill()
        self.p.wait()
        return open(self.log, errors="replace").read()


def drawn(px):
    """What a loaded track puts on the screen: the red playhead over the
    waveform, and bright pixels where the title is written."""
    red = at(px, HEAD_X, (WAVE_Y0 + WAVE_Y1) // 2)
    title = sum(1 for x in range(TITLE[0], TITLE[1]) for y in range(TITLE[2], TITLE[3]) if min(at(px, x, y)) > 180)
    return red[0] > 200 and red[1] < 90 and red[2] < 90, title


def main(image):
    os.makedirs("build", exist_ok=True)
    blank = "build/hotplug_blank.img"
    with open(blank, "wb") as f:
        f.truncate(4 << 20)                     # no partition table, no FAT: a stick nobody formatted
    plain = "build/hotplug_plain.img"
    make_image(plain, {"/Set/one.wav": click_track(), "/Set/two.wav": wav(1.0), "/Set/three.flac": b"fLaC" + bytes(400)})
    rb_audio = "/Contents/Artist/analysed.wav"
    rb = "build/hotplug_rekordbox.img"
    make_image(rb, {rb_audio: wav(1.0), "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(rb_audio, 124.0)})

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok:
            fails.append(name)

    deck = Deck(image)
    try:
        check("boots with the port empty and waits", deck.wait_for("usb: waiting for a stick", 30))
        deck.pump(1.5)
        empty_red, empty_title = drawn(deck.screen("empty"))

        at0 = len(deck.out)
        deck.plug(1, blank)
        check("a device that can't be used: seen on the port", deck.wait_for("usb: a device on the port", 10, at0))
        check("... tried, and found to have no FAT", deck.wait_for("usb: no FAT file system", 10, at0))
        check("... given up on after two tries",
              deck.wait_for("usb: can't use this device", 10, at0) and deck.text(at0).count("usb: no FAT file system") == 2,
              f"{deck.text(at0).count('usb: no FAT file system')} tries")
        deck.pump(2)
        check("... and left alone while it stays in", deck.text(at0).count("usb: no FAT file system") == 2)
        at0 = len(deck.out)
        deck.pull(1)
        check("pulled out: the port is free again", deck.wait_for("usb: port empty", 5, at0))

        at0 = len(deck.out)
        deck.plug(2, plain)
        check("a stick plugged in is seen on the port", deck.wait_for("usb: a device on the port", 10, at0))
        check("... enumerated", deck.wait_for("usb: stick ready", 10, at0))
        check("... its plain files listed (WAV and FLAC)",
              deck.wait_for(re.escape("usb: 3 other audio files (MP3, WAV, FLAC) on the stick"), 15, at0))
        check("... and its first track loaded", deck.wait_for(r"deck: loaded one\.wav", 10, at0))
        deck.pump(1.5)
        red, title = drawn(deck.screen("loaded"))
        check("... and drawn: the playhead and the title", red and title > 40, f"{title} bright title pixels")

        deck.key(PLAY)
        check("PLAY plays", deck.wait_for(r"deck: play at", 5, at0))
        deck.pump(1)
        at0 = len(deck.out)
        deck.pull(2)
        check("pulled out while playing: the deck is emptied", deck.wait_for("deck: ejected", 10, at0))
        check("... and the stick forgotten", deck.wait_for("usb: stick removed", 5, at0))
        check("... nothing loaded, nothing playing (the next summary)", deck.wait_for(r"deck: no track", 8, at0))
        check("... and it doesn't start playing again", not re.search(r"deck: .*playing", deck.text(at0)))
        red, title = drawn(deck.screen("ejected"))
        check("the screen is back to the empty deck's: no playhead, no title",
              red == empty_red and title <= empty_title + 5, f"playhead {red} (empty {empty_red}), {title} title pixels (empty {empty_title})")

        at0 = len(deck.out)
        deck.plug(3, rb)
        check("a second stick (rekordbox) is mounted", deck.wait_for("usb: 1 analysed track on the stick", 15, at0))
        check("... its track loaded, with its grid", deck.wait_for(r"deck: loaded analysed\.wav", 10, at0))
        check("... and nothing of the first stick's left", "/usb/Set/" not in deck.text(at0))
        check("the network services started once", deck.text().count("dbserver: ") == 1)
    finally:
        err = deck.stop()
    out = deck.text()
    check("no fault", "fatal" not in out and "BL-masked" not in err)
    print("\n--- console\n" + out.strip())
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
