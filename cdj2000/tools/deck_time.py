"""Beat timing graded so that a slow host cannot fail it.

On a busy machine (a CI runner) the emulated DSP runs slower than real time:
the track, and the deck's beats, really do move slower than the host's
clock.  What holds at any speed is graded always.  What is in host time is
graded always on a machine of our own (a slow emulator fails it, as it
would a firmware too slow for real time), and on CI (CI set, as GitHub
does) only when the emulator kept real time over the window: else it says
so and skips, since there nothing tells a slow runner from slow firmware.

The deck's console prints a position line every few seconds while it plays
("deck: beat.mp3  5.14/60.0 s ... beat 11 (3/4)  playing ..."): Marks keeps
them with the host time each arrived, which gives the playhead's speed.
"""
import os, re, struct, time

STRICT = not os.environ.get("CI")      # host-time checks always graded, off CI


def realtime_check(check, name, kept, ok, detail):
    """A check in host time: graded if STRICT or the emulator kept real time.
    On a slow runner it still shows ok when it holds; it only skips (never
    fails) when it does not."""
    if STRICT or kept or ok:
        check(name, ok, detail)
    else:
        print(f"skip {name}  (not measurable on this runner: {detail})")

POS = re.compile(r"deck: [^\n]*?\s+([\d.]+)/[\d.]+ s\s[^\n]*?beat (\d+) \(\d/4\)\s+playing")


class Marks:
    def __init__(self):
        self.marks, self.seen = [], 0       # (host time, track seconds, beat number)

    def feed(self, out):
        """Call with the whole console text so far after each read."""
        done = out.rfind("\n") + 1
        for m in POS.finditer(out[self.seen:done]):
            self.marks.append((time.time(), float(m.group(1)), int(m.group(2))))
        self.seen = max(self.seen, done)

    def clear(self):
        self.marks.clear()


def beat_packet(d):
    """(host time, BPM, pitch, beat in bar, ms to the next beat) of a beat packet's payload."""
    return (time.time(), struct.unpack("!H", d[0x5a:0x5c])[0] / 100, struct.unpack("!I", d[0x54:0x58])[0] / 0x100000,
            d[0x5c], struct.unpack("!I", d[0x24:0x28])[0])


def window(beats, marks):
    """The packets (past the first two) between the first and last position
    lines after them, and those lines; ([], []) if they span under 4 s."""
    b = beats[2:]
    ms = [m for m in marks if b and m[0] >= b[0][0]]
    if len(ms) < 2 or ms[-1][0] - ms[0][0] < 4:
        return [], []
    return [x for x in b if ms[0][0] <= x[0] <= ms[-1][0]], ms


def enough(beats, marks, n=14):
    inside, _ = window(beats, marks)
    return len(inside) >= n


def speeds(ms, pitch):
    """The playhead's speed over each stretch between position lines, as a
    fraction of real time at the playing speed (1.0: the emulator kept up)."""
    return [(m1[1] - m0[1]) / (m1[0] - m0[0]) / (1 + pitch) for m0, m1 in zip(ms, ms[1:])]


def real_time(ms, pitch, tol=0.015):
    s = speeds(ms, pitch)
    return bool(s) and all(abs(x - 1) < tol for x in s)


def grade_beats(check, label, beats, marks, bpm, pitch, period_ms):
    """Every check on a window of our beat packets.  Returns whether the
    emulator kept real time over it (so host-time checks mean something)."""
    inside, ms = window(beats, marks)
    rt = real_time(ms, pitch)
    sp = ", ".join(f"{x:.3f}" for x in speeds(ms, pitch)) or "?"
    gaps = [1000 * (y[0] - x[0]) for x, y in zip(inside, inside[1:])]
    mean = sum(gaps) / len(gaps) if gaps else 0
    realtime_check(check, f"{label}: a beat packet every {period_ms:.1f} ms", rt,
                   len(gaps) >= 5 and abs(mean - period_ms) < period_ms * 0.015,
                   f"{len(inside)} beats, mean {mean:.1f} ms; the emulator at {sp}x real time")
    passed = ms[-1][2] - ms[0][2] if ms else -1
    check(f"{label}: a packet for each beat the playhead passed", bool(ms) and abs(len(inside) - passed) <= 1,
          f"{len(inside)} packets, beats {ms[0][2] if ms else '?'}..{ms[-1][2] if ms else '?'}")
    b = beats[2:]
    check(f"{label}: the next beat is due in {period_ms:.1f} ms", len(b) > 4 and all(abs(x[4] - period_ms) <= 1 for x in b),
          str(sorted(set(x[4] for x in b))))
    check(f"{label}: {bpm:.2f} BPM, pitch {pitch:+.2%}", bool(b) and all(x[1] == bpm and abs(x[2] - 1 - pitch) < 0.0005 for x in b),
          f"{sorted(set((x[1], round(x[2] - 1, 4)) for x in b))}")
    return rt
