#!/usr/bin/env python3
"""Listen to the deck's RTP audio (cdj2000/main/aes67.h): play it, or save a WAV.

Start the stream on the deck first:

  python3 host/xdj_freedj.py aes67 <this host's ip> [port]      # 0 stops it

then here:

  python3 host/xdj_listen.py --play                    # live, through the speakers
  python3 host/xdj_listen.py --seconds 20 --out deck.wav
  python3 host/xdj_listen.py --selftest                # no deck needed

Proved on a real XDJ-1000MK2 on 2026-12-06, after a takeover, with the DSP
never started: the deck played a track off its stick and this played it here.

The deck sends 192-frame packets, L24 stereo 44.1 kHz (the DAC's rate,
NOT AES67's 48k), payload type 96, SSRC
"FDJ\\1", from port 5004.  This only needs to be good enough to prove audio
is leaving the deck and to listen to it, so it converts 24-bit big-endian to
16-bit little-endian and writes a plain WAV.

  rtp_recv.py --seconds 10 --out deck.wav      # listen on 0.0.0.0:5004
  rtp_recv.py --play                           # play it live through the speakers
  rtp_recv.py --selftest                       # no deck: send to ourselves
"""
import argparse, socket, struct, sys, time, wave

HDR = 12
SSRC_FDJ = 0x46444A01  # "FDJ\1"
RATE = 44100           # the deck's DAC rate (engine.cpp kRate), not AES67's 48k


def l24_be_to_s16_le(payload):
    out = bytearray(len(payload) // 3 * 2)
    for i in range(0, len(payload) - 2, 3):
        # big-endian 24-bit, of which the deck fills the top 16 bits
        out[i // 3 * 2] = payload[i + 1]
        out[i // 3 * 2 + 1] = payload[i]
    return bytes(out)


def play(port, seconds, prebuffer=0.12):
    """Play the stream live: a jitter buffer, then raw PCM into aplay."""
    import subprocess
    ap = subprocess.Popen(['aplay', '-q', '-f', 'S16_LE', '-r', str(RATE), '-c', '2', '-'],
                          stdin=subprocess.PIPE)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('0.0.0.0', port))
    s.settimeout(2.0)
    buf = bytearray()
    need = int(prebuffer * RATE) * 4
    started = False
    n = 0
    t0 = time.time()
    while time.time() - t0 < seconds:
        try:
            data, _ = s.recvfrom(4096)
        except socket.timeout:
            break
        if len(data) < HDR or struct.unpack('!I', data[8:12])[0] != SSRC_FDJ:
            continue
        buf += l24_be_to_s16_le(data[HDR:])
        n += 1
        if not started and len(buf) < need:
            continue
        started = True
        try:
            ap.stdin.write(bytes(buf)); ap.stdin.flush()
        except BrokenPipeError:
            print('aplay closed'); break
        buf = bytearray()
    s.close()
    try: ap.stdin.close()
    except Exception: pass
    ap.wait(timeout=5)
    print(f'played {n} packets ({n * 192 / RATE:.1f} s)')
    return n


def receive(port, seconds, out_path, quiet=False):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('0.0.0.0', port))
    s.settimeout(1.0)
    pcm = bytearray()
    n = silent = gaps = foreign = 0
    first_ts = last_seq = None
    senders = {}
    t0 = time.time()
    while time.time() - t0 < seconds:
        try:
            data, addr = s.recvfrom(4096)
        except socket.timeout:
            continue
        if len(data) < HDR:
            continue
        b0, pt, seq, ts, ssrc = struct.unpack('!BBHII', data[:HDR])
        if ssrc != SSRC_FDJ:
            foreign += 1
            continue
        senders[addr[0]] = senders.get(addr[0], 0) + 1
        if first_ts is None:
            first_ts = ts
            if not quiet:
                print(f"first packet from {addr[0]}:{addr[1]}  pt={pt} ts={ts} len={len(data)}")
        if last_seq is not None and seq != ((last_seq + 1) & 0xFFFF):
            gaps += 1
        last_seq = seq
        body = data[HDR:]
        if not any(body):
            silent += 1
        pcm += l24_be_to_s16_le(body)
        n += 1
    s.close()
    frames = len(pcm) // 4
    if out_path and frames:
        with wave.open(out_path, 'wb') as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(RATE)
            w.writeframes(bytes(pcm))
    peak = 0
    for i in range(0, len(pcm) - 1, 2):
        v = int.from_bytes(pcm[i:i + 2], 'little', signed=True)
        if abs(v) > peak:
            peak = abs(v)
    print(f"packets={n} silent={silent} seq-gaps={gaps} other-ssrc={foreign} "
          f"frames={frames} ({frames / RATE:.2f} s) peak={peak} "
          f"({'SOUND' if peak > 64 else 'silence'})")
    for ip, c in senders.items():
        print(f"  from {ip}: {c} packets")
    if out_path and frames:
        print(f"wrote {out_path}")
    return n


def selftest(port):
    """Send 25 packets shaped exactly as the deck's sender does, and read them."""
    import math, threading
    def send():
        time.sleep(0.3)
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        seq, ts = 1000, 500000
        for p in range(25):
            body = bytearray()
            for f in range(192):
                v = int(12000 * math.sin(2 * math.pi * 440 * (ts + f) / RATE))
                u = v & 0xFFFF
                for _ in range(2):  # L and R
                    body += bytes([u >> 8 & 0xFF, u & 0xFF, 0])
            pkt = struct.pack('!BBHII', 0x80, 96, seq & 0xFFFF, ts, SSRC_FDJ) + bytes(body)
            s.sendto(pkt, ('127.0.0.1', port))
            seq += 1
            ts += 192
            time.sleep(0.004)
        s.close()
    threading.Thread(target=send, daemon=True).start()
    got = receive(port, 3, None, quiet=False)
    print("SELFTEST", "PASS" if got == 25 else f"FAIL (got {got} of 25)")
    return 0 if got == 25 else 1


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', type=int, default=5004)
    ap.add_argument('--seconds', type=float, default=10)
    ap.add_argument('--out', default=None)
    ap.add_argument('--selftest', action='store_true')
    ap.add_argument('--play', action='store_true', help='play live through aplay')
    a = ap.parse_args()
    if a.selftest: sys.exit(selftest(a.port))
    if a.play: sys.exit(0 if play(a.port, a.seconds) else 2)
    sys.exit(0 if receive(a.port, a.seconds, a.out) else 2)
