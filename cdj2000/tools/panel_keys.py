"""The emulator's panel key socket, by control name, per board: the report
bits main/hid_map_<board>.h reads, or (on the XDJ-1000MK2, whose BEAT SYNC,
SLIP and MENU are on the touch screen) a tap where common/xdj_skin.h puts the
key.  The emulator's key socket takes "byte:mask:ms" for a key held `ms`,
and "x:y:ms:tap" for a touch (with CDJ_TOUCH=1).

  from panel_keys import key_msg, has_key
  send(key_msg("sync"))          # None if this board has no such control
"""
import os

BOARD = os.environ.get("BOARD", "cdj2000")

KEYS = {
    "cdj2000": {
        "play": (0x10, 0x01), "cue": (0x10, 0x02), "reloop": (0x10, 0x04),
        "load": (0x11, 0x01), "beatloop": (0x11, 0x02), "sync": (0x11, 0x04), "slip": (0x11, 0x08),
        "jump-": (0x11, 0x10), "jump+": (0x11, 0x20), "loophalf": (0x11, 0x40), "loopx2": (0x11, 0x80),
        "master": (0x12, 0x01), "range": (0x12, 0x80), "mt": (0x13, 0x40),
        "menu": (0x14, 0x08), "back": (0x14, 0x10),
    },
    "xdj1000mk2": {
        "play": (0x10, 0x01), "cue": (0x10, 0x02), "reloop": (0x10, 0x04), "rev": (0x10, 0x80),
        "load": (0x11, 0x01),
        "back": (0x13, 0x04), "range": (0x14, 0x02), "mt": (0x14, 0x04),   # analog ladders: hold > 100 ms
    },
    # XDJ-700: same SH7724 panel bus as the MK2; reuse its map until the
    # real controls are mapped (the firmware reuses the MK2 HID map too).
    "xdj700": {
        "play": (0x10, 0x01), "cue": (0x10, 0x02), "reloop": (0x10, 0x04), "rev": (0x10, 0x80),
        "load": (0x11, 0x01),
        "back": (0x13, 0x04), "range": (0x14, 0x02), "mt": (0x14, 0x04),
    },
}
# The XDJ's touch-screen keys: the middle of each rect in common/xdj_skin.h.
TAPS = {
    "xdj1000mk2": {"sync": (683, 360), "master": (760, 360), "slip": (37, 444), "menu": (581, 31)},
    "xdj700":     {"sync": (683, 360), "master": (760, 360), "slip": (37, 444), "menu": (581, 31)},
}
# The XDJ-700's PERFORM screen, for a track without stems (xdj_skin.h: xdj_hot_key, xdj_loop_key ...).
TAPS["xdj700"].update({"perform": (725, 31), "hot_a": (200, 293), "hot_b": (306, 293), "hot_c": (412, 293), "hot_rec": (505, 293),
                       "hot_call": (586, 293), "rev_key": (112, 179), "quantize_key": (723, 311),
                       **{f"loop_{n}": (188 + 81 * i, 234) for i, n in enumerate(("1/2", "1", "2", "4", "8", "16"))}})
LADDER_MS = 200      # long enough for a 100 ms settle, under suite load


def has_key(name, board=BOARD):
    return name in KEYS.get(board, {}) or name in TAPS.get(board, {})


def key_msg(name, ms=150, board=BOARD):
    """The key socket message pressing `name` for `ms`, or None if the board lacks it."""
    if name in KEYS.get(board, {}):
        off, mask = KEYS[board][name]
        if board in ("xdj1000mk2", "xdj700") and off >= 0x13: ms = max(ms, LADDER_MS)
        return f"0x{off:02x}:0x{mask:02x}:{ms}"
    if name in TAPS.get(board, {}):
        x, y = TAPS[board][name]
        return f"{x}:{y}:{ms}:tap"
    return None
