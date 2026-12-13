// The deck's output as an AES67-style RTP stream: L24, stereo, payload type
// 96, 192-frame packets, to a unicast or multicast address. Off until
// started (the USB shell's "ip,port AE"; ip 0 stops it). With no port
// (or port 0) it goes to 5002 + 2 x the player number, following it if it
// changes: player 1 on 5004, 2 on 5006, where freedj-overdeck's
// net_input = "auto" listens for each player.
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
void start(uint32_t ip, uint16_t port);   // ip in network order, 0 stops; port 0: by player number
void tap(const int16_t *lr, int frames);  // interleaved 16-bit stereo, as dsp::push takes
void service();                           // from the main loop
bool running();
}
