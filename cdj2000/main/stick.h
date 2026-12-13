// The USB stick, mounted and scanned when it comes, forgotten when it goes:
// hot-plug over main/usb.cpp's polled host.  A stick in at the takeover is
// found at boot as before (stock enumerated it); one plugged in later shows
// as a data line held up on the idle port, one pulled out as DTCH.
//
// A scan lists the stick's rekordbox-analysed tracks (PIONEER/USBANLZ, with
// their grids, cues and export.pdb IDs) first, then every other MP3, WAV or FLAC
// on it, by path: a stick of plain audio files, never seen by rekordbox,
// loads too (no beat grid).  The first track is loaded, as at boot.
#pragma once

namespace stick {
void begin();       // at boot: a stick already in, waited for up to 3 s
void service();     // every pass of the main loop: a few register reads
bool mounted();
} // namespace stick
