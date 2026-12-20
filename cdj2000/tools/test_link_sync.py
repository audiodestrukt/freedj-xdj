#!/usr/bin/env python3
"""SYNC between two FreeDJ decks: two emulated decks on one segment, a 136 BPM
track in the first and a 120 BPM one in the second.

Started apart (the second's cable out, both playing, so both are the tempo
master) and then joined:
  - one of them gives way: one master, and only one;
  - MASTER on the first makes it the master;
  - SYNC on the second: it plays at the first's 136 BPM; paused, it still
    follows the master's tempo; SYNC off, it is back at its own 120;
  - MASTER on the second hands it over, and the first, synced, follows it.
Started together (each hears the other's beats before either is the master):
  - one of them becomes the master.

  BOARD=xdj700 python3 tools/test_link_sync.py build-xdj700/main.bin
"""
import os, re, select, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from panel_keys import key_msg
from test_link import IMAGE, BOARD, Segment
from test_link_share import Deck, PLAY, wav


def main(image):
    if BOARD == "cdj2000":
        print("ok   SYNC between two decks: the CDJ-2000 has no MASTER key\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    tone, sticks = wav(120), {}
    for name, bpm in (("a", 136.0), ("b", 120.0)):
        sticks[name] = f"build/test_link_sync_{name}.img"
        make_image(sticks[name], {"/Contents/beat.wav": tone, "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz("/Contents/beat.wav", bpm, beats=230)})
    fails, decks = [], []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)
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
    def last(d, pat):
        m = re.findall(pat, d.out)
        return m[-1] if m else None
    def bpm(d): return float(last(d, r"%\s+([\d.]+) BPM") or 0)
    def masters(): return [d.name for d in decks if "WE ARE MASTER" in (last(d, r"link: player[^\n]*\n") or "")]
    def settle(cond, secs=13):
        """The decks' own status lines (one every 5 s) come to say it."""
        end = time.monotonic() + secs
        while time.monotonic() < end and not cond(): pump(0.2)
        return cond()
    def press(d, key, pat):
        mark = len(d.out)
        for _ in range(2):
            d.send(key_msg(key, 250))
            if wait(d, pat, 3, mark): return True
        return False
    def start(cut):
        seg = Segment()
        decks[:] = [Deck(image, "a", "02:cd:07:00:00:0a", seg, sticks["a"]), Deck(image, "b", "02:cd:07:00:00:0b", seg, sticks["b"])]
        if cut:
            for _ in range(50):
                try: decks[1].monitor("set_link djlink off"); break
                except OSError: time.sleep(0.1)
        check("both decks load", all(wait(d, r"deck: loaded ", 30) for d in decks))
        if not cut: wait(decks[0], r"peers 1", 10); wait(decks[1], r"peers 1", 10)
        for d in decks: d.send(PLAY)
        check("both play", all(wait(d, r"deck: play at", 5) for d in decks))
    def finish():
        for d in decks:
            check(f"no fault ({d.name})", "fatal" not in d.out and "BL-masked" not in open(d.log).read())
            d.close()
        decks.clear()
    try:
        start(cut=True)
        a, b = decks
        check("apart, both are the master", settle(lambda: len(masters()) == 2), f"{masters()}")
        b.monitor("set_link djlink on")
        check("joined, one of them gives way", settle(lambda: len(masters()) == 1, 15), f"{masters()}")
        press(a, "master", r"deck: master requested")
        check("MASTER on the first makes it the master", settle(lambda: masters() == ["a"]), f"{masters()}")
        check("the second still plays at its own 120", abs(bpm(b) - 120) < 0.1, f"{bpm(b)} BPM")
        check("SYNC on the second", press(b, "sync", r"deck: sync on"))
        check("... plays it at the master's 136", settle(lambda: abs(bpm(b) - 136) < 0.1), f"{bpm(b)} BPM")
        press(b, "sync", r"deck: sync off")
        check("... and off, back at 120", settle(lambda: abs(bpm(b) - 120) < 0.1), f"{bpm(b)} BPM")
        mark = len(b.out); b.send(PLAY); wait(b, r"deck: pause at", 5, mark)
        check("SYNC on the second, paused", press(b, "sync", r"deck: sync on"))
        check("... sets it to the master's 136", settle(lambda: abs(bpm(b) - 136) < 0.1), f"{bpm(b)} BPM")
        press(b, "sync", r"deck: sync off"); b.send(PLAY)
        press(b, "master", r"deck: master requested")
        check("MASTER on the second hands it over", settle(lambda: masters() == ["b"]), f"{masters()}")
        check("SYNC on the first", press(a, "sync", r"deck: sync on"))
        check("... plays it at the new master's 120", settle(lambda: abs(bpm(a) - 120) < 0.1 and abs(bpm(b) - 120) < 0.1), f"{bpm(a)}, {bpm(b)} BPM")
        finish()

        start(cut=False)
        check("started together, one of them becomes the master", settle(lambda: len(masters()) == 1, 16), f"{masters()}")
        finish()
    except Exception as e:
        check(f"no exception ({type(e).__name__}: {e})", False)
    finally:
        for d in decks: d.close()
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
