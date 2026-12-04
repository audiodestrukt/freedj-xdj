// The deck's output as an AES67-style RTP stream: L24, 48 kHz, stereo,
// payload type 96, 4 ms (192-frame) packets, to a unicast or multicast
// address. Off until started (the USB shell's "ip,port AE"; ip 0 stops it).
//
// What the engine sends the DAC is tapped as it is pushed (tap()); service()
// sends it, and while the deck sends the DAC nothing (paused, or before a
// track) it sends silence instead, paced by the frames the DAC has played
// (dsp::halves()), so the RTP clock is the DAC's clock and never stops.
//
// A desktop listener (GStreamer):
//   gst-launch-1.0 udpsrc port=5004 caps="application/x-rtp,media=audio,clock-rate=48000,
//     encoding-name=L24,channels=2,payload=96" ! rtpjitterbuffer latency=100 ! rtpL24depay
//     ! audioconvert ! autoaudiosink
// (for multicast, add address=239.x.y.z to udpsrc).
#pragma once
#include <stdint.h>

namespace aes67 {
void start(uint32_t ip, uint16_t port);   // ip in network order; 0 stops
void tap(const int16_t *lr, int frames);  // interleaved 16-bit stereo, as dsp::push takes
void service();                           // from the main loop
bool running();
}
