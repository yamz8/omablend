#!/usr/bin/env python3
"""Bake the studio image that lights the material preview and the render
into src/studio.ktx.

Qt Quick 3D prefilters a light probe on the GPU every time a window first
draws one: a cube map of at least 512 pixels a side, 1024 samples a pixel,
which took 1.3 s of every render on the machine it was measured on. A KTX
file that Qt's own baker made is used as it is, so the image is baked once,
here, and shipped.

The image is StudioProbe::radiance() in src/studioprobe.cpp, repeated below;
viewport_tests checks that the shipped file still matches it, so change both
and run this again. Baking needs balsam (Qt Quick 3D's asset tool) and a GPU:
balsam prefilters on the GPU and fails with no display, which is why this is
not a build step. Its cube is 512 a side; each level is then halved, as the
image is far smoother than that and a quarter of the size looks the same.

    DISPLAY=:0 tools/bake-studio-probe.py
"""
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile

WIDTH, HEIGHT = 128, 64
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTPUT = os.path.join(ROOT, "src", "studio.ktx")


def mix(a, b, t):
    return [x + (y - x) * t for x, y in zip(a, b)]


def smoothstep(low, high, x):
    t = min(max((x - low) / (high - low), 0.0), 1.0)
    return t * t * (3 - 2 * t)


def normalized(v):
    length = math.sqrt(sum(x * x for x in v))
    return [x / length for x in v]


def lobe(direction, middle, inner, outer):
    along = sum(a * b for a, b in zip(direction, normalized(middle)))
    return smoothstep(math.cos(math.radians(outer)), math.cos(math.radians(inner)), along)


def radiance(direction):
    """StudioProbe::radiance(), in linear RGB."""
    up = direction[1]
    if up >= 0:
        light = mix([0.45, 0.45, 0.46], [0.30, 0.31, 0.33], up ** 0.6)
    else:
        light = mix([0.16, 0.16, 0.16], [0.04, 0.04, 0.045], (-up) ** 0.5)
    key = lobe(direction, [0.5, 0.8, 0.6], 6, 28)
    fill = lobe(direction, [-0.7, 0.3, -0.6], 10, 45)
    return [light[0] + 7.0 * key + 0.9 * fill, light[1] + 6.7 * key + 0.95 * fill,
            light[2] + 6.3 * key + 1.0 * fill]


def rgbe(colour):
    largest = max(colour)
    if largest < 1e-32:
        return bytes(4)
    exponent = math.frexp(largest)[1]
    scale = 256.0 / 2 ** exponent
    return bytes([min(255, int(c * scale)) for c in colour] + [exponent + 128])


def write_hdr(path):
    """The equirectangular image as a Radiance HDR, top row (straight up) first."""
    with open(path, "wb") as out:
        out.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n" % (HEIGHT, WIDTH))
        for row in range(HEIGHT):
            y = HEIGHT - 1 - row
            up = ((y + 0.5) / HEIGHT - 0.5) * math.pi
            for x in range(WIDTH):
                around = (x + 0.5) / WIDTH * 2 * math.pi
                direction = [math.cos(up) * math.sin(around), math.sin(up), math.cos(up) * math.cos(around)]
                out.write(rgbe(radiance(direction)))


def halve(source, target):
    """Every face of every level of a KTX 1 cube map of RGBA16F, half as wide,
    each pixel the mean of four; the level count and the baker's key stay."""
    data = open(source, "rb").read()
    header = list(struct.unpack("<13I", data[12:64]))
    width, faces, levels, kv_length = header[6], header[10], header[11], header[12]
    if header[4] != 0x881A or faces != 6:
        sys.exit("balsam made something other than an RGBA16F cube map")
    header[6] = header[7] = width // 2
    out = bytearray(data[:12]) + struct.pack("<13I", *header) + data[64:64 + kv_length]
    at = 64 + kv_length
    for level in range(levels):
        size = struct.unpack("<I", data[at:at + 4])[0]
        at += 4
        side = max(1, width >> level)
        small = max(1, side // 2)
        step = side // small
        images = []
        for _ in range(faces):
            values = struct.unpack("<%de" % (side * side * 4), data[at:at + size])
            at += size + (-size) % 4
            result = []
            for y in range(small):
                for x in range(small):
                    total = [0.0] * 4
                    for yy in range(y * step, y * step + step):
                        for xx in range(x * step, x * step + step):
                            i = (yy * side + xx) * 4
                            for c in range(4):
                                total[c] += values[i + c]
                    result += [t / (step * step) for t in total]
            images.append(struct.pack("<%de" % len(result), *result))
        out += struct.pack("<I", len(images[0]))
        for image in images:
            out += image + bytes((-len(image)) % 4)
    with open(target, "wb") as f:
        f.write(out)


def main():
    balsam = shutil.which("balsam") or "/usr/lib/qt6/bin/balsam"
    with tempfile.TemporaryDirectory() as folder:
        hdr = os.path.join(folder, "studio.hdr")
        write_hdr(hdr)
        subprocess.run([balsam, "-o", folder, hdr], check=True)
        baked = os.path.join(folder, "studio.ktx")
        if not os.path.exists(baked) or os.path.getsize(baked) == 0:
            sys.exit("balsam baked nothing: it needs a GPU, so run this with a display")
        halve(baked, OUTPUT)
    print("Wrote", OUTPUT)


if __name__ == "__main__":
    main()
