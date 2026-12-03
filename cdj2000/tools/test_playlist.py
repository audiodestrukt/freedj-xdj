#!/usr/bin/env python3
"""Playlist & folder navigation in the XDJ-1000MK2 touch browser: the BROWSE
knob opens the rekordbox playlist tree (folders + playlists) over the deck;
tapping a folder drills in, tapping a playlist shows its tracks, tapping a
track loads it, and BACK walks back up.  Exercises pdb playlist-tree (type 7)
and entries (type 8) parsing, the engine's browse navigation, and the drill
in/out on both tap and the BACK key.  XDJ-only (a no-op pass on the CDJ-2000).

  python3 tools/test_playlist.py build-xdj1000mk2/main.bin
"""
import os, re, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from pdbimage import export_pdb
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env
from panel_keys import key_msg

W, H = 800, 480
Y0, RH = 102, 28      # the XDJ skin's list rows (common/xdj_skin.h)


def wav():
    pcm = b"\0\0\0\0" * 44100 * 4
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(pcm)) + pcm


def row_y(r):
    return Y0 + r * RH + RH // 2


def ppm(path):
    d = open(path, "rb").read()
    head, rest = d.split(b"\n", 1); _sz, rest = rest.split(b"\n", 1); _m, px = rest.split(b"\n", 1)
    return px


def main(image):
    if MACHINE == "cdj2000":
        print("ok   no touch screen on the CDJ-2000 (skipped)\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    files, tracks = {}, []
    for n in range(1, 5):                       # t1..t4
        audio = f"/Contents/t{n}.wav"
        d = f"/PIONEER/USBANLZ/P001/{n:08d}/"
        files[audio] = wav()
        files[d + "ANLZ0000.DAT"] = anlz(audio, 120.0, beats=8)
        tracks.append((n, audio, d + "ANLZ0000.DAT", f"t{n}"))
    # Tree: a folder "Crates" (id 10, sort 0) holding playlist "Night" (id 11);
    # a top-level playlist "Faves" (id 12, sort 1).  Entries reference track ids.
    pls = [(10, 0, 0, True, "Crates"), (11, 10, 0, False, "Night"), (12, 0, 1, False, "Faves")]
    entries = [(11, 2, 0), (11, 3, 1), (12, 1, 0)]      # Night: t2,t3 ; Faves: t1
    files["/PIONEER/rekordbox/export.pdb"] = export_pdb(tracks, playlists=pls, playlist_entries=entries)
    stick = "build/test_playlist_stick.img"
    make_image(stick, files)

    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    mon = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-pl-{os.getpid()}.mon")
    env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{mon},server,nowait",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_playlist.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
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
    def tap(r, until=None):                     # one tap; retry only until the effect lands
        for _ in range(4):
            send(f"400:{row_y(r)}:400:tap"); pump(0.5)
            if until is None or re.search(until, out[0]): return
    def back(): send(key_msg("back"))
    mons = socket.socket(socket.AF_UNIX)
    for _ in range(50):
        try: mons.connect(mon); break
        except OSError: time.sleep(0.1)
    mons.setblocking(False)
    def dump(name):
        path = os.path.abspath(f"build/test_playlist_{name}.ppm")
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
        check("the stick's tracks load", bool(wait_for(r"deck: loaded t1\.wav", 25)))
        check("export.pdb playlists are read", bool(wait_for(r"usb: 3 playlist nodes, 3 entries", 3)))
        # Open the browser: the knob opens the tree root.
        send("0x0E:1:0:rot")
        check("the knob opens the playlist tree", bool(wait_for(r"deck: browse \d+/3", 4)))
        dump("tree")
        # Root rows: 0 All Tracks, 1 Crates (folder), 2 Faves (playlist).
        # Drill into the Crates folder.
        tap(1, r"deck: browse folder Crates")
        check("tapping a folder drills in", bool(wait_for(r"deck: browse folder Crates", 4)))
        check("the folder shows its one playlist", bool(wait_for(r"deck: browse 1 rows", 4)))
        # Open the Night playlist -> its two tracks (t2, t3).
        tap(0, r"deck: browse playlist Night")
        check("tapping a playlist shows its tracks", bool(wait_for(r"deck: browse playlist Night", 4)))
        check("the playlist has its two entries", bool(wait_for(r"deck: browse 2 rows", 4)))
        dump("playlist")
        # Load the first track of the playlist (t2).
        tap(0, r"deck: loaded t2\.wav")
        check("tapping a track in a playlist loads it", bool(wait_for(r"deck: loaded t2\.wav", 4)))
        # Reopen, and check BACK walks up: root -> Crates -> back to root.
        send("0x0E:1:0:rot"); wait_for(r"deck: browse \d+/3", 3)
        tap(1, r"deck: browse folder Crates"); wait_for(r"deck: browse folder Crates", 3)
        back()
        check("BACK leaves the folder (3 root rows again)", bool(wait_for(r"deck: browse back", 3)) and bool(wait_for(r"deck: browse 3 rows", 3)))
        # The All Tracks row lists every track on the stick.
        send("0x0E:1:0:rot"); wait_for(r"deck: browse \d+/3", 3)
        tap(0, r"deck: browse all tracks")
        check("All Tracks lists the whole stick (4)", bool(wait_for(r"deck: browse 4 rows", 4)))
        check("no fault", "fatal" not in out[0] and "BL-masked" not in open("build/test_playlist.qemu.log").read())
    finally:
        p.kill(); p.wait()
        try: os.unlink(mon)
        except OSError: pass
    print("\n".join(l for l in out[0].splitlines() if "browse" in l or "loaded t" in l or "playlist node" in l))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
