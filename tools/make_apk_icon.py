#!/usr/bin/env python3
"""Generates the KnightForge Remote launcher icon (192x192, xxxhdpi)."""
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "android", "KnightForgeRemote", "res", "mipmap-xxxhdpi", "ic_launcher.png")


def main():
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    size = 192
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    # Black rounded square with a thin white outline.
    d.rounded_rectangle((6, 6, size - 7, size - 7), radius=38, fill=(0, 0, 0, 255), outline=(255, 255, 255, 255), width=4)
    font = ImageFont.truetype(r"C:\Windows\Fonts\seguisym.ttf", 128)
    glyph = "\u265e"
    b = font.getbbox(glyph)
    w, h = b[2] - b[0], b[3] - b[1]
    d.text(((size - w) // 2 - b[0], (size - h) // 2 - b[1] + 4), glyph, font=font, fill=(255, 255, 255, 255))
    img.save(OUT)
    print("saved", OUT)


if __name__ == "__main__":
    main()
