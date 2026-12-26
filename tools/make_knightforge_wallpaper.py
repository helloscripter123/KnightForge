#!/usr/bin/env python3
"""Renders the KnightForge boot wallpaper (640x1136) used by the host while iOS
boots: forged-steel backdrop, forge glow and embers, shield + sword crest, and
the "KnightForge" wordmark set in the iPhone's own SF UI Display font extracted
from the 10.3.4 rootfs (run/assets/fonts/SFUIDisplay.ttf, SFUIText.ttf)."""
import math
import os
import random
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont, ImageOps

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASSETS = os.path.join(ROOT, "run", "assets")
FONTS = os.path.join(ASSETS, "fonts")
W, H = 640, 1136
S = 3  # supersampling for the crest and typography


def font(name, size, variation=None):
    f = ImageFont.truetype(os.path.join(FONTS, name), size)
    if variation:
        try:
            f.set_variation_by_name(variation)
        except Exception:
            pass
    return f


def cubic(p0, p1, p2, p3, n=24):
    out = []
    for i in range(n + 1):
        t = i / n
        mt = 1 - t
        x = mt**3 * p0[0] + 3 * mt * mt * t * p1[0] + 3 * mt * t * t * p2[0] + t**3 * p3[0]
        y = mt**3 * p0[1] + 3 * mt * mt * t * p1[1] + 3 * mt * t * t * p2[1] + t**3 * p3[1]
        out.append((x, y))
    return out


def radial(size, inner=0, power=1.0):
    """True radial falloff: 255 at the centre, smoothly 0 at the circle's edge
    (PIL's radial_gradient is not zero on the square's edges, which leaves seams)."""
    n = 256
    g = Image.new("L", (n, n), 0)
    px = g.load()
    c = (n - 1) / 2.0
    for y in range(n):
        for x in range(n):
            dist = math.hypot(x - c, y - c) / c
            v = max(0.0, 1.0 - dist)
            px[x, y] = int(255 * (v ** power))
    return g.resize((size, size), Image.LANCZOS)


def screen_layer(base, color, mask):
    layer = Image.new("RGB", base.size, color)
    black = Image.new("RGB", base.size, (0, 0, 0))
    glow = Image.composite(layer, black, mask)
    return ImageChops.screen(base, glow)


def build_background():
    # Vertical forged-steel gradient: graphite top, cool mid, near-black base.
    grad = Image.new("RGB", (1, 256))
    px = grad.load()
    stops = [(0.0, (8, 10, 14)), (0.42, (17, 21, 28)), (0.72, (13, 15, 20)), (1.0, (4, 5, 7))]
    for y in range(256):
        t = y / 255.0
        for i in range(len(stops) - 1):
            a, ca = stops[i]
            b, cb = stops[i + 1]
            if a <= t <= b:
                k = (t - a) / (b - a)
                k = k * k * (3 - 2 * k)
                px[0, y] = tuple(int(ca[j] + (cb[j] - ca[j]) * k) for j in range(3))
                break
    bg = grad.resize((W, H), Image.BICUBIC)

    # Brushed steel: anisotropic fine grain plus broad soft mottling.
    rnd = random.Random(1042)
    grain = Image.effect_noise((W, H), 26).filter(ImageFilter.GaussianBlur(0.55)).convert("L")
    streak = Image.new("L", (W, H), 0)
    sd = ImageDraw.Draw(streak)
    for _ in range(1300):
        y = rnd.randrange(H)
        x = rnd.randrange(-80, W)
        ln = rnd.randrange(50, 260)
        v = rnd.randrange(20, 60)
        sd.line((x, y, x + ln, y), fill=v, width=1)
    streak = streak.filter(ImageFilter.GaussianBlur(1.2))
    tex = ImageChops.add(grain, streak, scale=2.0)
    tex = tex.point(lambda v: 128 + (v - 128) // 9)
    bg = ImageChops.overlay(bg, Image.merge("RGB", (tex, tex, tex)))
    bg = Image.blend(bg, Image.new("RGB", (W, H), (12, 14, 19)), 0.35)

    # Cool top light and warm forge glow rising from below.
    cool = radial(1200, power=1.6).point(lambda v: int(v * 0.42))
    canvas = Image.new("L", (W, H), 0)
    canvas.paste(cool, (-280, -640))
    bg = screen_layer(bg, (70, 92, 122), canvas)

    glow = radial(1380, power=2.2).point(lambda v: int(v * 0.62))
    canvas = Image.new("L", (W, H), 0)
    canvas.paste(glow, (320 - 690, 1190 - 690))
    bg = screen_layer(bg, (250, 92, 22), canvas)

    # Hot core near the bottom edge.
    core = radial(560, power=2.8).point(lambda v: int(v * 0.50))
    canvas = Image.new("L", (W, H), 0)
    canvas.paste(core, (320 - 280, 1110 - 280))
    bg = screen_layer(bg, (255, 152, 52), canvas)
    return bg


def shield_points(scale, inset=0.0):
    # Outer shield in 640x1136 space, inset toward its centre (320, 520).
    cx, cy = 320.0, 520.0
    pts = []
    # top-left corner -> top edge -> top-right corner
    pts.append((196, 402))
    pts += cubic((196, 402), (196, 366), (222, 350), (252, 348))
    pts.append((388, 348))
    pts += cubic((388, 348), (418, 350), (444, 366), (444, 402))
    # right side down to the point
    pts.append((444, 552))
    pts += cubic((444, 552), (438, 612), (378, 668), (320, 694))
    pts += cubic((320, 694), (262, 668), (202, 612), (196, 552))
    if inset:
        k = 1.0 - inset
        pts = [(cx + (x - cx) * k, cy + (y - cy) * k) for x, y in pts]
    return [(x * scale, y * scale) for x, y in pts]


def vgrad_mask(size, mask, top, bottom):
    w, h = size
    g = Image.new("RGB", (1, h))
    gp = g.load()
    for y in range(h):
        k = y / max(1, h - 1)
        gp[0, y] = tuple(int(top[j] + (bottom[j] - top[j]) * k) for j in range(3))
    g = g.resize((w, h))
    out = Image.new("RGB", (w, h), (0, 0, 0))
    out.paste(g, (0, 0), mask)
    return out


def build_crest():
    """Returns an RGBA layer at final resolution with the shield + sword crest."""
    w, h = W * S, H * S
    layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)

    outer = shield_points(S)
    inner = shield_points(S, inset=0.068)

    # Engraved shadow behind the shield.
    shadow = Image.new("L", (w, h), 0)
    ImageDraw.Draw(shadow).polygon(outer, fill=190)
    shadow = shadow.filter(ImageFilter.GaussianBlur(18 * S))
    layer.paste((0, 0, 0, 175), (0, 6 * S), shadow)

    # Shield body with vertical steel gradient.
    smask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(smask).polygon(outer, fill=255)
    body = vgrad_mask((w, h), smask, (58, 66, 80), (17, 20, 26))
    # Darken toward the bottom edge; warm bounce light near the point.
    warm = Image.new("L", (w, h), 0)
    ImageDraw.Draw(warm).ellipse((150 * S, 560 * S, 490 * S, 760 * S), fill=130)
    warm = ImageChops.multiply(warm, smask).filter(ImageFilter.GaussianBlur(26 * S))
    body = ImageChops.add(body, Image.merge("RGB", (warm.point(lambda v: v // 3), warm.point(lambda v: v // 7), Image.new("L", (w, h), 0))))
    layer.paste(body, (0, 0), smask)

    # Bevel lines: outer warm rim, then an inner engraved hairline.
    rim = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    rd = ImageDraw.Draw(rim)
    rd.line(outer + [outer[0]], fill=(232, 186, 126, 235), width=int(2.6 * S), joint="curve")
    rd.line(inner + [inner[0]], fill=(196, 132, 70, 150), width=int(1.3 * S), joint="curve")
    glow = rim.filter(ImageFilter.GaussianBlur(5 * S))
    layer = Image.alpha_composite(layer, glow)
    layer = Image.alpha_composite(layer, rim)
    d = ImageDraw.Draw(layer)

    # --- Sword (point down) inside the shield.
    def P(x, y):
        return (x * S, y * S)

    # blade: two halves for a forged facet
    left = [P(320, 462), P(304, 470), P(306, 584), P(320, 634)]
    right = [P(320, 462), P(336, 470), P(334, 584), P(320, 634)]
    bm = Image.new("L", (w, h), 0)
    ImageDraw.Draw(bm).polygon([P(320, 458), P(301, 468), P(304, 586), P(320, 638), P(336, 586), P(339, 468)], fill=255)
    blade = vgrad_mask((w, h), bm, (244, 247, 252), (128, 140, 158))
    fac = Image.new("L", (w, h), 0)
    ImageDraw.Draw(fac).polygon(right, fill=255)
    blade = Image.composite(Image.new("RGB", (w, h), (118, 130, 148)), blade, fac.point(lambda v: v // 2))
    layer.paste(blade, (0, 0), bm)
    d = ImageDraw.Draw(layer)
    # fuller groove and edge glints
    d.line([P(320, 470), P(320, 612)], fill=(86, 97, 114, 170), width=int(2.2 * S))
    d.line([P(303, 471), P(306, 582)], fill=(255, 255, 255, 180), width=int(1.1 * S))
    d.line([P(308, 590), P(318, 628)], fill=(255, 255, 255, 120), width=int(1.0 * S))

    # grip (leather) + wraps, pommel, crossguard
    d.rounded_rectangle([P(310, 404)[0], P(310, 404)[1], P(330, 440)[0], P(330, 440)[1]], radius=int(4 * S),
                        fill=(46, 34, 28, 255), outline=(112, 80, 56, 220), width=int(1.1 * S))
    for y in (414, 423, 432):
        d.line([P(311, y), P(329, y)], fill=(110, 82, 60, 170), width=int(1.2 * S))

    def metal_bar(x0, y0, x1, y1, r, top, bottom, outline=(18, 20, 25, 255)):
        box = (int(x0 * S), int(y0 * S), int(x1 * S), int(y1 * S))
        m = Image.new("L", (w, h), 0)
        ImageDraw.Draw(m).rounded_rectangle(box, radius=int(r * S), fill=255)
        g = vgrad_mask((w, h), m, top, bottom)
        layer.paste(g, (0, 0), m)
        d2 = ImageDraw.Draw(layer)
        d2.rounded_rectangle(box, radius=int(r * S), outline=outline, width=int(1.5 * S))

    metal_bar(250, 440, 390, 460, 8, (132, 142, 158), (52, 59, 72))          # crossguard
    metal_bar(256, 444, 384, 448, 2, (210, 218, 230), (130, 140, 155), outline=(0, 0, 0, 0))  # top highlight
    # flared guard ends
    for cx in (251, 389):
        m = Image.new("L", (w, h), 0)
        ImageDraw.Draw(m).ellipse((int((cx - 10) * S), int((450 - 10) * S), int((cx + 10) * S), int((450 + 10) * S)), fill=255)
        layer.paste(vgrad_mask((w, h), m, (140, 150, 166), (56, 63, 76)), (0, 0), m)
        ImageDraw.Draw(layer).ellipse((int((cx - 10) * S), int((450 - 10) * S), int((cx + 10) * S), int((450 + 10) * S)),
                                      outline=(18, 20, 25, 255), width=int(1.5 * S))
    # pommel
    m = Image.new("L", (w, h), 0)
    ImageDraw.Draw(m).ellipse((int((320 - 15) * S), int((391 - 15) * S), int((320 + 15) * S), int((391 + 15) * S)), fill=255)
    layer.paste(vgrad_mask((w, h), m, (150, 160, 176), (52, 59, 72)), (0, 0), m)
    ImageDraw.Draw(layer).ellipse((int((320 - 15) * S), int((391 - 15) * S), int((320 + 15) * S), int((391 + 15) * S)),
                                  outline=(18, 20, 25, 255), width=int(1.5 * S))
    # small warm jewel in the pommel
    ImageDraw.Draw(layer).ellipse((int((320 - 4) * S), int((391 - 4) * S), int((320 + 4) * S), int((391 + 4) * S)),
                                  fill=(255, 150, 60, 255))

    # Subtle embossed chevron lines near the shield's lower point.
    d = ImageDraw.Draw(layer)
    d.line([P(268, 590), P(320, 628), P(372, 590)], fill=(212, 158, 96, 90), width=int(1.4 * S), joint="curve")
    d.line([P(286, 616), P(320, 642), P(354, 616)], fill=(212, 158, 96, 60), width=int(1.2 * S), joint="curve")

    return layer.resize((W, H), Image.LANCZOS)


def draw_tracked_mask(mask, text, fnt, x, baseline, tracking):
    d = ImageDraw.Draw(mask)
    for ch in text:
        d.text((x, baseline), ch, font=fnt, fill=255, anchor="ls")
        x += fnt.getlength(ch) + tracking
    return x


def build_wordmark(img):
    w, h = W * S, H * S
    overlay = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    fnt = font("SFUIDisplay.ttf", 84 * S, "Bold")
    tracking = -0.5 * S
    word1, word2 = "Knight", "Forge"
    w1 = sum(fnt.getlength(c) + tracking for c in word1)
    w2 = sum(fnt.getlength(c) + tracking for c in word2)
    total = w1 + w2 - tracking
    x = (w - total) / 2.0
    baseline = 786 * S

    m1 = Image.new("L", (w, h), 0)
    m2 = Image.new("L", (w, h), 0)
    x2 = draw_tracked_mask(m1, word1, fnt, x, baseline, tracking) + tracking * 0.4
    draw_tracked_mask(m2, word2, fnt, x2, baseline, tracking)
    full = ImageChops.lighter(m1, m2)

    # Black drop shadow, soft and tight.
    sh = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sh.paste((0, 0, 0, 190), (0, int(5 * S)), full.filter(ImageFilter.GaussianBlur(7 * S)))
    overlay = Image.alpha_composite(overlay, sh)

    # Warm forge halo behind the orange word.
    halo = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    halo.paste((255, 106, 30, 100), (0, 0), m2.filter(ImageFilter.GaussianBlur(16 * S)))
    overlay = Image.alpha_composite(overlay, halo)

    # Gradient fills: silver for "Knight", ember/amber for "Forge".
    def fill(mask, top, bottom):
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        g = Image.new("RGB", (1, h))
        gp = g.load()
        for y in range(h):
            # colour stops relative to the wordmark's vertical extent
            t = (y / S - 706.0) / 86.0
            t = max(0.0, min(1.0, t))
            gp[0, y] = tuple(int(top[j] + (bottom[j] - top[j]) * t) for j in range(3))
        g = g.resize((w, h))
        layer.paste(g, (0, 0), mask)
        return layer

    silver = fill(m1, (255, 255, 255), (176, 187, 203))
    ember = fill(m2, (255, 206, 116), (255, 96, 28))
    overlay = Image.alpha_composite(overlay, silver)
    overlay = Image.alpha_composite(overlay, ember)

    # Thin forge divider and the device/tagline in SF UI Text Medium.
    line = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ld = ImageDraw.Draw(line)
    y = 846 * S
    ld.line((238 * S, y, 402 * S, y), fill=(255, 136, 54, 230), width=int(2.2 * S))
    glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    glow.paste((255, 110, 36, 130), (0, 0), line.split()[3].filter(ImageFilter.GaussianBlur(6 * S)))
    overlay = Image.alpha_composite(overlay, glow)
    overlay = Image.alpha_composite(overlay, line)

    tag = "iPhone 5   ·   iOS 10.3.4"
    tf = font("SFUIText.ttf", 21 * S, "Medium")
    tr = 1.6 * S
    tw = sum(tf.getlength(c) + tr for c in tag) - tr
    tm = Image.new("L", (w, h), 0)
    draw_tracked_mask(tm, tag, tf, (w - tw) / 2.0, 890 * S, tr)
    tag_layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    tag_layer.paste((202, 208, 220, 185), (0, 0), tm)
    overlay = Image.alpha_composite(overlay, tag_layer)

    overlay = overlay.resize((W, H), Image.LANCZOS)
    img = img.convert("RGBA")
    return Image.alpha_composite(img, overlay).convert("RGB")


def build_embers(img):
    rnd = random.Random(77)
    layer = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    for _ in range(150):
        y = rnd.uniform(H * 0.42, H * 1.02)
        depth = (y - H * 0.42) / (H * 0.60)
        x = rnd.gauss(W * 0.5, 150 + 60 * depth)
        if x < -10 or x > W + 10:
            continue
        size = rnd.uniform(0.8, 2.8) * (0.55 + 0.75 * depth)
        bright = rnd.uniform(0.25, 1.0) * (0.35 + 0.65 * depth)
        col = (
            int(255),
            int(120 + 100 * bright),
            int(30 + 70 * bright * bright),
            int(90 + 150 * bright),
        )
        d.ellipse((x - size, y - size, x + size, y + size), fill=col)
    hot = layer.filter(ImageFilter.GaussianBlur(0.5))
    glow = layer.filter(ImageFilter.GaussianBlur(7))
    out = Image.alpha_composite(img.convert("RGBA"), glow)
    out = Image.alpha_composite(out, hot)
    return out.convert("RGB")


def main():
    img = build_background()
    crest = build_crest()
    img = Image.alpha_composite(img.convert("RGBA"), crest).convert("RGB")
    img = build_wordmark(img)
    img = build_embers(img)
    # Gentle edge vignette so the LCD's black surround blends in.
    vig = Image.new("L", (W, H), 0)
    ImageDraw.Draw(vig).rectangle((0, 0, W, H), fill=255)
    vig = ImageOps.invert(vig.filter(ImageFilter.GaussianBlur(1)))  # all zero: kept for clarity
    img = img.filter(ImageFilter.SMOOTH)

    os.makedirs(ASSETS, exist_ok=True)
    png = os.path.join(ASSETS, "knightforge-boot.png")
    bmp = os.path.join(ASSETS, "knightforge-boot.bmp")
    img.save(png, "PNG", optimize=True)
    img.save(bmp, "BMP")
    print("wrote", png, img.size)
    print("wrote", bmp)


if __name__ == "__main__":
    main()
