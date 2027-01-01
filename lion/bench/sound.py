#!/usr/bin/env python3
"""Checks the sound that a server sends.

  sound.py tone <file.wav> <seconds>     makes a tone, 440 Hz left and 660 Hz right
  sound.py hear <port> <seconds>         listens on 127.0.0.1 without a password

What is heard should be that tone, and nothing else. Exits with 1 if it isn't.
"""
import math
import socket
import struct
import sys
import time
import wave

RATE = 48000
PITCH = (440, 660)


def tone(path, seconds):
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(
            struct.pack("<hh", *(int(9000 * math.sin(i * p * 2 * math.pi / RATE))
                                 for p in PITCH))
            for i in range(int(seconds * RATE))))


def listen(port, seconds):
    s = socket.create_connection(("127.0.0.1", port))

    def read(n):
        data = b""
        while len(data) < n:
            part = s.recv(n - len(data))
            if not part:
                raise EOFError("the server closed the connection")
            data += part
        return data

    read(12)
    s.sendall(b"RFB 003.008\n")
    read(read(1)[0])
    s.sendall(b"\x01")
    read(4)
    s.sendall(b"\x01")
    width, height = struct.unpack(">HH", read(4))
    size = read(16)[0] // 8
    read(struct.unpack(">I", read(4))[0])
    # Raw pixels, and the sound of QEMU
    s.sendall(struct.pack(">BBHii", 2, 0, 2, 0, -259))
    s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, width, height))

    sound = []
    end = time.time() + seconds
    while time.time() < end:
        s.settimeout(0.2)
        try:
            kind = s.recv(1)
        except socket.timeout:
            continue
        s.settimeout(10)
        if kind == b"\x00":
            for _ in range(struct.unpack(">xH", read(3))[0]):
                _, _, w, h, encoding = struct.unpack(">HHHHi", read(12))
                if encoding == -259:
                    s.sendall(struct.pack(">BBHBBI", 255, 1, 2, 3, 2, RATE))
                    s.sendall(struct.pack(">BBH", 255, 1, 0))
                elif encoding == 0:
                    read(w * h * size)
                else:
                    raise ValueError("encoding %d" % encoding)
        elif kind == b"\xff":
            if struct.unpack(">BH", read(3))[1] == 2:
                sound.append(read(struct.unpack(">I", read(4))[0]))
        elif kind != b"\x02":
            raise ValueError("message %r" % kind)
    return b"".join(sound)


def check(data):
    values = struct.unpack("<%dh" % (len(data) // 2), data)
    good = True
    for side, pitch in enumerate(PITCH):
        v = values[side::2]
        loud = [i for i, x in enumerate(v) if abs(x) > 100]
        if not loud:
            print("side %d: silence" % side)
            good = False
            continue
        v = v[loud[0]:loud[-1] + 1]
        ups = [i - v[i] / (v[i + 1] - v[i])
               for i in range(len(v) - 1) if v[i] <= 0 < v[i + 1]]
        if len(ups) < 100:
            print("side %d: only a click" % side)
            good = False
            continue
        found = RATE * (len(ups) - 1) / (ups[-1] - ups[0])
        odd = sum(abs(b - a - RATE / pitch) > 3 for a, b in zip(ups, ups[1:]))
        print("side %d: %.2f s, %.1f Hz, peak %d, %d breaks" %
              (side, len(v) / RATE, found, max(v), odd))
        good = good and abs(found - pitch) < 2 and odd == 0
    return good


if sys.argv[1] == "tone":
    tone(sys.argv[2], float(sys.argv[3]))
else:
    sys.exit(0 if check(listen(int(sys.argv[2]), float(sys.argv[3]))) else 1)
