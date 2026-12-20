#!/usr/bin/env python3
"""The XDJ-700's PERFORM screen on the emulated deck, key by key: HOT CUE A, B,
C with REC and CALL, BEAT LOOP, REV and QUANTIZE, plain and under SLIP (the
unit's manual, pages 16 and 19-23), and what a load or an eject leaves of them.

Four decks, two at a time: a WAV and a FLAC for the sound of REV after a jump,
read from the DSP; one for the keys, one for SLIP and the loads.
The XDJ-700 only: the other boards have no such screen, a no-op pass there.

  BOARD=xdj700 python3 tools/test_perform_keys.py build-xdj700/main.bin
"""
import os, re, shutil, socket, struct, subprocess, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from deck_time import realtime_check
from fatimage import make_image, anlz
from test_link import QEMU, BOARD, MACHINE, dsp_idle_env
from test_audio import PP_DSP, L2_BASE, HALF, SHIFT
from panel_keys import TAPS, KEYS

W, H = 800, 480
RED, GREEN, ORANGE, BLUE, DARK, KEY = (0xe0, 0x2a, 0x2a), (0x3c, 0xc8, 0x50), (0xf0, 0x8a, 0x1e), (0x2f, 0x7f, 0xe0), (0x2a, 0x33, 0x40), (0x3a, 0x46, 0x58)
BEAT = 500                              # ms: the tracks are 120 BPM
A_MS, B_MS, B_END = 8000, 16000, 18000  # track 1's saved hot cues: A a cue, B a loop; C none
TAP = TAPS.get(BOARD, {})
LAMP_Y = 270                            # the hot cue pads' lamps
OFF_KEY = (700, 200)                    # nothing there
CTL_DSP, RING_DSP, RING = 0x11818F00, 0x11819000, 8192      # dsp/stems/shared.h DSPX_CTL, DSPX_RING; its words


def wav(seconds):
    pcm = b"\0\0\0\0" * 44100 * seconds
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(pcm)) + pcm


class Deck:
    def __init__(self, image, name, stick):
        self.name, self.out, self.fails, self.lines = name, "", [], []
        k = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); k.bind(("127.0.0.1", 0)); self.port = k.getsockname()[1]; k.close()
        self.keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.monpath = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"xdj-perform-{name}-{os.getpid()}.mon")
        self.log = f"build/test_perform_keys_{name}.qemu.log"
        self.dump = os.path.abspath(f"build/test_perform_keys_{name}_dump"); os.makedirs(self.dump, exist_ok=True)
        env = dict(os.environ, CDJ_PANEL_KEYSOCK=str(self.port), CDJ_TOUCH="1", CDJ_DSP_AUDIO="1", CDJ_HPI_DUMP=self.dump, CDJ_REPORT="1", **dsp_idle_env())
        self.p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", f"unix:{self.monpath},server,nowait",
                                   "-serial", "stdio", "-serial", "null", "-audio", "none",
                                   "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on", "-device", "usb-storage,id=stk,drive=usbstk,port=1"],
                                  stdout=subprocess.PIPE, stderr=open(self.log, "w"), stdin=subprocess.DEVNULL, env=env)
        os.set_blocking(self.p.stdout.fileno(), False)
        self.mon = socket.socket(socket.AF_UNIX)
        for _ in range(50):
            try: self.mon.connect(self.monpath); break
            except OSError: time.sleep(0.1)
        self.mon.setblocking(False)

    def close(self):
        self.p.kill(); self.p.wait()
        open(f"build/test_perform_keys_{self.name}.console", "w").write(self.out)
        try: os.unlink(self.monpath)
        except OSError: pass

    def check(self, name, ok, detail=""):
        self.lines.append(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: self.fails.append(name)

    def pump(self, secs):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            self.out += (self.p.stdout.read() or b"").decode(errors="replace"); time.sleep(0.02)

    def wait(self, pat, mark, secs=4):
        """The first match after `mark`, waiting for it."""
        end = time.monotonic() + secs
        while True:
            m = re.search(pat, self.out[mark:])
            if m or time.monotonic() > end: return m
            self.pump(0.05)

    def monitor(self, cmd):
        self.mon.send((cmd + "\n").encode())

    def touch(self, where, ms=150):
        x, y = TAP[where] if isinstance(where, str) else where
        self.keys.sendto(f"{x}:{y}:{ms}:tap".encode(), ("127.0.0.1", self.port))

    def tap(self, key, pat=None, secs=4):
        """A short tap; the match of `pat` it brings. The finger is up again on return."""
        mark = len(self.out)
        self.touch(key)
        self.wait(r"panel: touch up", mark)
        return self.wait(pat, mark, secs) if pat else None

    def press(self, name, pat=None, secs=4):
        mark = len(self.out)
        off, mask = KEYS[BOARD][name]
        self.keys.sendto(f"0x{off:02x}:0x{mask:02x}:150".encode(), ("127.0.0.1", self.port))
        self.pump(0.3)
        return self.wait(pat, mark, secs) if pat else None

    def play(self): return self.press("play", r"deck: play at (\d+) ms")
    def pause(self): return self.press("play", r"deck: pause at (\d+) ms")
    def cue(self):
        """Back to the cue (the track's start here), paused."""
        return self.press("cue")

    def shot(self):
        path = os.path.abspath(f"build/test_perform_keys_{self.name}.ppm")
        if os.path.exists(path): os.unlink(path)
        self.monitor(f"screendump {path}")
        for _ in range(100):
            if os.path.exists(path) and os.path.getsize(path) >= W * H * 3: break
            time.sleep(0.02)
        time.sleep(0.05)
        d = open(path, "rb").read()
        return d[len(d) - W * H * 3:]

    def colour(self, where, want, secs=2.0):
        """Whether the pixel at `where` is `want`, or is within `secs` (a frame or two; a flash)."""
        x, y = where
        end = time.monotonic() + secs
        while True:
            img = self.shot(); i = (y * W + x) * 3
            if all(abs(p - q) <= 20 for p, q in zip(img[i:i + 3], want)): return True
            if time.monotonic() > end: return False
            self.pump(0.07)

    def lamp(self, key, want): return self.colour((TAP[key][0], LAMP_Y), want)
    def face(self, key, want): return self.colour((TAP[key][0] - 26, TAP[key][1] + 10), want)
    def no_fault(self): self.check("no fault", "fatal" not in self.out and "BL-masked" not in open(self.log).read())


def ms(m, i=1): return int(m.group(i)) if m else -1
def close(a, b, tol): return a >= 0 and abs(a - b) <= tol


def keys(d):
    c = d.check
    c("the track loads, with its hot cues", bool(d.wait(r"deck: loaded 01 trk\.wav \([^)]*, 2 cues;", 0, 25)))

    # The screen, and the lists against it.
    c("PERFORM opens", bool(d.tap("perform", r"deck: perform on")))
    c("A is lit green (a cue), B orange (a loop), C dark", d.lamp("hot_a", GREEN) and d.lamp("hot_b", ORANGE) and d.lamp("hot_c", DARK))
    c("PERFORM again closes it", bool(d.tap("perform", r"deck: perform off")))
    c("its keys are gone with it", d.tap("hot_a", r"deck: hot cue", 0.5) is None)
    d.tap("perform", r"deck: perform on")
    c("BROWSE closes it", bool(d.tap((152, 31), r"deck: perform off[\s\S]*deck: browse all")))
    c("PERFORM closes the list", bool(d.tap("perform", r"deck: perform on")) and d.lamp("hot_a", GREEN))
    c("MENU closes it", bool(d.tap("menu", r"deck: perform off")))
    c("PERFORM closes the menu", bool(d.tap("perform", r"deck: perform on")) and d.lamp("hot_a", GREEN))

    # Hot cues.
    c("an empty pad does nothing", bool(d.tap("hot_c", r"deck: hot cue C is empty")) and d.pause() is None and d.pause() is not None)
    m = d.tap("hot_a", r"deck: hot cue A at (\d+) ms")
    c("A plays from its cue, from pause", close(ms(m), A_MS, 1))
    d.pump(1.0)
    m = d.pause()
    c("... and runs on", m is not None and A_MS + 800 < ms(m) < A_MS + 3500, f"paused at {ms(m)} ms")
    d.play()
    c("B, while playing, starts its loop", close(ms(d.tap("hot_b", r"deck: hot cue B at (\d+) ms")), B_MS, 1))
    d.pump(3.0)                          # over a 2 s loop: round it at least once
    m = d.pause()
    c("... and stays in it", B_MS <= ms(m) <= B_END, f"paused at {ms(m)} ms")

    # REC: A is at 8 s; record C at a place, B over with a beat loop.
    d.play(); d.tap("hot_a", r"deck: hot cue A at"); d.pump(1.0)
    c("REC comes on", bool(d.tap("hot_rec", r"deck: hot cue rec on")) and d.lamp("hot_a", RED) and d.face("hot_rec", RED))
    m = d.tap("hot_c", r"deck: hot cue C set at (\d+) ms")
    c_ms = ms(m)
    c("C records where the track is, on a beat", m is not None and A_MS < c_ms < A_MS + 6000 and c_ms % BEAT in (0, 1, BEAT - 1), f"{c_ms} ms")
    c("the recorded pad flashes", d.lamp("hot_c", DARK) and d.lamp("hot_c", RED))
    m = d.tap("loop_4", r"deck: beat loop 4 beats at (\d+) ms, (\d+) ms long")
    c("4 loops four beats", close(ms(m, 2), 4 * BEAT, 2) and d.face("loop_4", ORANGE), f"{ms(m, 2)} ms")
    loop = ms(m)
    m = d.tap("hot_a", r"deck: hot cue A set at (\d+) ms \(loop\)")
    c("A records the running loop, over its cue", close(ms(m), loop, 1))
    c("the lit 4 leaves the loop", bool(d.tap("loop_4", r"deck: beat loop off")) and d.face("loop_4", KEY))
    c("REC again goes off", bool(d.tap("hot_rec", r"deck: hot cue rec off")) and d.lamp("hot_a", ORANGE) and d.lamp("hot_c", GREEN))
    c("C plays what was recorded", close(ms(d.tap("hot_c", r"deck: hot cue C at (\d+) ms")), c_ms, 1))

    # CALL: the stick's own A and B again.
    d.tap("hot_rec", r"deck: hot cue rec on")
    c("CALL comes on, REC goes", bool(d.tap("hot_call", r"deck: hot cue call on")) and d.face("hot_call", BLUE) and d.face("hot_rec", KEY))
    c("the saved pads flash, C does not", d.lamp("hot_a", GREEN) and d.lamp("hot_a", DARK) and d.lamp("hot_c", DARK))
    c("CALL again goes off", bool(d.tap("hot_call", r"deck: hot cue call off")) and d.lamp("hot_a", ORANGE))
    d.tap("hot_call", r"deck: hot cue call on")
    c("A is called back", bool(d.tap("hot_a", r"deck: hot cue A called")))
    c("B, the last, ends CALL", bool(d.tap("hot_b", r"deck: hot cue B called[\s\S]*deck: hot cue call off")) and d.lamp("hot_a", GREEN) and d.lamp("hot_b", ORANGE))
    c("A plays the stick's cue again", close(ms(d.tap("hot_a", r"deck: hot cue A at (\d+) ms")), A_MS, 1))
    d.tap("hot_rec", r"deck: hot cue rec on")
    d.tap("perform", r"deck: perform off"); d.tap("perform", r"deck: perform on")
    c("closing PERFORM ends REC", bool(d.tap("hot_a", r"deck: hot cue A at")))

    # BEAT LOOP's sizes, each taking over from the last.
    for key, label, beats in (("1/2", "1/2 beat", .5), ("1", "1 beats", 1), ("2", "2 beats", 2), ("8", "8 beats", 8), ("16", "16 beats", 16)):
        m = d.tap(f"loop_{key}", rf"deck: beat loop {label} at (\d+) ms, (\d+) ms long")
        c(f"BEAT LOOP {key} is {beats} beats long, its key lit", close(ms(m, 2), beats * BEAT, 2) and d.face(f"loop_{key}", ORANGE), f"{ms(m, 2)} ms")
    d.tap("loop_16", r"deck: beat loop off")

    # REV.
    m = d.tap("rev_key", r"deck: reverse on at (\d+) ms")
    t0 = time.monotonic()
    c("REV plays backwards, lit", m is not None and d.face("rev_key", BLUE))
    d.pump(max(0, 2.0 - (time.monotonic() - t0)))
    n = d.tap("rev_key", r"deck: reverse off at (\d+) ms")
    c("... for as long as it is on", m is not None and n is not None and 0 < ms(m) - ms(n) < 4500 and d.face("rev_key", KEY), f"{ms(m)} -> {ms(n)} ms")
    realtime_check(c, "... 1.2 s and more in 2 s", False, m is not None and n is not None and ms(m) - ms(n) > 1200, f"{ms(m)} -> {ms(n)} ms")
    d.pump(1.0); k = d.pause()
    c("and forwards again", n is not None and ms(k) > ms(n), f"{ms(n)} -> {ms(k)} ms")
    realtime_check(c, "... 0.5 s and more in 1 s", False, n is not None and ms(k) > ms(n) + 500, f"{ms(n)} -> {ms(k)} ms")
    d.play(); d.cue(); d.play(); d.pump(0.5)
    d.tap("rev_key", r"deck: reverse on"); d.pump(3.0)
    c("backwards into the track's start, it stops there", ms(d.tap("rev_key", r"deck: reverse off at (\d+) ms")) == 0)
    played = d.play() is not None; d.pump(1.0); k = ms(d.pause())
    c("... and plays on from there", played and k > 0, f"{k} ms")
    realtime_check(c, "... 0.7 s and more in 1 s", False, played and k > 700, f"{k} ms")

    # QUANTIZE.
    c("QUANTIZE is lit, and goes off", d.face("quantize_key", RED) and bool(d.tap("quantize_key", r"deck: quantize off")) and d.face("quantize_key", KEY))
    d.play(); d.tap("hot_rec", r"deck: hot cue rec on")
    off = []
    for _ in range(3):
        m = d.tap("hot_c", r"deck: hot cue C set at (\d+) ms"); off.append(ms(m) % BEAT); d.pump(0.17)
    c("cues then fall off the beat", any(5 < o < BEAT - 5 for o in off), f"{off} ms past it")
    c("and on again", bool(d.tap("quantize_key", r"deck: quantize on")) and ms(d.tap("hot_c", r"deck: hot cue C set at (\d+) ms")) % BEAT in (0, 1, BEAT - 1))
    d.no_fault()


def numbered(seconds):
    """Noise that says where it is: the frame's number, in both channels."""
    pcm = b"".join(struct.pack("<HH", i & 0xFFFF, (i >> 16) * 1021 + 4096) for i in range(44100 * seconds))
    head = wav(0)
    return head[:4] + struct.pack("<I", 36 + len(pcm)) + head[8:40] + struct.pack("<I", len(pcm)) + pcm


def back(turns):
    """REV after a jump, out of what was decoded: heard, frame by frame, as the DAC gets it."""
    def go(d):
        c = d.check
        c("the track loads", bool(d.wait(r"deck: loaded 01 trk", 0, 25)))
        if d.name == "back_flac":                 # a far jump in a FLAC waits for its index (read on after the load): not REV's time
            c("the FLAC is indexed", bool(d.wait(r"indexed \d+ FLAC frames", 0, 25)))
        d.tap("perform", r"deck: perform on")
        d.tap("hot_a", r"deck: hot cue A at 48000 ms")
        m = d.tap("rev_key", r"deck: reverse on at (\d+) ms"); t0 = time.monotonic()
        for _ in range(turns):                    # forwards and back again: the window kept both ways
            # Back, then forwards: at any speed. How far, by the host's clock
            # (2.5 s, 1.5 s of it): strict off CI, skipped on a slow runner.
            d.pump(2.5); n = d.tap("rev_key", r"deck: reverse off at (\d+) ms")
            c("it runs back from where it jumped to", n is not None and ms(m) - ms(n) > 0, f"{ms(m)} -> {ms(n)} ms")
            realtime_check(c, "... past it, 2 s and more", False, n is not None and ms(m) - ms(n) > 2000, f"{ms(m)} -> {ms(n)} ms")
            d.pump(1.5); m = d.tap("rev_key", r"deck: reverse on at (\d+) ms"); t0 = time.monotonic()
            c("forwards again", m is not None and ms(m) > ms(n), f"{ms(n)} -> {ms(m)} ms")
            realtime_check(c, "... by 1 s and more", False, m is not None and ms(m) > ms(n) + 1000, f"{ms(n)} -> {ms(m)} ms")
        # On until the deck says it is half a second before the jump (it reports
        # every 5 s): a slow one takes longer, one standing still at the start
        # of what was decoded never gets there.
        mark, past = len(d.out), min(ms(m), 48000) - 500
        d.pump(3.0)
        def reported(): return [float(x) * 1000 for x in re.findall(r"deck: 01 trk\.\w+\s+([\d.]+)/", d.out[mark:])]
        while time.monotonic() - t0 < 30 and not any(x < past for x in reported()): d.pump(0.1)
        ran = time.monotonic() - t0
        c("it goes on backwards, past where it jumped to", any(x < past for x in reported()), f"{ms(m)} -> {reported()} ms in {ran:.0f} s")
        d.monitor("quit"); d.p.wait(timeout=20); d.pump(0.1)
        l2 = open(os.path.join(d.dump, "l2.bin"), "rb").read()
        w = struct.unpack_from(f"<{4 * HALF}I", l2, PP_DSP - L2_BASE)
        # What the DSP made last, in the ring the DAC's buffer is filled from:
        # the track's frames, backwards, at any speed. (The DAC is clocked
        # always: on a starved runner that ring runs dry, and the DAC's buffer
        # is silence.)
        wr, rd = struct.unpack_from("<2I", l2, CTL_DSP + 4 - L2_BASE)
        ring = struct.unpack_from(f"<{RING}I", l2, RING_DSP - L2_BASE)
        rw = [ring[(wr - 4 * HALF + k) % RING] >> SHIFT & 0xFFFF for k in range(4 * HALF)]
        made = [rw[2 * k] + ((rw[2 * k + 1] - 4096) // 1021 << 16) for k in range(2 * HALF)]
        c("the DSP makes the track's own frames, backwards, none missing", all(made[k] == made[0] - k for k in range(2 * HALF)),
          f"{made[0]}..{made[-1]}, {(wr - rd) % RING // 2} frames waiting for the DAC")
        at = []
        for half in (0, 1):
            hw = [v >> SHIFT & 0xFFFF for v in w[2 * HALF * half:2 * HALF * (half + 1)]]
            num = [hw[2 * k] + ((hw[2 * k + 1] - 4096) // 1021 << 16) for k in range(HALF)]
            new = next((k for k in range(HALF) if num[k] != num[0] - k), HALF)
            # (stopped as the DSP refills this half, what is left of it is the one before last)
            at.append(num[0] if all(num[k] == num[0] - k + 2 * HALF for k in range(new, HALF)) else None)
        realtime_check(c, "and the DAC gets them, in both halves of its buffer", False, None not in at, f"halves from {at}")
        # At any speed: back from where REV began, and no further than real
        # time allows.  Where exactly is in host time (deck_time.py): strict
        # off CI, skipped on a runner, where the deck falls behind.
        want, pos = ms(m) - ran * 1000, made[-1] / 44.1
        c("backwards from where REV began, no faster than real time", want - 700 < pos < ms(m), f"{pos:.0f} ms, between {want:.0f} and {ms(m)}")
        realtime_check(c, "from where it should be by then", False, abs(pos - want) < 700, f"{pos:.0f} ms, {want:.0f} expected")
        d.no_fault()
    return go


def slip(d):
    c = d.check
    FROM, BACK = r"deck: slip, the background goes on from (\d+) ms", r"deck: slip release to (\d+) ms"
    c("the track loads", bool(d.wait(r"deck: loaded 01 trk\.wav", 0, 25)))
    d.tap("perform", r"deck: perform on")
    c("SLIP comes on", bool(d.tap("slip", r"deck: slip on")))
    d.play(); d.pump(1.0)

    def held(key, hold_ms, what, lo, hi, move=None, look=None):
        """Hold `key`; the background's run from the press to the return, which must lie in lo..hi ms."""
        mark = len(d.out)
        d.touch(key, hold_ms)
        a = d.wait(FROM, mark)
        lit = look() if look else True
        if move:
            d.pump(0.3); d.touch(move, 500)
        b = d.wait(BACK, mark, 8)
        run = ms(b) - ms(a) if a and b else -1
        c(what, lo <= run <= hi and lit, f"the background ran {run} ms")
        d.wait(r"panel: touch up", mark)
        return mark

    # Hot cue: 4 beats at most, or until the finger lifts.
    mark = held("hot_a", 800, "a slip hot cue returns on release", 300, 1700)
    c("... having played the cue", f"deck: hot cue A at {A_MS} ms (slip)" in d.out[mark:])
    held("hot_a", 4000, "held, it returns after 4 beats", 4 * BEAT, 4 * BEAT + 300)
    d.pump(0.5)
    c("the release after that does nothing more", len(re.findall(BACK, d.out)) == 2, f"{len(re.findall(BACK, d.out))} returns")
    held("hot_b", 900, "a slip hot cue's loop ends with it", 300, 1800)
    m = d.pause(); n = d.play()
    c("playing on from the background", m is not None and n is not None)
    held("hot_a", 3000, "a finger that slides off the key still releases it", 300, 1900, move=OFF_KEY)

    # Beat loop: while held; RELOOP plays it again.
    mark = held("loop_2", 2500, "a slip beat loop holds, and returns on release", 2000, 3800, look=lambda: d.face("loop_2", ORANGE))
    at = d.wait(r"deck: beat loop 2 beats at (\d+) ms", mark)
    m = d.press("reloop", r"deck: reloop at (\d+) ms")
    c("RELOOP plays that loop again", at is not None and close(ms(m), ms(at), 1) and d.face("loop_2", ORANGE))
    c("... and leaves it for the background", bool(d.press("reloop", BACK)))

    # REV: 8 beats, or a second touch.
    mark = len(d.out)
    d.tap("rev_key", r"deck: reverse on at \d+ ms \(slip\)")
    a, b = d.wait(FROM, mark), d.wait(BACK, mark, 8)
    c("slip REV returns after 8 beats", a is not None and b is not None and 8 * BEAT <= ms(b) - ms(a) <= 8 * BEAT + 300, f"the background ran {ms(b) - ms(a)} ms")
    c("its key goes out", d.face("rev_key", KEY))
    mark = len(d.out)
    d.tap("rev_key", r"deck: reverse on"); d.pump(0.6); d.tap("rev_key", BACK)
    a, b = d.wait(FROM, mark), d.wait(BACK, mark)
    c("a second touch returns before", a is not None and b is not None and 0 < ms(b) - ms(a) < 3000, f"the background ran {ms(b) - ms(a)} ms")
    realtime_check(c, "... the background ran 0.5 s and more", False, a is not None and b is not None and ms(b) - ms(a) > 500, f"{ms(b) - ms(a)} ms")

    # One over another: the first ends, the background runs on under both.
    d.pump(0.5)
    mark = len(d.out)
    d.tap("rev_key", r"deck: reverse on")
    d.touch("hot_a", 700)
    b = d.wait(BACK, mark)
    runs = re.findall(FROM, d.out[mark:])
    c("a hot cue during slip REV ends it", b is not None and len(runs) == 2 and int(runs[1]) > int(runs[0]) and d.face("rev_key", KEY), f"the background at {runs}, back at {ms(b)} ms")
    d.pump(1.0); m = d.pause(); d.play()
    c("... and the deck runs forwards after", ms(m) > ms(b), f"{ms(b)} -> {ms(m)} ms")
    realtime_check(c, "... 0.5 s and more in 1 s", False, ms(m) > ms(b) + 500, f"{ms(b)} -> {ms(m)} ms")
    d.press("reloop", r"deck: reloop")
    mark = len(d.out)
    d.tap("rev_key", r"deck: reverse on"); d.pump(0.5); b = d.tap("rev_key", BACK)
    d.pump(1.5); m = d.pause(); d.play()
    c("REV in a loop: past the loop on return", b is not None and ms(m) > ms(b), f"{ms(b)} -> {ms(m)} ms")
    realtime_check(c, "... 0.8 s and more in 1.5 s", False, b is not None and ms(m) > ms(b) + 800, f"{ms(b)} -> {ms(m)} ms")

    # After a jump, the background is where the jump went; PAUSE ends what is over it.
    mark = len(d.out)
    d.tap((102 + 519 // 2, 427), r"deck: needle seek")
    at = ms(d.wait(r"deck: needle seek to (\d+) ms", mark))
    held("hot_a", 700, "after a needle jump", 200, 1700)
    c("... the background went on from there", close(ms(d.wait(FROM, mark)), at, 2500) and at > 20000, f"jumped to {at}, from {ms(d.wait(FROM, mark))} ms")
    n = len(re.findall(BACK, d.out))
    d.touch("hot_a", 1500); d.pump(0.4); d.pause(); d.pump(1.6)
    c("PAUSE during a slip hot cue stays paused, no return", len(re.findall(BACK, d.out)) == n)
    d.tap((102 + 519 * 59 // 60, 427), r"deck: needle seek")
    d.play(); mark = len(d.out)
    d.tap("rev_key", r"deck: reverse on")
    b = d.wait(BACK, mark, 3)
    c("the background at the track's end ends REV", b is not None and ms(b) > 59000, f"back at {ms(b)} ms")
    d.tap((102 + 519 // 2, 427), r"deck: needle seek")
    c("SLIP goes off", bool(d.tap("slip", r"deck: slip off")))

    # A load: SLIP, REV, REC and the last track's loop go; a key held over it stays quiet.
    d.play(); d.tap("slip", r"deck: slip on"); d.tap("hot_rec", r"deck: hot cue rec on")
    def load(track):
        mark = len(d.out)
        d.tap((152, 31), r"deck: browse all")
        d.tap((400, 102 + 28 * track + 14), rf"deck: browse load {track + 1}")
        return d.wait(rf"deck: loaded 0{track + 1} trk\.wav", mark, 8)
    c("a track without a grid loads", load(1) is not None)
    d.tap("perform", r"deck: perform on")
    c("its pads are dark, QUANTIZE grey", d.lamp("hot_a", DARK) and d.lamp("hot_b", DARK) and d.face("quantize_key", DARK))
    c("REC is off: an empty pad stays empty", bool(d.tap("hot_a", r"deck: hot cue A is empty")))
    c("nothing to CALL", bool(d.tap("hot_call", r"deck: hot cue call off \(none saved\)")))
    d.play(); d.pump(0.5)
    mark = len(d.out)
    m = d.tap("loop_4", r"deck: beat loop 4 beats at \d+ ms, (\d+) ms long")
    c("BEAT LOOP takes 130 BPM without a grid", close(ms(m), 4 * 60000 / 130, 3), f"{ms(m)} ms for 4 beats")
    c("SLIP is off after the load", d.wait(FROM, mark, 0.3) is None)
    d.tap("loop_4", r"deck: beat loop off")
    d.tap("rev_key", r"deck: reverse on")
    load(0); m = d.play(); d.pump(1.0); n = d.pause()
    c("a load ends REV", m is not None and ms(n) > ms(m), f"{ms(m)} -> {ms(n)} ms")
    realtime_check(c, "... forwards 0.5 s and more in 1 s", False, m is not None and ms(n) > ms(m) + 500, f"{ms(m)} -> {ms(n)} ms")
    c("the last track's loop is not RELOOPed", d.press("reloop", r"deck: reloop", 0.6) is None)

    # The stick pulled with a slip hot cue held.
    d.tap("perform", r"deck: perform on"); d.tap("slip", r"deck: slip on"); d.play()
    n = len(re.findall(BACK, d.out))
    mark = len(d.out)
    d.touch("hot_a", 3500); d.wait(FROM, mark); d.monitor("device_del stk")
    c("an eject while a pad is held", bool(d.wait(r"deck: ejected", mark, 8)))
    d.wait(r"panel: touch up", mark, 5)
    c("... leaves nothing to return to", len(re.findall(BACK, d.out)) <= n + 1 and d.out[mark:].rfind("slip release") < d.out[mark:].rfind("deck: ejected"))
    d.no_fault()


def main(image):
    if BOARD != "xdj700":
        print(f"ok   the XDJ-700's PERFORM keys: not on this board ({BOARD})\n\nall passed"); return 0
    os.makedirs("build", exist_ok=True)
    stick = "build/test_perform_keys_stick.img"
    make_image(stick, {"/Contents/01 trk.wav": wav(60), "/Contents/02 trk.wav": wav(20),
                       "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz("/Contents/01 trk.wav", 60000 / BEAT, beats=120, cues=[(1, A_MS, None), (2, B_MS, B_END)]),
                       "/PIONEER/USBANLZ/P001/00000002/ANLZ0000.DAT": anlz("/Contents/02 trk.wav", 120.0, beats=0)})
    plain = numbered(60)
    files = {"wav": plain}
    if shutil.which("flac"):
        open("build/test_perform_keys.wav", "wb").write(plain)
        subprocess.run(["flac", "--silent", "--force", "-o", "build/test_perform_keys.flac", "build/test_perform_keys.wav"], check=True)
        files["flac"] = open("build/test_perform_keys.flac", "rb").read()
    else: print("     no `flac` encoder: REV's sound from a WAV only")
    ran, decks = [], [("keys", stick, keys), ("slip", stick, slip)]
    for ext, data in files.items():
        name = f"/Contents/01 trk.{ext}"
        make_image(f"build/test_perform_keys_{ext}.img", {name: data, "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(name, 120.0, beats=120, cues=[(1, 48000, None)])})
        decks.append(("back_" + ext, f"build/test_perform_keys_{ext}.img", back(1 if ext == "wav" else 0)))
    def go(d, f):
        try: f(d)
        except Exception as e: d.check(f"{d.name}: the test ran through", False, repr(e))
        finally: d.close()
    for pair in (decks[2:], decks[:2]):         # two at a time: the emulator must keep real time
        pair = [(Deck(image, name, st), f) for name, st, f in pair]
        threads = [threading.Thread(target=go, args=a) for a in pair]
        for t in threads: t.start()
        for t in threads: t.join()
        ran += pair
    for d, _ in sorted(ran, key=lambda r: r[0].name.startswith("back")): print(f"--- {d.name}\n" + "\n".join(d.lines))
    fails = sum((d.fails for d, _ in ran), [])
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "build-xdj700/main.bin"))
