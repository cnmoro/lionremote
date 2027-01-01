#!/usr/bin/env python3
"""Asks a server for a list of desktop sizes, like the window of a viewer does.

  resize.py <host> <port> <width>x<height>...

It needs a server with the security type None. Fails if the desktop doesn't
get one of the sizes, or if there is no picture after that.
"""

import socket
import struct
import sys
import time

EXTENDED_DESKTOP_SIZE = -308


class Client:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), 30)
        self.sock.settimeout(60)
        self.read(12)
        self.sock.sendall(b"RFB 003.008\n")
        types = self.read(self.read(1)[0])
        assert 1 in types, types
        self.sock.sendall(b"\x01")
        assert self.read(4) == b"\0\0\0\0"
        self.sock.sendall(b"\x01")
        self.size = struct.unpack(">HH", self.read(4))
        pixel_format = self.read(16)
        self.bytes = pixel_format[0] // 8
        self.read(struct.unpack(">I", self.read(4))[0])
        self.screens = None
        self.result = None
        self.sock.sendall(struct.pack(">BBHii", 2, 0, 2, 0,
                                      EXTENDED_DESKTOP_SIZE))

    def read(self, length):
        data = b""
        while len(data) < length:
            part = self.sock.recv(min(length - len(data), 1 << 20))
            if not part:
                raise EOFError("The server closed the connection")
            data += part
        return data

    def request(self, incremental):
        self.sock.sendall(struct.pack(">BBHHHH", 3, incremental, 0, 0,
                                      *self.size))

    def message(self):
        """Reads a message, and returns how many pixels were in it"""
        kind = self.read(1)[0]
        pixels = 0
        if kind == 0:
            count = struct.unpack(">xH", self.read(3))[0]
            for _ in range(count):
                x, y, w, h, encoding = struct.unpack(">HHHHi", self.read(12))
                if encoding == EXTENDED_DESKTOP_SIZE:
                    screens = self.read(4)[0]
                    self.screens = self.read(16 * screens)
                    self.size = (w, h)
                    if x == 1:
                        self.result = y
                else:
                    assert encoding == 0, encoding
                    self.read(w * h * self.bytes)
                    pixels += w * h
            # An update is the answer to a request, whatever is in it
            self.request(1)
        elif kind == 3:
            self.read(struct.unpack(">3xI", self.read(7))[0])
        elif kind != 2:
            raise ValueError("Unexpected message %d" % kind)
        return pixels

    def resize(self, width, height):
        self.result = None
        self.sock.sendall(struct.pack(">BBHHBB", 251, 0, width, height, 1, 0) +
                          self.screens[:4] +
                          struct.pack(">HHHHI", 0, 0, width, height, 0))
        while self.result is None:
            self.message()
        return self.result


def main():
    client = Client(sys.argv[1], int(sys.argv[2]))
    client.request(0)
    while client.screens is None:
        client.message()
    print("The desktop has %dx%d pixels" % client.size)

    failed = False
    for size in sys.argv[3:]:
        width, height = map(int, size.split("x"))
        start = time.time()
        result = client.resize(width, height)
        taken = time.time() - start
        ok = result == 0 and client.size == (width, height)
        if ok:
            client.request(0)
            pixels = 0
            while pixels < width * height and client.size == (width, height):
                pixels += client.message()
            ok = client.size == (width, height)
        print("%s: result %d, %dx%d, %.1f s%s" %
              ((size, result) + client.size + (taken, "" if ok else " FAILED")),
              flush=True)
        failed = failed or not ok
    sys.exit(failed)


if __name__ == "__main__":
    main()
