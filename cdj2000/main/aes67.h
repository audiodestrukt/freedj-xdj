// The deck's output as an AES67-style RTP stream: L24, stereo, payload type
// 96, 192-frame packets, to one destination (unicast or multicast). It is
// set by:
//   - the USB shell's "ip,port AE" (`xdj_freedj.py aes67 <ip> [port]`): a
//     take with no lease; "0 AE" (`aes67 off`) stops it;
//   - a listener's ODAS request, 12 bytes to our UDP port 5002 (Overdeck's
//     stream_req.rs sends one every 2 s for each player it follows):
//       0-3 "ODAS"  4 version 1  5 kind: 2 take, 1 keep, 0 stop
//       6-7 port (big-endian; 0 by player number)  8-9 lease, seconds (BE)
//       10 player number (not ours: ignored)  11 0
//     take: the stream goes to the sender, whoever had it. keep: the holder
//     renews its lease; anyone else gets it only if nobody holds it. stop:
//     from the holder only. A lease that runs out stops the stream.
// A switch keeps the RTP clock and sequence going; only where it goes
// changes. With no port (or port 0) it goes to 5002 + 2 x the player
// number, following it if it changes: player 1
// on 5004, 2 on 5006, where freedj-overdeck's net_input = "auto" listens.
//
// The rate is the DAC's, 44100 (engine.cpp's kRate), NOT AES67's mandatory
// 48 kHz: this is RTP in AES67's shape, and a receiver has to be told 44100.
// Told 48000 it starves by 8 % and glitches without pause, which is how the
// mismatch was found. Sending true 48 kHz would mean resampling on the deck.
// A packet is 192 frames = 4.35 ms at this rate.
//
// What the engine sends the DAC is tapped as it is pushed (tap()); service()
// sends it, and while the deck sends the DAC nothing (paused, or before a
// track) it sends silence instead, paced by the frames the DAC has played
// (dsp::halves()), so the RTP clock is the DAC's clock and never stops.
//
// A desktop listener (GStreamer):
//   gst-launch-1.0 udpsrc port=5004 caps="application/x-rtp,media=audio,clock-rate=44100,
//     encoding-name=L24,channels=2,payload=96" ! rtpjitterbuffer latency=100 ! rtpL24depay
//     ! audioconvert ! audioresample ! autoaudiosink
// (player 1's port; 5006 for player 2, ...; for multicast, add
// address=239.x.y.z to udpsrc).
#pragma once
#include <stdint.h>

namespace aes67 {
void start(uint32_t ip, uint16_t port);   // the shell's take (no lease): ip in network order, 0 stops; port 0: by player number
void tap(const int16_t *lr, int frames);  // interleaved 16-bit stereo, as dsp::push takes
void service();                           // from the main loop: requests, leases, sending
bool running();
}
