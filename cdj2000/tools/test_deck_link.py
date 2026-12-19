#!/usr/bin/env python3
"""The deck engine on Pro DJ Link, end to end on the emulated CDJ-2000: a
stick with a 120 BPM track (an MP3, if ffmpeg is here to make one, else a
WAV), PLAY, and the deck's beat packets caught on its private segment: one
per beat, 500 ms apart, 120.00 BPM, the beat's place in the bar counting
1-4, and the status saying it plays.  Then the tempo slider +1.25 %: the
beats close up to 493.8 ms and the pitch field says +1.25 %.

The beat timing is graded so that a slow host cannot fail it: the emulated
DSP can run slower than real time on a busy machine (a CI runner), and then
the track, and its beats, really do move slower than the clock.  Exact
whatever the speed: a packet for each beat the playhead passed (from the
console's position lines), each saying when the next beats are due (to
the ms, at the tempo the deck plays), the bar count, BPM and pitch.  The
interval between packets, in host time, is graded (to 1.5 %) only when the
emulator kept real time over the window; otherwise it says so and skips.
"""
import os, re, select, shutil, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, Segment, OUR_MAC, MAGIC, MACHINE, IMAGE, dsp_idle_env


def track():
    if shutil.which("ffmpeg"):
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=440:duration=60:sample_rate=44100",
                        "-ac", "2", "-b:a", "192k", "build/deck_link.mp3"], check=True)
        return "/Contents/beat.mp3", open("build/deck_link.mp3", "rb").read()
    pcm = b"\0\0\0\0" * 44100 * 60
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return "/Contents/beat.wav", (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt
                                  + b"data" + struct.pack("<I", len(pcm)) + pcm)


def main(image):
    os.makedirs("build", exist_ok=True)
    path, data = track()
    stick = "build/test_deck_link_stick.img"
    make_image(stick, {path: data, "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(path, 120.0, beats=200)})
    seg = Segment()
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    env = dict(os.environ, CDJ_DSP_AUDIO="1", CDJ_PANEL_KEYSOCK=str(kport), **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", "none",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-netdev", f"socket,id=djlink,mcast={seg.group}:{seg.port},localaddr=127.0.0.1",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_deck_link.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out, beats = "", []          # (time, bpm, pitch, beat in bar, ms to the next beat)
    marks, seen = [], 0          # the console's position lines: (time, track seconds, beat number)

    def pump(secs):
        nonlocal out, seen
        end = time.time() + secs
        while time.time() < end:
            r, _, _ = select.select([p.stdout, seg.rx], [], [], 0.01)
            if p.stdout in r:
                out += (p.stdout.read() or b"").decode(errors="replace")
                done = out.rfind("\n") + 1
                for m in re.finditer(r"deck: beat\.(?:mp3|wav)\s+([\d.]+)/[\d.]+ s\s.*?beat (\d+) \(\d/4\)\s+playing", out[seen:done]):
                    marks.append((time.time(), float(m.group(1)), int(m.group(2))))
                seen = max(seen, done)
            while True:
                try:
                    f = seg.rx.recv(2048)
                except BlockingIOError:
                    break
                if f[6:12] != OUR_MAC or f[12:14] != b"\x08\x00" or f[23] != 17:
                    continue
                u = f[14 + (f[14] & 15) * 4:]
                d = u[8:struct.unpack("!H", u[4:6])[0]]
                if struct.unpack("!H", u[2:4])[0] == 50001 and d[:10] == MAGIC and d[0x0a] == 0x28 and len(d) >= 0x60:
                    beats.append((time.time(), struct.unpack("!H", d[0x5a:0x5c])[0] / 100,
                                  struct.unpack("!I", d[0x54:0x58])[0] / 0x100000, d[0x5c],
                                  struct.unpack("!I", d[0x24:0x28])[0]))

    def collect(secs=120):
        """Until 14 beat packets fall between position lines 4 s or more
        apart (on a slow host the deck plays slower, so this takes longer)."""
        end = time.time() + secs
        while time.time() < end:
            pump(0.2)
            ms = [m for m in marks if beats and m[0] >= beats[2:][0][0]] if len(beats) > 2 else []
            if len(ms) >= 2 and ms[-1][0] - ms[0][0] >= 4 and sum(ms[0][0] <= x[0] <= ms[-1][0] for x in beats[2:]) >= 14:
                return

    def wait_for(pattern, secs):
        end = time.time() + secs
        while time.time() < end:
            if re.search(pattern, out): return True
            pump(0.1)
        return False

    def key(msg):
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(msg.encode(), ("127.0.0.1", kport))

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)

    def grade(label, bpm, pitch, period_ms):
        b = beats[2:]                                   # past the start
        # The playhead's speed, track seconds per host second, from the
        # first and last position lines in the window (5 s apart or more).
        # The interval, in host ms, is only the deck's when the emulator
        # kept real time: the playhead moved at the playing speed (to 1.5 %)
        # over every stretch between position lines in the window.
        ms = [m for m in marks if b and m[0] >= b[0][0]]
        ok_marks = len(ms) >= 2 and ms[-1][0] - ms[0][0] >= 4
        inside = [x for x in b if ok_marks and ms[0][0] <= x[0] <= ms[-1][0]]
        rates = [(m1[1] - m0[1]) / (m1[0] - m0[0]) / (1 + pitch) for m0, m1 in zip(ms, ms[1:])]
        gaps = [1000 * (y[0] - x[0]) for x, y in zip(inside, inside[1:])]
        mean = sum(gaps) / len(gaps) if gaps else 0
        speeds = ", ".join(f"{x:.3f}" for x in rates)
        if ok_marks and all(abs(x - 1) < 0.015 for x in rates):
            check(f"{label}: a beat packet every {period_ms:.1f} ms", len(gaps) >= 5 and abs(mean - period_ms) < period_ms * 0.015,
                  f"{len(inside)} beats, mean {mean:.1f} ms; the emulator at {speeds}x real time")
        else:
            print(f"skip {label}: a beat packet every {period_ms:.1f} ms  (not measurable here: the emulator ran at {speeds or '?'}x real time)")
        passed = ms[-1][2] - ms[0][2] if ok_marks else -1
        check(f"{label}: a packet for each beat the playhead passed", ok_marks and abs(len(inside) - passed) <= 1,
              f"{len(inside)} packets, beats {ms[0][2] if ok_marks else '?'}..{ms[-1][2] if ok_marks else '?'}")
        check(f"{label}: the next beat is due in {period_ms:.1f} ms", len(b) > 4 and all(abs(x[4] - period_ms) <= 1 for x in b),
              str(sorted(set(x[4] for x in b))))
        check(f"{label}: {bpm:.2f} BPM, pitch {pitch:+.2%}", all(x[1] == bpm and abs(x[2] - 1 - pitch) < 0.0002 for x in b),
              f"{sorted(set((x[1], round(x[2] - 1, 4)) for x in b))}")
        seq = [x[3] for x in b]
        check(f"{label}: the bar position counts 1 2 3 4", len(seq) > 4 and all(y == x % 4 + 1 for x, y in zip(seq, seq[1:])), str(seq[:12]))

    try:
        check("the track loads", wait_for(r"deck: loaded beat\.(mp3|wav)", 25), path)
        wait_for(r"I \(link\) on the network", 10)
        key("0x10:0x01:200")
        check("PLAY plays", wait_for(r"deck: play at 0 ms", 5))
        pump(9)                                         # past the start, while the emulator speeds up
        beats.clear(); marks.clear()
        collect()
        grade("at +0 %", 120.0, 0.0, 500.0)
        key("0x04:0x90:0:lvl")
        wait_for(r"panel: tempo", 3)
        pump(1)
        beats.clear(); marks.clear()
        collect()
        grade("at +1.25 %", 120.0, 0.0125, 500.0 / 1.0125)
        check("no fault", "fatal" not in out and "BL-masked" not in open("build/test_deck_link.qemu.log").read())
    finally:
        p.kill(); p.wait()
    print("\n--- console\n" + "\n".join(l for l in out.splitlines() if not l.startswith("panel:")))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
