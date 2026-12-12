#!/usr/bin/env python3
"""gen_sine_wav.py — generate a small mono WAV for run_roundtrip.cmake."""
import math
import struct
import sys
import wave


def main(out: str, seconds: float = 1.0, rate: int = 44100,
         freq: float = 440.0, amp: float = 0.5) -> int:
    n = int(seconds * rate)
    with wave.open(out, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        frames = bytearray()
        for i in range(n):
            v = amp * math.sin(2.0 * math.pi * freq * i / rate)
            s = max(-32768, min(32767, int(round(v * 32767.0))))
            frames += struct.pack("<h", s)
        w.writeframes(bytes(frames))
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("usage: gen_sine_wav.py OUT.wav [seconds] [rate] [freq]",
              file=sys.stderr)
        sys.exit(2)
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 1.0
    rate = int(sys.argv[3]) if len(sys.argv) > 3 else 44100
    freq = float(sys.argv[4]) if len(sys.argv) > 4 else 440.0
    sys.exit(main(sys.argv[1], secs, rate, freq))
