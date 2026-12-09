#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A stand-in for the badge's C6 running ESP-SDR (docs/SDR.md), for tests.

FakeC6 speaks the part of ESP-SDR's serial protocol the badge uses (SYNC,
INFO, CAPS, BADGE?, RESTART, BL, FREQ, GAIN, LIMITS?, BANDWIDTH, DC,
SPECINFO?, SPEC, CAP16, CAP20, RELEASE), with a spectrum made up of a noise
floor and the signals in `signals`. It runs on a file descriptor: a pty in
place of /dev/c6uart (sdrd's tests), or a socket in place of sdrd (the app's
tests, with `sdrd=True`, which first says what sdrd says).

    python3 fakesdr.py --socket PATH [--sdrd] [--log FILE]
"""
import argparse
import math
import os
import random
import select
import socket
import struct
import sys
import threading
import time
import zlib

RATES = {0: 80000000, 1: 40000000, 6: 16000000}

# Captures whose data is cut short, as an overrun on the badge's UART loses
# bytes: the next CUT_CAPTURES of them, counted down (the app's tests).
CUT_CAPTURES = 0

# True: 16-bit captures are noise of +-3, and every other one has a burst in
# it, a tone 1 MHz above the LO from a third of the way for an eighth of it
# (the app's burst catcher). False: a tone all the way through.
BURSTS = False


class FakeC6:
    def __init__(self, fd, sdrd=False, log=None, answer=True, frame_hz=40.0):
        self.fd = fd
        self.sdrd = sdrd
        self.answer = answer            # False: a C6 that never speaks
        self.frame_hz = frame_hz
        self.log = log
        self.freq = 2412
        self.gain_manual = None
        self.bandwidth = 0
        self.dc = 1
        self.backlight = None
        self.spec_ms = 0
        self.commands = []
        self.restarted = False
        # (MHz, dB above the floor, width in MHz)
        self.signals = [(2437.0, 30.0, 16.0), (2426.0, 25.0, 1.0), (2480.0, 20.0, 2.0)]
        self.inbuf = b""
        self.stop = False
        self.rng = random.Random(1)
        self.captures = 0

    def note(self, line):
        self.commands.append(line)
        if self.log:
            with open(self.log, "a") as f:
                f.write(line + "\n")

    def send(self, data):
        if isinstance(data, str):
            data = data.encode()
        view = memoryview(data)
        while view:
            try:
                n = os.write(self.fd, view)
            except BlockingIOError:
                select.select([], [self.fd], [], 0.1)
                continue
            except OSError:
                self.stop = True
                return
            view = view[n:]

    def gain_index(self):
        return self.gain_manual if self.gain_manual is not None else 42

    def bins(self, n, rate):
        """One spectrum in natural FFT order (DC first), as ESP-SDR codes."""
        out = bytearray(n)
        span = rate / 1e6
        floor = 70 + (self.gain_index() - 42) // 2
        for k in range(n):
            f = (k if k < n // 2 else k - n) * span / n + self.freq
            level = floor + self.rng.randint(-3, 3)
            for mhz, db, width in self.signals:
                if abs(f - mhz) < width / 2:
                    level = max(level, floor + int(db * 2) + self.rng.randint(-2, 2))
            if k == 0 and not self.dc:
                level = floor + 40
            out[k] = max(0, min(255, level))
        return bytes(out)

    def spec(self, ms, det, rate, n):
        hz = RATES[rate]
        self.send("SPEC %d %d %d %d\n" % (n, hz, n, self.freq))
        start = time.monotonic()
        seq = 0
        log2n = n.bit_length() - 1
        while not self.stop:
            if ms and time.monotonic() - start >= ms / 1000:
                break
            # a stop byte from the host ends it
            r, _, _ = select.select([self.fd], [], [], 0)
            if r:
                try:
                    data = os.read(self.fd, 256)
                except OSError:
                    data = b""
                if data:
                    self.inbuf = b""
                    self.send("SPECEND 0 0 %d %d %d 0 0 %d 0 0 %d 1\n" % (seq, seq * n, 0, seq, seq))
                    return
            body = self.bins(n, hz)
            index = int((time.monotonic() - start) * hz)
            head = b"SPC1" + struct.pack("<IQIHBBHBB", seq, index, n, 1, 8 | det,
                                         self.gain_index(), 0, log2n, 2)
            frame = head + body
            self.send(frame + struct.pack("<I", zlib.crc32(frame)))
            seq += 1
            time.sleep(1.0 / self.frame_hz)
        self.send("SPECEND 0 0 %d %d %d 0 0 %d 0 0 %d 0\n" % (seq, seq * n, 0, seq, seq))

    def capture(self, n, rate, bits):
        hz = RATES.get(rate)
        if not hz:
            self.send("ERR rate\n")
            return
        f = 1.0e6  # a tone 1 MHz above the LO
        data = bytearray()
        if bits == 16 and BURSTS:
            self.captures += 1
            a, b = (n // 3, n // 3 + n // 8) if self.captures % 2 == 0 else (0, 0)
            for i in range(n):
                ii, qq = self.rng.randint(-3, 3), self.rng.randint(-3, 3)
                if a <= i < b:
                    ph = 2 * math.pi * f * i / hz
                    ii += int(60 * math.cos(ph))
                    qq += int(60 * math.sin(ph))
                data += struct.pack("bb", ii, -qq)
        elif bits == 16:
            for i in range(n):
                ph = 2 * math.pi * f * i / hz
                data += struct.pack("bb", int(60 * math.cos(ph)), -int(60 * math.sin(ph)))
        else:
            words = [(int(240 * math.cos(2 * math.pi * f * i / hz)) & 1023) |
                     ((-int(240 * math.sin(2 * math.pi * f * i / hz)) & 1023) << 10) for i in range(n)]
            acc = nb = 0
            for w in words:
                acc |= w << nb
                nb += 20
                while nb >= 8:
                    data.append(acc & 255)
                    acc >>= 8
                    nb -= 8
            if nb:
                data.append(acc & 255)
        self.send("DATA %d %08x %d\n" % (n, zlib.crc32(bytes(data)), n * 1000000 // hz))
        global CUT_CAPTURES
        if CUT_CAPTURES > 0:
            CUT_CAPTURES -= 1
            data = data[:len(data) // 2]
        self.send(bytes(data))

    def command(self, line):
        self.note(line)
        w = line.split()
        if not w:
            return
        c = w[0]
        if c == "SYNC" and len(w) == 2:
            self.send("SYNC %s\n" % w[1])
        elif line == "INFO":
            self.send("C6SDR 6 burst 16380\n")
        elif line == "CAPS":
            self.send("CAPS VERSION GPIO SPEC SPECN SPECCAPS SPECSTAT DCT UARTBAUD RXLIMITS GAIN HWAGC IQ8 "
                      "SERIALLEASE TUNEEXT RX40 RX16 ALPF DUALSERIAL\n")
        elif line == "BADGE?":
            self.send("BADGE 2\n")
        elif c == "SPECMS" and len(w) == 2:
            self.spec_ms = int(w[1])
            self.send("OK\n")
        elif line == "RESTART":
            self.send("OK\n")
            self.restarted = True
            self.stop = True
        elif c == "BL" and len(w) == 3:
            self.backlight = (int(w[1]), int(w[2]))
            self.send("OK\n")
        elif c == "FREQ" and len(w) == 2:
            f = int(w[1])
            if 100 <= f <= 6000:
                self.freq = f
                self.send("OK\n")
            else:
                self.send("ERR command\n")
        elif line == "GAIN HARDWARE":
            self.gain_manual = None
            self.send("OK\n")
        elif c == "GAIN" and len(w) == 3 and w[1] == "MANUAL":
            self.gain_manual = max(0, min(66, int(w[2])))
            self.send("OK\n")
        elif line == "GAIN?":
            self.send("GAIN %s %d\n" % ("MANUAL" if self.gain_manual is not None else "HARDWARE",
                                         self.gain_index()))
        elif line == "LIMITS?":
            self.send('LIMITS {"gain":[0,66,1],"bandwidth":[12,54,1,0],'
                      '"rates":[80000000,40000000,16000000],"bits":[8,10]}\n')
        elif c == "BANDWIDTH" and len(w) == 2:
            self.bandwidth = int(w[1])
            self.send("OK\n")
        elif c == "DC" and len(w) == 2:
            self.dc = int(w[1])
            self.send("OK\n")
        elif line == "DC?":
            self.send("DC %d\n" % self.dc)
        elif line == "SPECINFO?":
            self.send('SPECINFO {"continuous":false,"transports":["USB","UART"],"profiles":[]}\n')
        elif c == "SPEC" and len(w) in (7, 8):
            ms, stride, units, det, rate, n = (int(x) for x in w[1:7])
            if rate not in RATES or n < 256 or n > 2048 or n & (n - 1) or stride != 1:
                self.send("ERR spec_args\n")
            else:
                self.spec(ms, det, rate, n)
        elif c in ("CAP16", "CAP20") and len(w) == 3:
            self.capture(int(w[1]), int(w[2]), 16 if c == "CAP16" else 20)
        elif line == "RELEASE":
            self.send("OK\n")
        else:
            self.send("ERR command\n")

    def run(self):
        if self.sdrd:
            self.send("SDRD 1\nSTATE starting\nSTATE ready\n")
        while not self.stop:
            try:
                r, _, _ = select.select([self.fd], [], [], 0.2)
            except (OSError, ValueError):
                return
            if not r:
                continue
            try:
                data = os.read(self.fd, 4096)
            except BlockingIOError:
                continue
            except OSError:
                return
            if not data:
                return
            if not self.answer:
                self.note("(ignored) " + data.decode(errors="replace").strip())
                continue
            self.inbuf += data
            while b"\n" in self.inbuf and not self.stop:
                line, self.inbuf = self.inbuf.split(b"\n", 1)
                self.command(line.decode(errors="replace").strip())


def serve_socket(path, sdrd, log):
    """Accept clients one at a time on a Unix socket, each a fresh C6."""
    if os.path.exists(path):
        os.unlink(path)
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(path)
    s.listen(4)
    while True:
        c, _ = s.accept()
        if log:                         # each connection's commands alone
            open(log, "w").close()
        FakeC6(c.fileno(), sdrd=sdrd, log=log).run()
        c.close()


def start_socket_thread(path, sdrd=True, log=None):
    t = threading.Thread(target=serve_socket, args=(path, sdrd, log), daemon=True)
    t.start()
    for _ in range(100):
        if os.path.exists(path):
            break
        time.sleep(0.01)
    return t


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--socket", required=True)
    ap.add_argument("--sdrd", action="store_true")
    ap.add_argument("--log")
    a = ap.parse_args()
    try:
        serve_socket(a.socket, a.sdrd, a.log)
    except KeyboardInterrupt:
        sys.exit(0)
