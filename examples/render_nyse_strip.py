#!/usr/bin/env python3
"""Render one NYSE strip for the host tape kind.

The strip is width x 64 RGB888. The host scrolls it. A second image is the
replacement AAPL price, same font, to send with timebox_patch_region while
the tape is already moving.
"""

import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HEIGHT = 64
AMBER = (255, 170, 0)
GREEN = (0, 230, 60)
RED = (255, 40, 40)
DIM = (90, 55, 0)
WHITE = (230, 230, 230)
FONT_PATH = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"


def crisp(img):
    px = img.load()
    for y in range(img.height):
        for x in range(img.width):
            r, g, b = px[x, y]
            m = max(r, g, b)
            if m <= 110:
                px[x, y] = (0, 0, 0)
            elif m < 255:
                k = 255 / m
                px[x, y] = tuple(min(255, int(c * k)) for c in (r, g, b))
    return img


def rails(draw, width):
    for x in range(0, width, 4):
        draw.point((x, 3), fill=DIM)
        draw.point((x + 2, HEIGHT - 4), fill=DIM)
    draw.line([(0, 6), (width, 6)], fill=DIM)
    draw.line([(0, HEIGHT - 7), (width, HEIGHT - 7)], fill=DIM)


def segments(quotes):
    out = []
    for quote in quotes:
        up = quote["pct"] >= 0
        out.append((quote["sym"] + " ", AMBER))
        out.append((f"{quote['price']:.2f} ", WHITE))
        arrow = "▲" if up else "▼"
        out.append((arrow + f"{abs(quote['pct']):.1f}%", GREEN if up else RED))
        out.append(("    ", AMBER))
    return out


def main():
    root = Path(__file__).resolve().parent
    quotes = json.loads((root / "nyse_quotes.json").read_text())
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("/tmp/nyse")
    out_dir.mkdir(parents=True, exist_ok=True)
    font = ImageFont.truetype(FONT_PATH, 22)
    ascent, descent = font.getmetrics()
    # Full em box. A tight textbbox drops the bearing above the ink and, once
    # the new string is drawn at y=0 inside that short box, clips the baseline
    # where the decimal point and the bottoms of 2 and 0 sit.
    cell_h = ascent + descent
    text_y = 18
    measure = ImageDraw.Draw(Image.new("RGB", (1, 1)))
    segs = segments(quotes)
    text_w = sum(int(measure.textlength(text, font=font)) for text, _ in segs)
    # A blank window at each end so the loop seam is a gap, not a cut glyph.
    lead = 320
    width = text_w + lead * 2
    tape = Image.new("RGB", (width, HEIGHT))
    draw = ImageDraw.Draw(tape)
    draw.fontmode = "1"
    rails(draw, width)
    x = lead
    price_x = None
    old_price = None
    for text, color in segs:
        span = int(measure.textlength(text, font=font))
        if price_x is None and text[0].isdigit():
            price_x = x
            old_price = text.rstrip()
        draw.text((x, text_y), text, font=font, fill=color)
        x += span
    crisp(tape)

    new_price = "361.20"
    old_w = int(measure.textlength(old_price, font=font))
    new_w = int(measure.textlength(new_price, font=font))
    # Union of the two glyph boxes, same origin and baseline as the strip.
    patch_w = max(old_w, new_w)
    patch = Image.new("RGB", (patch_w, cell_h))
    patch_draw = ImageDraw.Draw(patch)
    patch_draw.fontmode = "1"
    patch_draw.text((0, 0), new_price, font=font, fill=GREEN)
    crisp(patch)
    left, top = price_x, text_y

    tape.save(out_dir / "strip.png")
    patch.save(out_dir / "patch.png")
    (out_dir / "strip.rgb").write_bytes(tape.tobytes())
    (out_dir / "patch.rgb").write_bytes(patch.tobytes())
    meta = {
        "width": width,
        "height": HEIGHT,
        "x": left,
        "y": top,
        "w": patch_w,
        "h": cell_h,
        "old_price": f"{quotes[0]['price']:.2f}",
        "new_price": new_price,
        "symbol": quotes[0]["sym"],
    }
    (out_dir / "meta.json").write_text(json.dumps(meta, indent=2) + "\n")
    print(json.dumps(meta))


if __name__ == "__main__":
    main()
