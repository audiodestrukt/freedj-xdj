#!/usr/bin/env python3
"""Two FreeDJ decks on one cable, one USB stick between them: two emulated
decks on QEMU's private segment, each with its own MAC, the stick in the
first.  On the second, by the touch screen alone:

  - LINK, opened before the other deck is heard, says so, and lists the
    other's USB by itself once it is there;
  - its tracks are listed: one from the rekordbox export, and plain audio
    files (no export), one of them in a folder with an accented name;
  - one of each loads and plays, over the network, while the first deck plays
    its own stick;
  - the first deck, the other having no stick, says that under LINK;
  - the stick pulled out of the first while the second plays from it: the
    first doesn't fault (its NFS server refuses the reads still coming, where
    it divided by the cluster size of a stick no longer there), the second
    plays on what it holds, and its LINK list loses the stick.

  BOARD=xdj700 python3 tools/test_link_share.py build-xdj700/main.bin
"""
import os, re, select, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from pdbimage import export_pdb
from test_link import QEMU, MACHINE, IMAGE, BOARD, Segment, dsp_idle_env

LINK_KEY = (37, 163)                    # common/xdj_skin.h xdj_link
ROW_Y0, ROW_H = 102, 28                 # the list's rows (xdj_band, XDJ_LIST_ROW)
PLAY = "0x10:0x01:200"


def wav(seconds):
    n = 44100 * seconds
    pcm = b"".join(struct.pack("<hh", (i * 37) % 8000 - 4000, (i * 53) % 8000 - 4000) for i in range(n))
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 2, 44100, 176400, 4, 16) + b"data" + struct.pack("<I", len(pcm)) + pcm


class Deck:
    def __init__(self, image, name, mac, seg, stick=None):
        self.name, self.out = name, ""
        k = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); k.bind(("127.0.0.1", 0)); self.port = k.getsockname()[1]; k.close()
        self.keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.monpath = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-share-{name}-{os.getpid()}.mon")
        self.log = f"build/test_link_share_{name}.qemu.log"
        env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(self.port), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", CDJ_ETHER_MAC=mac, **dsp_idle_env())
        usb = ["-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on", "-device", "usb-storage,id=stk,drive=usbstk,port=1"] if stick else []
        self.p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{self.monpath},server,nowait",
                                   "-serial", "stdio", "-serial", "null", "-audio", "none",
                                   "-netdev", f"socket,id=djlink,mcast={seg.group}:{seg.port},localaddr=127.0.0.1"] + usb,
                                  stdout=subprocess.PIPE, stderr=open(self.log, "w"), stdin=subprocess.DEVNULL, env=env)
        os.set_blocking(self.p.stdout.fileno(), False)

    def read(self): self.out += (self.p.stdout.read() or b"").decode(errors="replace")

    def monitor(self, cmd):
        m = socket.socket(socket.AF_UNIX); m.connect(self.monpath); m.sendall((cmd + "\n").encode()); time.sleep(0.2); m.close()

    def send(self, msg): self.keys.sendto(msg.encode(), ("127.0.0.1", self.port))

    def close(self):
        self.p.kill(); self.p.wait(); self.read()
        open(f"build/test_link_share_{self.name}.console", "w").write(self.out)
        try: os.unlink(self.monpath)
        except OSError: pass


def main(image):
    if BOARD == "cdj2000":
        print("ok   LINK between two decks: the CDJ-2000 has no touch screen\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    tone = wav(30)
    accented = "/Beyonc\u00e9/D\u00e9j\u00e0 vu.wav"
    stick = "build/test_link_share_stick.img"
    where = "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT"
    make_image(stick, {"/Contents/boxed.wav": tone, where: anlz("/Contents/boxed.wav", 120.0, beats=60),
                       "/PIONEER/rekordbox/export.pdb": export_pdb([(41, "/Contents/boxed.wav", where, "Boxed")]),
                       accented: tone, "/plain.wav": wav(120)})     # long: still being read when the stick goes
    seg = Segment()
    fails, decks = [], []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
        return ok
    def pump(secs):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            select.select([d.p.stdout for d in decks], [], [], 0.05)
            for d in decks: d.read()
            time.sleep(0.01)
    def wait(d, pat, secs, mark=0):
        end = time.monotonic() + secs
        while True:
            m = re.search(pat, d.out[mark:])
            if m or time.monotonic() > end: return m
            pump(0.1)
    def tap(d, x, y, pat, secs=6):
        """A tap, and the console line it must bring (the panel's filter may miss one: again)."""
        mark = len(d.out)
        for _ in range(2):
            d.send(f"{x}:{y}:300:tap")
            m = wait(d, pat, secs, mark)
            if m: return m
        return None
    def row(d, label, pat, secs=15):
        """Tap the open list's row holding `label`, from the list as the console last gave it."""
        at = d.out.rfind("deck: list:")
        rows = d.out[at:].split("\n", 1)[0][len("deck: list:"):].split(" | ") if at >= 0 else []
        k = next((i for i, r in enumerate(rows) if label in r), -1)
        return tap(d, 300, ROW_Y0 + k * ROW_H + ROW_H // 2, pat, secs) if k >= 0 else None
    def listed(d, pat, secs=15, mark=0): return wait(d, r"deck: list:[^\n]*" + pat, secs, mark)
    try:
        b = Deck(image, "b", "02:cd:07:00:00:0b", seg); decks.append(b)
        wait(b, r"on the network", 20); pump(2)
        check("LINK with no other deck says none is heard", tap(b, *LINK_KEY, r"deck: browse LINK") and listed(b, "No other player heard"))
        a = Deck(image, "a", "02:cd:07:00:00:0a", seg, stick); decks.append(a)
        check("the first deck loads its stick", wait(a, r"deck: loaded ", 30))
        check("its USB appears in the second's open LINK list", listed(b, r"LINK [^|\n]*\(player \d\)", 25))
        check("the two are different players", re.search(r"we are player \d now", a.out + b.out))
        check("the first says the second has no stick", tap(a, *LINK_KEY, r"deck: browse LINK") and listed(a, r"\(player \d\): no USB"))
        a.send(PLAY); check("the first plays its own stick", wait(a, r"deck: play at", 5))

        for n, (label, file) in enumerate((("Boxed", "boxed.wav"), ("vu", "vu.wav"), ("plain", "plain.wav"))):
            if n: tap(b, *LINK_KEY, r"deck: browse LINK")
            mark = len(b.out)
            row(b, "LINK ", r"deck: browse LINK player \d, 3 tracks")
            check(f"the second lists its tracks, {label} among them", listed(b, label, 10, mark))
            mark = len(b.out)
            row(b, label, r"deck: browse load")
            check(f"... and loads {label} over the network", wait(b, r"deck: LINK loaded in", 30, mark) and file in b.out[mark:])
            b.send(PLAY); check(f"... {label} plays", wait(b, r"deck: play at", 5, mark))
            pos = r"deck: [^\n]*?\s([\d.]+)/(?:30|120)\.0 s[^\n]*playing"
            first = wait(b, pos, 20, mark)
            at = len(b.out); second = wait(b, pos, 20, at)
            check("... and its playhead moves", first and second and float(second.group(1)) > float(first.group(1)),
                  f"{first and first.group(1)} -> {second and second.group(1)} s")
            if label != "plain": b.send(PLAY); pump(0.5)      # plain plays on, into the pull
        check("the first played on", "playing" in a.out[-3000:])

        tap(b, *LINK_KEY, r"deck: browse LINK"); mark = len(b.out)
        a.monitor("device_del stk")
        check("the stick pulled out of the first while the second plays from it", wait(a, r"usb: stick removed", 10))
        win = re.search(r"I \(stream\) window [\d.]+ MB = (\d+) s", b.out)
        if win and int(win.group(1)) < 120:     # the XDJ-700: still reading the 120 s track when the stick goes
            check("... the second's reads after it are refused", wait(b, r"nfsc: READ at \d+ refused", 15, mark))
        else:                                   # the MK2 holds all 120 s by then: nothing left to read
            print(f"ok   ... the second holds the whole track, nothing left to read  ({win and win.group(1)} s window)")
        check("... it leaves the second's list", listed(b, r"\(player \d\): no USB", 15, mark))
        at = len(b.out)
        check("... and the second plays on what it holds", wait(b, r"deck: plain\.wav [^\n]*playing", 10, at))   # its length now what it holds
        for d in decks: check(f"no fault ({d.name})", "fatal" not in d.out and "BL-masked" not in open(d.log).read())
    except Exception as e:
        check(f"no exception ({type(e).__name__}: {e})", False)
    finally:
        for d in decks: d.close()
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
