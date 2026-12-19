# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""Rebuild the JPEG frames that arducam_vga v13 sends over the UART.

Live from the serial port (close picocom first):
    python jpeg_from_uart.py --port /dev/ttyUSB0 --out capturas --n 20
From a picocom log (picocom -b 115200 /dev/ttyUSB0 --logfile uart.log):
    python jpeg_from_uart.py --log uart.log --out capturas

Each frame is saved as capturas/cap_NNN.jpg; the other UART lines are printed as they are.
A soft tick sounds on each saved frame (useful with the eyes closed) and a short soft melody
at the end. --silencio turns the sounds off. Uses paplay or aplay (PulseAudio / ALSA).
"""
import argparse
import math
import os
import re
import shutil
import struct
import subprocess
import tempfile
import time
import wave

RATE = 22050


def _tone(freq, dur, vol=0.25):
    """Sine note with a soft attack and an exponential fade, like a small bell."""
    n = int(RATE * dur)
    att = int(RATE * 0.02)
    out = []
    for i in range(n):
        env = min(1.0, i / att) * math.exp(-3.0 * i / n)
        out.append(vol * env * (math.sin(2 * math.pi * freq * i / RATE)
                                + 0.3 * math.sin(4 * math.pi * freq * i / RATE)))
    return out


def _wav(samples):
    f = tempfile.NamedTemporaryFile(suffix=".wav", delete=False)
    with wave.open(f.name, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, v)) * 32000)) for v in samples))
    return f.name


def _player():
    for p in ("paplay", "aplay"):
        if shutil.which(p):
            return [p] if p == "paplay" else [p, "-q"]
    return None


class Sounds:
    def __init__(self, enabled):
        self.cmd = _player() if enabled else None
        if enabled and not self.cmd:
            print("(sin paplay/aplay: no habrá sonido)")
        if self.cmd:
            self.tick = _wav(_tone(880, 0.12, 0.15))
            # C major arpeggio + resolution, soft and short (~2 s)
            notes = [(523.25, 0.35), (659.25, 0.35), (783.99, 0.35), (1046.5, 0.5),
                     (783.99, 0.3), (1046.5, 0.9)]
            mel = []
            for f, d in notes:
                mel += _tone(f, d, 0.22)
            self.melody = _wav(mel)

    def _play(self, path, wait=False):
        if not self.cmd:
            return
        p = subprocess.Popen(self.cmd + [path], stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
        if wait:
            p.wait()

    def frame(self):
        if self.cmd:
            self._play(self.tick)

    def done(self):
        if self.cmd:
            self._play(self.melody, wait=True)


def frames(lines):
    """Yield the bytes of each complete JPEG_BEGIN ... JPEG_END block."""
    buf, want = None, 0
    for raw in lines:
        line = raw.strip()
        if line.startswith("JPEG_BEGIN"):
            p = line.split()
            want = int(p[-1]) if len(p) >= 2 and p[-1].isdigit() else 0
            buf = bytearray()
        elif line == "JPEG_END" and buf is not None:
            if want and len(buf) != want:
                print(f"  frame incompleto ({len(buf)} de {want} bytes), descartado")
            else:
                yield bytes(buf)
            buf = None
        elif buf is not None:
            if re.fullmatch(r"[0-9a-fA-F]+", line) and len(line) % 2 == 0:
                buf += bytes.fromhex(line)
            else:  # corrupt line: drop the frame
                print("  linea corrupta, frame descartado")
                buf = None
        elif line:
            print(line)


def serial_lines(port, baud):
    import serial  # pip install pyserial
    with serial.Serial(port, baud, timeout=1) as s:
        while True:
            yield s.readline().decode("ascii", "replace")


def log_lines(path):
    with open(path, "rb") as f:
        for raw in f:
            yield raw.decode("ascii", "replace")


def main():
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--port", help="e.g. /dev/ttyUSB0")
    g.add_argument("--log", help="picocom log file")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--out", default="capturas")
    ap.add_argument("--n", type=int, default=0, help="stop after N frames (0 = no limit)")
    ap.add_argument("--silencio", action="store_true", help="sin tick ni melodía")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    start = len([f for f in os.listdir(args.out) if f.startswith("cap_")])
    src = serial_lines(args.port, args.baud) if args.port else log_lines(args.log)
    snd = Sounds(not args.silencio)
    n = 0
    try:
        for data in frames(src):
            n = save(data, args, start, n, snd)
            if args.n and n >= args.n:
                break
    except KeyboardInterrupt:
        print("\ninterrumpido")
    print(f"{n} frames guardados en {args.out}/")
    snd.done()


def save(data, args, start, n, snd):
    ok = data[:2] == b"\xff\xd8" and data[-2:] == b"\xff\xd9"
    path = os.path.join(args.out, f"cap_{start + n:03d}.jpg")
    with open(path, "wb") as f:
        f.write(data)
    print(f"{time.strftime('%H:%M:%S')}  {path}  {len(data)} B {'' if ok else '(sin SOI/EOI!)'}")
    snd.frame()
    return n + 1

if __name__ == "__main__":
    main()
