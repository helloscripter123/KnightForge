#!/usr/bin/env python3
"""Renders the KnightForge boot splash (640x1136) used by the host while iOS
boots: a pure black screen, a white Apple logo, and below it the KnightForge
logo (white knight silhouette + "KnightForge" wordmark) set in SF UI Display.
The live "Загрузка iOS…" caption is drawn by the host on top of this bitmap."""
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, "run", "assets")
FONTS = os.path.join(ASSETS, "fonts")
W, H = 640, 1136


def find_font(*candidates):
    for c in candidates:
        if os.path.exists(c):
            return c
    raise FileNotFoundError(candidates)


def main():
    img = Image.new("RGB", (W, H), (0, 0, 0))
    d = ImageDraw.Draw(img)
    white = (255, 255, 255)

    apple_font = ImageFont.truetype(os.path.join(FONTS, "SFUIDisplay.ttf"), 150)
    knight_font = ImageFont.truetype(
        find_font(r"C:\Windows\Fonts\seguisym.ttf", r"C:\Windows\Fonts\segoeui.ttf"), 150)
    word_font = ImageFont.truetype(os.path.join(FONTS, "SFUIDisplay.ttf"), 72)
    try:
        word_font.set_variation_by_name("Semibold")
    except Exception:
        pass

    def bbox(f, text):
        return f.getbbox(text)

    # Apple logo (U+F8FF, present in SF UI Display) centred in the upper half.
    ab = bbox(apple_font, "\uf8ff")
    aw, ah = ab[2] - ab[0], ab[3] - ab[1]
    d.text(((W - aw) // 2 - ab[0], 366 - ah // 2 - ab[1]), "\uf8ff", font=apple_font, fill=white)

    # KnightForge lockup: white knight silhouette + wordmark, centred below.
    knight = "\u265e"
    kb = bbox(knight_font, knight)
    kw, kh = kb[2] - kb[0], kb[3] - kb[1]
    wb = bbox(word_font, "KnightForge")
    ww, wh = wb[2] - wb[0], wb[3] - wb[1]
    gap = 26
    total = kw + gap + ww
    x0 = (W - total) // 2
    cy = 620
    d.text((x0 - kb[0], cy - kh // 2 - kb[1]), knight, font=knight_font, fill=white)
    d.text((x0 + kw + gap - wb[0], cy - wh // 2 - wb[1]), "KnightForge", font=word_font, fill=white)

    out = os.path.join(ASSETS, "knightforge-splash.bmp")
    img.save(out)
    prev_dir = os.path.join(ROOT, "temp", "splash")
    os.makedirs(prev_dir, exist_ok=True)
    img.save(os.path.join(prev_dir, "knightforge-splash.png"))
    print("saved", out, img.size)


if __name__ == "__main__":
    main()
