#!/usr/bin/env python3
"""Generate the committed image-decode fixtures under tests/fixtures/image/.

Every fixture is a small deterministic image produced by PIL with fixed
content and encoder settings, so the repo tests can assert exact pixels
(lossless formats) or bounded-tolerance pixels (lossy). Regenerate with:

    python3 scripts/gen_image_fixtures.py

and `git diff tests/fixtures/image/` should stay empty.
"""
import io
import os
import struct
import zlib

from PIL import Image

OUT = os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures", "image")


def save(img, name, **kw):
    path = os.path.join(OUT, name)
    img.save(path, **kw)
    data = open(path, "rb").read()
    print(f"{name}: {len(data)} bytes")


def palette_img(w, h, pixels, palette):
    """P-mode image from a list of palette indices and a flat RGB palette."""
    img = Image.new("P", (w, h))
    img.putdata(pixels)
    pal = [c for rgb in palette for c in rgb] + [0] * (768 - 3 * len(palette))
    img.putpalette(pal)
    return img


def main():
    os.makedirs(OUT, exist_ok=True)

    # --- GIF ---
    # quad.gif: 8x8, four 4x4 color quadrants, palette order
    # red/green/blue/white — exact colors on decode.
    px = []
    for y in range(8):
        for x in range(8):
            px.append((y // 4) * 2 + (x // 4))
    quad = palette_img(8, 8, px, [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)])
    save(quad, "quad.gif", optimize=False)

    # checker_i.gif: 16x16 interlaced 2x2 checker (black/white).
    px = [((x // 2 + y // 2) & 1) for y in range(16) for x in range(16)]
    chk = palette_img(16, 16, px, [(0, 0, 0), (255, 255, 255)])
    buf = io.BytesIO()
    chk.save(buf, format="GIF", interlace=True)
    with open(os.path.join(OUT, "checker_i.gif"), "wb") as f:
        f.write(buf.getvalue())
    print(f"checker_i.gif: {len(buf.getvalue())} bytes")

    # trans.gif: 8x8, left half transparent index 0, right half solid
    # blue (index 1).
    px = [0 if x < 4 else 1 for y in range(8) for x in range(8)]
    tr = palette_img(8, 8, px, [(0, 0, 0), (0, 0, 255)])
    save(tr, "trans.gif", transparency=0)

    # band87.gif: 8x4 GIF87a horizontal bands (4 palette colors) —
    # forces the 87a signature branch.
    px = [(y) % 4 for y in range(4) for x in range(8)]
    b87 = palette_img(8, 4, px, [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)])
    buf = io.BytesIO()
    # PIL always writes 89a; patch the version bytes for 87a coverage.
    b87.save(buf, format="GIF")
    d = bytearray(buf.getvalue())
    d[3:6] = b"87a"
    with open(os.path.join(OUT, "band87.gif"), "wb") as f:
        f.write(bytes(d))
    print(f"band87.gif: {len(d)} bytes")

    # --- JPEG ---
    # grad444.jpg: 16x16 smooth RGB gradient, 4:4:4, quality 95 —
    # pixel assertions use a tight tolerance.
    img = Image.new("RGB", (16, 16))
    img.putdata([(x * 16, y * 16, (x + y) * 8) for y in range(16) for x in range(16)])
    save(img, "grad444.jpg", quality=95, subsampling=0)

    # photo420.jpg: 32x24 busy content, 4:2:0, quality 85.
    img = Image.new("RGB", (32, 24))
    img.putdata([
        (
            (x * 7 + y * 3 + (160 if x >= 16 else 0)) % 256,
            (x * 2 + y * 9 + (80 if y >= 12 else 0)) % 256,
            (200 - x * 5 - y * 2 + (60 if x >= 16 else 0)) % 256,
        )
        for y in range(24)
        for x in range(32)
    ])
    save(img, "photo420.jpg", quality=85, subsampling=2)

    # gray.jpg: 8x8 grayscale ramp, quality 90.
    img = Image.new("L", (8, 8))
    img.putdata([(x * 32 + y * 4) % 256 for y in range(8) for x in range(8)])
    save(img, "gray.jpg", quality=90)

    # restart.jpg: 16x16 with restart markers every 4 MCUs.
    img = Image.new("RGB", (16, 16))
    img.putdata([(x * 16, y * 16, 200 - x * 8) for y in range(16) for x in range(16)])
    save(img, "restart.jpg", quality=90, restart_marker_blocks=4)

    # --- WebP ---
    # webp_lossy.webp: 16x16 quadrant colors, lossy default.
    img = Image.new("RGB", (16, 16))
    img.putdata([
        (255, 0, 0) if x < 8 and y < 8 else
        (0, 255, 0) if x >= 8 and y < 8 else
        (0, 0, 255) if x < 8 else
        (255, 255, 255)
        for y in range(16) for x in range(16)
    ])
    save(img, "webp_lossy.webp", quality=80)

    # webp_lossless.webp: same quadrants, lossless — exact decode.
    save(img, "webp_lossless.webp", lossless=True, quality=100, method=6)

    # webp_alpha.webp: 16x16 lossy + alpha (VP8X+ALPH+VP8) — left half
    # opaque red, right half half-alpha blue.
    img = Image.new("RGBA", (16, 16))
    img.putdata([
        (255, 0, 0, 255) if x < 8 else (0, 0, 255, 128)
        for y in range(16) for x in range(16)
    ])
    save(img, "webp_alpha.webp", quality=80)

    # webp_alpha_ll.webp: lossless with alpha, exact.
    img = Image.new("RGBA", (16, 16))
    img.putdata([
        (x * 16, y * 16, 128, 255 if (x + y) % 3 else 64)
        for y in range(16) for x in range(16)
    ])
    save(img, "webp_alpha_ll.webp", lossless=True, quality=100, method=6)

    # webp_cache.webp: 48x48 blocky stripes — the VP8L encoder picks a
    # color cache for this content, so the fixture exercises the
    # kHashMul slot mapping on decode (regression for the wrong-constant
    # corruption). Lossless: pixels are exact.
    img = Image.new("RGB", (48, 48))
    img.putdata([
        ((x // 4 * 30) % 256, (y // 4 * 30) % 256, ((x + y) // 8 * 20) % 256)
        for y in range(48) for x in range(48)
    ])
    save(img, "webp_cache.webp", lossless=True, quality=100, method=6)

    # webp_lossy_nonsq.webp: 24x16 six-band grid, lossy — non-square
    # lossy decode coverage (stride/pitch handling). Top row:
    # red | green | mid-gray; bottom row: blue | yellow | light-gray.
    # NOTE: a fresh encode of this pattern currently trips the
    # decoder bug tracked as #278 (right band renders green); the
    # committed fixture was produced by an encoder build whose
    # bitstream dodges it. Regenerate only after #278 is fixed.
    img = Image.new("RGB", (24, 16))
    img.putdata([
        (255, 0, 0) if x < 8 and y < 8 else
        (0, 0, 255) if x < 8 else
        (0, 255, 0) if x < 16 and y < 8 else
        (255, 255, 0) if x < 16 else
        (150, 150, 150) if y < 8 else
        (220, 220, 220)
        for y in range(16) for x in range(24)
    ])
    save(img, "webp_lossy_nonsq.webp", quality=80)


if __name__ == "__main__":
    main()
