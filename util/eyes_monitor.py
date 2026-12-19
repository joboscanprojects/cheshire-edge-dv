# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""Monitor de la v14 (arducam_eyes) por la UART: muestra cada frame y pita si los ojos
siguen cerrados. Sustituye a picocom (cierralo antes: el puerto es de uno solo).

    python3 eyes_monitor.py --port /dev/ttyUSB0
    python3 eyes_monitor.py --port /dev/ttyUSB0 --frames 2 --log sesion.log

- Aviso suave (un "ding") en el primer frame con los ojos cerrados.
- Alarma (dos tonos, repetida) cuando lleva --frames frames seguidos cerrados (3 por defecto,
  como el "CERRADOS - ALERTA" de la pantalla), hasta que se abren.
Usa paplay o aplay. Ctrl+C para salir.
"""
import argparse
import re
import time

from jpeg_from_uart import RATE, _player, _tone, _wav

import subprocess

GREEN, YEL, RED, GRAY, RST = "\033[32m", "\033[33m", "\033[1;31m", "\033[90m", "\033[0m"


class Alarm:
    def __init__(self, enabled=True):
        self.cmd = _player() if enabled else None
        if enabled and not self.cmd:
            print("(sin paplay/aplay: no habra sonido)")
        if self.cmd:
            self.ding = _wav(_tone(1046.5, 0.25, 0.25))
            alarm = []
            for _ in range(2):              # dos tonos alternos, como una sirena corta
                alarm += _tone(880.0, 0.18, 0.45) + _tone(1318.5, 0.18, 0.45)
            self.alarm = _wav(alarm)
        self.proc = None
        self.last = 0.0

    def _play(self, path, min_gap):
        if not self.cmd or time.time() - self.last < min_gap:
            return
        if self.proc and self.proc.poll() is None:
            return                          # aun sonando
        self.proc = subprocess.Popen(self.cmd + [path], stdout=subprocess.DEVNULL,
                                     stderr=subprocess.DEVNULL)
        self.last = time.time()

    def warn(self):
        if self.cmd:
            self._play(self.ding, 0.5)

    def alert(self):
        if self.cmd:
            self._play(self.alarm, 0.2)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--frames", type=int, default=3, help="frames cerrados seguidos para la alarma")
    ap.add_argument("--log", default=None, help="guardar todo lo recibido en este fichero")
    ap.add_argument("--silencio", action="store_true")
    a = ap.parse_args()

    import serial
    snd = Alarm(not a.silencio)
    log = open(a.log, "a") if a.log else None
    closed = 0
    frame_re = re.compile(r"^f\d+ ")
    print(f"escuchando {a.port} a {a.baud} (Ctrl+C para salir)")
    with serial.Serial(a.port, a.baud, timeout=1) as s:
        try:
            while True:
                line = s.readline().decode("ascii", "replace").rstrip()
                if not line:
                    continue
                if log:
                    log.write(line + "\n"); log.flush()
                if not frame_re.match(line):
                    print(line)             # arranque, ZSL, selftest...
                    continue
                if "CERRADOS" in line:
                    closed += 1
                    if closed >= a.frames:
                        print(f"{RED}{line}   <<< ALERTA ({closed} frames){RST}")
                        snd.alert()
                    else:
                        print(f"{YEL}{line}{RST}")
                        if closed == 1:
                            snd.warn()
                else:
                    closed = 0
                    print((GREEN if "abiertos" in line else GRAY) + line + RST)
        except KeyboardInterrupt:
            print("\nfin")


if __name__ == "__main__":
    main()
