# XDJ-1000MK2 port — feature gap & roadmap

What "a perfect freedj port on the XDJ-1000MK2" needs, measured against the
**factory XDJ-1000MK2's own feature set**. `freedj-3000` (the mature Rust
implementation, 24 crates) is the *behavioral reference* — a superset — so we
match its behavior for factory features and borrow its logic, not chase every
crate.

Status legend: **done** (implemented + emulator-verified) · **partial** ·
**missing** · **n/a** (out of scope).

## Out of scope

Deliberately not targeted for this port, by hardware reality or decision:

- **Stems / source separation** (reference: `stems`, `demucs`, `stemd`). The
  SH-4A can't do real-time separation. Decided out, 2026-12-02.
- **CDJ-3000 screen & faceplate** — the target is the XDJ-1000MK2 layout.
- **Desktop/interop extras:** AES67 audio-over-IP, VST3/CLAP plugin, Web Audio,
  DVS/timecode (not a factory XDJ-1000MK2 feature), multi-platform
  (iOS/Android/Pi/Windows/macOS), GPU/wgpu rendering.
- **On-device analysis** (BPM/key/grid/waveform generation). The XDJ plays
  *pre-analysed rekordbox media*; it does not analyse tracks itself. The
  reference can; we only need to *read* rekordbox's results, which we do.

## Feature gap — factory XDJ-1000MK2 feature × reference × firmware today

### Playback & transport

| Factory XDJ feature | Reference | Firmware today | Gap / plan |
| --- | --- | --- | --- |
| Play/Cue, back-cue, cue-preview, auto-cue | ✅ | **done** (auto-cue tbc) | Confirm AUTO CUE level behavior |
| Tempo fader ±6/10/16/WIDE, tempo reset | ✅ | **done** | — |
| Master Tempo (key lock) | ✅ (3 engines) | **done** (WSOLA) | WSOLA is the Pi-Zero-grade engine; fine for the deck |
| Varispeed pitch, jog bend, reverse | ✅ | **done** | — |
| Jog: vinyl (scratch) + CDJ (nudge) modes | ✅ | **partial** (scratch + bend; no touch-plate vinyl brake) | Add vinyl-speed / touch&release brake |
| **Slip mode** | ✅ | **done** | Shadow playhead runs on under loops/reverse; snaps to it on exit (`tools/test_perform.py`). XDJ-700 PERFORM: slip hot cue (held, 4 beats at most), slip beat loop (held), slip reverse (8 beats) (`tools/test_perform_keys.py`) |
| Quantize (cues & loops) | ✅ | **done** | QUANTIZE toggles it. Hot cues and REV jump at once, not on the next beat |

### Cues & loops

| Factory XDJ feature | Reference | Firmware today | Gap / plan |
| --- | --- | --- | --- |
| Hot cues (8) | ✅ A–H | **partial** — logic A–H, panel wires A–C | XDJ-700: A–C with REC and CALL on its PERFORM screen, recorded cues kept until the next load (`tools/test_perform_keys.py`). Expose 8 via the XDJ-1000MK2's touch UI; write cues to the stick |
| Memory cues (set / call ± / delete) | ✅ | **done** (session-only) | Persist; read rekordbox memory cues (already parsed) |
| Manual loop IN/OUT, reloop/exit | ✅ | **done** | — |
| Auto beat loop (1/32–64 bars) | ✅ 1/2–16 | **partial** (4-beat + beat loops; 1/2–16 on the XDJ-700's PERFORM) | Widen range; UI for loop size on the XDJ-1000MK2 |
| Active loop, loop cut/double, loop adjust | ✅ | **partial** — cut/double + reloop/exit done | Loop in/out live-adjust still to do (`LoopHalve`/`LoopDouble` + `ReloopExit` done) |
| **Beat Jump / loop move** | ✅ | **done** | `engine` beat-jump ±N beats, keeps phase (`tools/test_perform.py`) |

### Sync & networking (Pro DJ Link)

| Factory XDJ feature | Reference | Firmware today | Gap / plan |
| --- | --- | --- | --- |
| Link presence, status, beat broadcast | ✅ | **done** (byte-verified packets) | — |
| Tempo master identification | ✅ | **done** (display only) | — |
| **Beat Sync** (follow master tempo+phase) | ✅ | **done** — tempo + continuous phase | `engine::syncUpdate()` matches the master BPM and pulls onto its beat phase (`tools/test_sync.py`: 120→126.05 BPM, 11 ms RMS phase; `tools/test_link_sync.py`: two decks, one master, handed over, the tempo followed while paused too). Runs off the rekordbox grid; serves both board targets. |
| Master handoff (take/give master) | ✅ | **done** | `prolink` protocol + `engine`: MASTER request and auto-take-master when playing alone (`tools/test_perform.py`) |
| Fader start (via DJM link) | ✅ parsed | **done** — actuated | `service()` plays-from-cue / back-to-cue on the mixer fader-start command |
| Quantized sync nudge / phase | ✅ | **done** | Continuous phase correction in `syncUpdate()` |
| dbserver (stock CDJs browse this deck) | ✅ | **partial** (`main/dbserver.cpp`: root menu TRACK / PLAYLIST / FILENAME, all tracks, playlists, metadata, track info + path, beat grid, overview waveform; emulator-tested with `tools/test_dbserver.py` and freedj-3000's FOLLOW) | Cue lists (served empty), detail / colour waveforms, artwork, ARTIST / ALBUM / KEY menus; check against a stock player on the deck |
| Player number auto/fixed, NFS media serve | ✅ | **done** (NFS serve; FOLLOW proven) | Auto-number defends/collision tbc |

### Media & library

| Factory XDJ feature | Reference | Firmware today | Gap / plan |
| --- | --- | --- | --- |
| USB stick playback (MP3/AAC/WAV/AIFF/FLAC/ALAC) | ✅ all | **partial** — WAV, MP3, FLAC (16/24-bit, any rate, decoded on the DSP) | Add AAC/M4A, ALAC, AIFF, OGG decoders |
| LAN / rekordbox-linked USB playback (read remote) | ✅ | ✅ (partial) | The LINK key lists every player on the link, those with a stick open to browse; a FreeDJ deck offers its own stick too, plain audio files included (`tools/test_link_share.py`: two decks, one stick). BROWSE root lists each linked player with media (LINK); its All Tracks come from its dbserver, the grid and overview too, the audio over NFS (`/link/<player>/...`, cdj2000/main/nfsc.cpp). Verified on the MK2 against freedj-3000's `opendeck-serve`: MP3 and 24-bit FLAC in real time. Still missing: playlists/folders of the remote, its cues and colour waveforms, an export.pdb fallback for a source without a dbserver, and reads that don't block the engine (each 64 KB read stalls it 30-130 ms while the read-ahead fills) |
| rekordbox library: grid, cues, waveforms | ✅ | **done** (ANLZ + export.pdb parsed) | — |
| Browse: categories, playlist, tag list, search | ✅ | **partial** — track list, playlist tree and tag list done | The BROWSE knob opens a browse view over the deck: a flat track list, or the rekordbox playlist tree (folders + playlists, pdb types 7/8) that drills in on a tap; BACK walks up (`test_browse.py`, `test_playlist.py`). TAG LIST lists the tagged tracks (in memory, up to 100; the stick's go with it): its first row tags or removes the loaded track, the TAG TRACK key the highlighted or loaded one, a tagged row loads it, and browse marks a tagged track `* ` (`test_taglist.py`). Categories (artist/key/BPM) and a search keyboard still to build on it. |
| Track filter / sort / key sync | ✅ (planned) | **missing** | Lower priority |
| No SD / internal storage (USB + LAN only) | — | — | matches factory; nothing to do |

### Screen & input

| Factory XDJ feature | Reference | Firmware today | Gap / plan |
| --- | --- | --- | --- |
| 800×480 waveform + overview, playhead, 30 fps | ✅ | **done** (LCDC; SQ blitter → 58 fps headroom) | — |
| **RGB / 3-band colour waveform** | ✅ (PWV5/6/7) | **done** (PWV5) | `engine` reads PWV5 → screen link (`SL_COLOR`) / LCDC → `deck_draw` tints the wave by colour + height; flat blue when a track has no colour (`tools/test_color.py`, both boards) |
| Phase meter, beat countdown, beat-in-bar | ✅ | **partial** (beat-in-bar boxes) | Add phase meter + beat countdown |
| **Key display** | ✅ | **done** | `pdb` reads the export keys table (key_id → name), `engine` → screen → `deck_draw` shows the KEY readout (`tools/test_color.py`, both boards) |
| **Touchscreen** (needle search, touch browse, zoom) | ✅ | **done (core)** | `panel` → `Touch` events: needle search, a touch browser (track list + playlist tree), waveform zoom, and a MENU/Utility settings overlay (`test_touch/browse/playlist/menu.py`). Category browse + a search keyboard remain. |
| MENU / UTILITY / INFO screens | ✅ | **missing** | Build menu system |
| Tempo/BPM/REMAIN/title readouts | ✅ | **done** | — |

## Hardware bring-up prerequisites (gate everything on a real deck)

Not "features," but the port is emulator-only until these are set on real
silicon (the emulator doesn't require them):

- **Render write path** — SOLVED in principle: SH-4 store-queue blitter, 58 fps
  (`SQ=1`, see `performance.md`); integrated-`fill()` panel validation pending.
- **McASP / audio clocking** — released but not configured (clock dividers, I2S
  frame, pins). "First thing to settle on a real deck."
- **LCDC panel timings** — clock/pins/panel timing/data format not set.
- **Ethernet PHY/MDIO**, **real MAC + DHCP/collision** — relies on auto-neg;
  MAC is made-up link-local today.
- **USB DMA** — reads 1 KB/SCSI-command by hand today; needs DMAC for speed.
- **Image/updater + safe route back to stock** (milestone 7) — not done; and no
  takeover loader yet (only small injected RAM payloads have run on hardware).

## Suggested priority order

1. **Beat Sync + fader start + master handoff — DONE** (`engine::syncUpdate()`,
   auto-master, `tools/test_sync.py` + `test_perform.py`). The sync/master story
   is complete; runs off the rekordbox grid and serves both board targets.
2. **Slip + beat jump + loop cut/double — DONE** (`engine`, `tools/test_perform.py`).
   Remaining here: live loop in/out adjust.
3. **Touchscreen: input + needle search DONE** (`tools/test_touch.py`); browse UI + MENU + zoom still to build on the new touch input. The XDJ's defining interaction;
   largest single chunk of work.
4. **Colour waveform + key display — DONE** (`tools/test_color.py`). Phase meter (a
   CDJ-3000 flourish, not on the XDJ-1000MK2) left out of scope. Cheap wins; data was already
   parsed, just not rendered.
5. **More decoders (AAC/ALAC/AIFF; FLAC done, `TRACK_FORMAT=flac16|flac24 tools/test_audio.py`)** and **load-from-linked-player**
   (NFS/dbserver client) + **dbserver** so stock CDJs can browse this deck.
6. **Hardware bring-up** (audio/LCDC/PHY/MAC/USB-DMA, updater) — in parallel,
   validated on the deck as each lands.
