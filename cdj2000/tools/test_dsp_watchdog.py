#!/usr/bin/env python3
"""main/dsp_c6747.cpp's watchdog: the DSP stops, the deck plays on.

cdj-nxs2-qemu's CDJ_C6747_STALL_MS freezes the emulated C6747 (its core, EDMA
and McASP) once the virtual clock passes that many ms, as when the DSP
program has crashed (issue #6 on the XDJ-700).  With the deck playing, the
halves count at ctl+12 stops; within a second the console must say
"dsp: stalled ... playing without it", then "deck: the DSP stopped: track N
again, decoded here", and the track must go on moving at 5 s every 5 s.

STALL_MS (default 30000) is from the emulator's start; it must fall after
PLAY, which the test checks.

  BOARD=xdj700 python3 tools/test_dsp_watchdog.py build-xdj700/main.bin
"""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_longplay import Deck, IMAGE


def main(image):
    stall_ms = int(os.environ.get("STALL_MS", "30000"))
    d = Deck(image, "test_dsp_watchdog", {"CDJ_C6747_STALL_MS": str(stall_ms)})
    try:
        if d.load_and_play():
            played = len(d.out)
            early = "dsp: stalled" in d.out
            d.check("PLAY came before the stall", not early,
                    "boot and load took longer than STALL_MS: raise it" if early else "")
            m = d.wait_for(r"dsp: stalled at (\d+) halves[^\n]*playing without it", stall_ms / 1000 + 30)
            d.check("the watchdog sees the DSP stop and plays without it", m is not None and m.start() > played)
            if m:
                before = d.reports(played)
                d.check("the DSP was playing until then", len(before) >= 1 and before[-1][1] > 0, str(before[-2:]))
                again = d.wait_for(r"deck: the DSP stopped: track (\d+) again, decoded here", 5)
                d.check("the deck opens the track again, decoded on the main board", again is not None and again.start() > m.start(),
                        again.group(0) if again else "")
                after = len(d.out)
                d.pump(16)
                r = d.reports(after)
                d.steady(r, "after the stall")
                d.check("the position goes on from where the DSP stopped", bool(before) and bool(r) and r[0][1] >= before[-1][1],
                        f"last before {before[-1:]}, first after {r[:1]}")
                d.check("and the watchdog fires once", len(re.findall(r"dsp: stalled", d.out)) == 1)
        log = open(d.log).read()
        d.check("the emulator froze the DSP (CDJ_C6747_STALL_MS)", "c6747: stalled at" in log)
        d.check("no fault on either processor", "BL-masked" not in log and "core stopped" not in log and "fatal" not in d.out)
    finally:
        rc = d.finish()
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
