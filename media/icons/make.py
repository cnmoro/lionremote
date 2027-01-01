#!/usr/bin/env python3
"""Makes every icon of the programs from the two drawings in this directory.

The results are in the repository, so this is only for changing the icon. Needs
rsvg-convert and Pillow.
"""
import io
import struct
import subprocess
from pathlib import Path

from PIL import Image, ImageDraw, ImageOps

HERE = Path(__file__).resolve().parent
WIN = HERE.parent.parent / "win"


def draw(size):
    # The details of the large drawing are lost below 32 pixels
    name = "lionremote-small.svg" if size < 32 else "lionremote.svg"
    png = subprocess.check_output(["rsvg-convert", "-w", str(size), str(HERE / name)])
    return Image.open(io.BytesIO(png)).convert("RGBA")


def connected(image):
    """A green dot in the corner"""
    scale = 8
    size = image.width * scale
    dot = Image.new("RGBA", (size, size))
    pen = ImageDraw.Draw(dot)
    pen.ellipse((size * .50, size * .50, size - 1, size - 1), fill="#ffffff")
    pen.ellipse((size * .56, size * .56, size * .94, size * .94), fill="#1fbf5b")
    return Image.alpha_composite(image, dot.resize(image.size, Image.LANCZOS))


def disabled(image):
    grey = ImageOps.grayscale(image.convert("RGB")).convert("RGBA")
    grey.putalpha(image.getchannel("A"))
    return grey


def ico(path, change=lambda image: image):
    entries = []
    for size in (16, 20, 24, 32, 40, 48, 64, 128, 256):
        image = change(draw(size))
        if size == 256:
            out = io.BytesIO()
            image.save(out, "PNG", optimize=True)
            data = out.getvalue()
        else:
            # Bitmaps, as not every program reads small icons that are PNG
            r, g, b, a = image.transpose(Image.FLIP_TOP_BOTTOM).split()
            mask = bytes((size + 31) // 32 * 4 * size)
            pixels = Image.merge("RGBA", (b, g, r, a)).tobytes()
            data = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0,
                               len(pixels) + len(mask), 0, 0, 0, 0) + pixels + mask
        entries.append((size, data))
    offset = 6 + 16 * len(entries)
    head = struct.pack("<HHH", 0, 1, len(entries))
    for size, data in entries:
        head += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32,
                            len(data), offset)
        offset += len(data)
    path.write_bytes(head + b"".join(data for _, data in entries))


def icns(path):
    """macOS wants a margin around the tile"""
    entries = b""
    for kind, size in ((b"icp4", 16), (b"icp5", 32), (b"ic07", 128), (b"ic08", 256),
                       (b"ic09", 512), (b"ic10", 1024), (b"ic11", 32), (b"ic12", 64),
                       (b"ic13", 256), (b"ic14", 512)):
        tile = draw(round(size * 824 / 1024 / 2) * 2)
        image = Image.new("RGBA", (size, size))
        image.paste(tile, ((size - tile.width) // 2,) * 2)
        out = io.BytesIO()
        image.save(out, "PNG", optimize=True)
        entries += kind + struct.pack(">I", 8 + out.tell()) + out.getvalue()
    path.write_bytes(b"icns" + struct.pack(">I", 8 + len(entries)) + entries)


for size in (16, 22, 24, 32, 48, 64, 128, 256):
    draw(size).save(HERE / f"lionremote_{size}.png", optimize=True)
ico(HERE / "lionremote.ico")
icns(HERE / "lionremote.icns")

ico(WIN / "winvnc/winvnc.ico")
ico(WIN / "vncconfig/vncconfig.ico")
ico(WIN / "winvnc/connected.ico", connected)
ico(WIN / "winvnc/icon_dis.ico", disabled)
ico(WIN / "winvnc/connecte.ico", lambda image: connected(disabled(image)))

# The dialogs show a bitmap, which has no transparency
about = Image.new("RGBA", (48, 48), "#f0f0f0")
about.alpha_composite(draw(48))
about.convert("RGB").save(WIN / "winvnc/winvnc.bmp")
