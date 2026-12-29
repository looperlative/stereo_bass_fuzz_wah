#!/usr/bin/env python3
# Copyright (C) 2026 Robert Amstadt
# SPDX-License-Identifier: GPL-3.0-only
"""Render the screenshot and thumbnail for the pedal.

Writes screenshot-stereo-bass-fuzz-wah.png and thumbnail-stereo-bass-fuzz-wah.png.

The live pedal UI is drawn by the browser from stylesheet-stereo-bass-fuzz-wah.css - these
PNGs are only what mod-ui shows in the plugin browser and the pedalboard
constructor, which cannot run CSS. They are generated rather than hand-drawn so
the geometry below can be kept in step with the stylesheet by editing one place.

If modgui:screenshot / modgui:thumbnail are missing, mod-ui falls back to its own
default pedal image (webserver.py, EffectImage.parse_url_path) - so a stale image
here is a cosmetic bug, never a broken plugin.

    python3 tools/make-modgui-images.py

Needs Pillow on the HOST only; nothing generated here is built or run on device.
"""

import math
import os
import sys

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:
    sys.exit("Pillow is required: pip install --user Pillow")

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(HERE, "modgui")

# Geometry mirrors stylesheet-stereo-bass-fuzz-wah.css. Supersampled and downscaled at the
# end, because PIL has no antialiased primitives.
SS = 4
W, H = 230, 664

# Purple, matching the CSS body gradient stops.
BODY_TOP = (0x7A, 0x2F, 0x86)
BODY_MID = (0x51, 0x20, 0x5F)
BODY_BOT = (0x2A, 0x10, 0x36)

SCREW = (0x14, 0x06, 0x1A)
SHADOW = (0x22, 0x0A, 0x2C)
KNOB_DARK = (0x62, 0x5A, 0x4C)
KNOB_LIGHT = (0xF2, 0xED, 0xE6)
POINTER = (0x1A, 0x12, 0x0A)
LABEL = (0xEE, 0xDC, 0xF2)

VALUE = (0xC4, 0xA2, 0xCC)

# Rows of (label, value, 0..1), at the TTL defaults.
KNOBS = (
    (("FUZZ", "50 %", 0.5), ("GATE", "-60 dB", 0.333)),
    (("POSITION", "20 %", 0.2), ("AUTO", "60 %", 0.8), ("SENSE", "50 %", 0.5)),
    (("DECAY", "400 ms", 0.564), ("PEAK", "50 %", 0.5), ("LOWS", "80 %", 0.8)),
    (("MIX", "100 %", 1.0), ("LEVEL", "0 dB", 0.625)),
)
KNOB_R = 27
KNOB_PITCH = 70
KNOB_Y = 53
KNOB_ROW = 94


def lerp(a, b, t):
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def body_gradient(draw, w, h):
    """Vertical three-stop gradient, matching the CSS 0% / 46% / 100% stops."""
    for y in range(h):
        t = y / (h - 1)
        if t < 0.46:
            colour = lerp(BODY_TOP, BODY_MID, t / 0.46)
        else:
            colour = lerp(BODY_MID, BODY_BOT, (t - 0.46) / 0.54)
        draw.line([(0, y), (w, y)], fill=colour)


def rounded_mask(w, h, radius):
    mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w - 1, h - 1], radius, fill=255)
    return mask


def font(size, bold=False):
    """Best-effort system font. Falls back to PIL's bitmap font, which is ugly
    but keeps the script working on a machine with no DejaVu installed."""
    names = (
        ["DejaVuSans-Bold.ttf", "LiberationSans-Bold.ttf"]
        if bold
        else ["DejaVuSans.ttf", "LiberationSans-Regular.ttf"]
    )
    for name in names:
        for root in ("/usr/share/fonts/truetype/dejavu", "/usr/share/fonts/truetype/liberation",
                     "/usr/share/fonts/TTF", "/usr/share/fonts"):
            path = os.path.join(root, name)
            if os.path.exists(path):
                return ImageFont.truetype(path, size)
    try:
        return ImageFont.truetype(names[0], size)
    except OSError:
        return ImageFont.load_default()


def centred(draw, y, text, fnt, fill, w):
    box = draw.textbbox((0, 0), text, font=fnt)
    draw.text(((w - (box[2] - box[0])) / 2 - box[0], y), text, font=fnt, fill=fill)


def knob(draw, cx, cy, r, angle_deg):
    """Chrome cap with a pointer, matching .mod-knob-image + .mod-knob-pointer."""
    # Drop shadow, then the cap as a light-to-dark vertical ramp of arcs.
    draw.ellipse([cx - r, cy - r + 2 * SS, cx + r, cy + r + 2 * SS], fill=SHADOW)
    for i in range(r, 0, -1):
        t = 1 - (i / r)
        draw.ellipse(
            [cx - i, cy - i, cx + i, cy + i],
            fill=lerp(KNOB_DARK, KNOB_LIGHT, t ** 0.7),
        )

    theta = math.radians(angle_deg - 90)
    x0 = cx + math.cos(theta) * (r * 0.30)
    y0 = cy + math.sin(theta) * (r * 0.30)
    x1 = cx + math.cos(theta) * (r * 0.82)
    y1 = cy + math.sin(theta) * (r * 0.82)
    draw.line([(x0, y0), (x1, y1)], fill=POINTER, width=max(1, round(3 * SS / 2)))


def centred_at(draw, cx, y, text, fnt, fill):
    box = draw.textbbox((0, 0), text, font=fnt)
    draw.text((cx - (box[0] + box[2]) / 2, y), text, font=fnt, fill=fill)


def render(label):
    w, h = W * SS, H * SS
    img = Image.new("RGB", (w, h), BODY_BOT)
    draw = ImageDraw.Draw(img)

    body_gradient(draw, w, h)

    # Corner screws
    for x in (18 * SS, w - 18 * SS):
        for y in (16 * SS, h - 16 * SS):
            draw.ellipse([x - 4 * SS, y - 4 * SS, x + 4 * SS, y + 4 * SS], fill=SCREW)

    for row, knobs in enumerate(KNOBS):
        y = KNOB_Y + row * KNOB_ROW
        for col, (title, value, frac) in enumerate(knobs):
            x = W / 2 + (col - (len(knobs) - 1) / 2) * KNOB_PITCH
            knob(draw, x * SS, y * SS, KNOB_R * SS, -135 + 270 * frac)
            centred_at(draw, x * SS, (y + 32) * SS, title, font(9 * SS, bold=True), LABEL)
            centred_at(draw, x * SS, (y + 45) * SS, value, font(10 * SS), VALUE)

    # Brand plate. Unspaced: "LOOPERLATIVE" is twelve characters, and tracking it
    # the way a six-character brand can be would overrun a 230px pedal.
    brand = font(15 * SS, bold=True)
    text = "LOOPERLATIVE"
    box = draw.textbbox((0, 0), text, font=brand)
    tw, th = box[2] - box[0], box[3] - box[1]
    bx, by = (w - tw) / 2, 438 * SS
    draw.rounded_rectangle(
        [bx - 11 * SS, by - 5 * SS, bx + tw + 11 * SS, by + th + 8 * SS],
        9 * SS, outline=(0xAE, 0x84, 0xB8), width=2 * SS,
    )
    draw.text((bx - box[0], by - box[1]), text, font=brand, fill=(0xE2, 0xC8, 0xE8))

    # Bypass light, lit
    draw.ellipse([w / 2 - 7 * SS, 477 * SS, w / 2 + 7 * SS, 491 * SS], fill=(0xE8, 0x3B, 0x3B))
    draw.ellipse([w / 2 - 3 * SS, 480 * SS, w / 2 + 3 * SS, 486 * SS], fill=(0xFF, 0xB0, 0xB0))

    # Footswitch: CSS puts it at bottom:92px, height 66, so its centre is
    # H - 92 - 33.
    fx, fy, fr = w / 2, (H - 92 - 33) * SS, 33 * SS
    draw.ellipse([fx - fr, fy - fr, fx + fr, fy + fr], fill=(0x16, 0x10, 0x12))
    draw.ellipse([fx - fr + 5 * SS, fy - fr + 4 * SS, fx + fr - 5 * SS, fy + fr - 6 * SS],
                 fill=(0x9E, 0x96, 0x96))
    draw.ellipse([fx - fr + 11 * SS, fy - fr + 9 * SS, fx + fr - 11 * SS, fy + fr - 13 * SS],
                 fill=(0xD6, 0xCE, 0xCE))

    centred(draw, 604 * SS, label, font(18 * SS), (0xF7, 0xF3, 0xEF), w)

    img = img.resize((W, H), Image.LANCZOS)
    img = img.convert("RGBA")
    img.putalpha(rounded_mask(W, H, 16))
    return img


# slug -> the name drawn on the pedal. The slug matches the filenames in
# modgui.ttl; change one, change both.
VARIANTS = (
    ("stereo-bass-fuzz-wah", "Stereo Bass Fuzz Wah"),
)


def main():
    os.makedirs(OUT, exist_ok=True)

    for slug, label in VARIANTS:
        shot = render(label)

        screenshot = os.path.join(OUT, "screenshot-%s.png" % slug)
        thumbnail = os.path.join(OUT, "thumbnail-%s.png" % slug)

        shot.save(screenshot)
        # 64px tall, same aspect - the size mod-ui's own default thumbnail uses.
        shot.resize((round(W * 64 / H), 64), Image.LANCZOS).save(thumbnail)

        for path in (screenshot, thumbnail):
            print("  wrote %s (%d bytes)"
                  % (os.path.relpath(path, HERE), os.path.getsize(path)))


if __name__ == "__main__":
    main()
