#!/usr/bin/env python3
"""Author FisixOS Start-screen icons.

Reads ../gui/icons.json, draws one flat white glyph per app on a
transparent 64x64 canvas with PIL (real pixel art, drawn by code —
not AI-generated), and writes gui/icons/<name>.png and .ico
(Windows ICO format, 64x64). The .ico files are the source art;
tools/ico_to_lvgl.py converts them into LVGL C image arrays.

Usage: python3 tools/make_icons.py
"""
import json, os
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OSC = os.path.dirname(HERE)
OUT = os.path.join(OSC, "gui", "icons")
os.makedirs(OUT, exist_ok=True)
S = 64
W = (255, 255, 255, 255)

def canvas():
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)

def glyph(name, d):
    if name == "prompt":  # >_
        d.line([(12, 20), (26, 32), (12, 44)], fill=W, width=6, joint="curve")
        d.line([(30, 46), (50, 46)], fill=W, width=6)
    elif name == "folder":
        d.polygon([(8, 22), (8, 52), (56, 52), (56, 20), (30, 20), (26, 12), (8, 12)], fill=W)
    elif name == "pencil":
        d.polygon([(14, 50), (20, 30), (44, 14), (50, 20), (26, 44)], fill=W)
        d.polygon([(14, 50), (20, 44), (26, 44)], fill=(255, 255, 255, 255))
        d.line([(44, 14), (50, 20)], fill=W, width=4)
    elif name == "calc":
        d.rectangle([14, 10, 50, 54], outline=W, width=5)
        d.rectangle([20, 16, 44, 26], fill=W)
        for x in (20, 32, 44):
            for y in (32, 44):
                d.rectangle([x - 3, y - 3, x + 3, y + 3], fill=W)
    elif name == "gamepad":
        d.rounded_rectangle([8, 22, 56, 46], radius=10, fill=W)
        d.line([(20, 28), (20, 40)], fill=(0, 0, 0, 255), width=4)
        d.line([(14, 34), (26, 34)], fill=(0, 0, 0, 255), width=4)
        d.ellipse([40, 28, 46, 34], fill=(0, 0, 0, 255))
        d.ellipse([46, 36, 52, 42], fill=(0, 0, 0, 255))
    elif name == "pong":
        d.rectangle([12, 20, 18, 44], fill=W)
        d.rectangle([46, 20, 52, 44], fill=W)
        d.ellipse([28, 28, 36, 36], fill=W)
        d.line([(18, 32), (28, 32)], fill=W, width=3)
        d.line([(36, 32), (46, 32)], fill=W, width=3)
    elif name == "mine":
        d.ellipse([18, 18, 46, 46], fill=W)
        for a in (0, 45, 90, 135):
            import math
            r = math.radians(a)
            x, y = 32 + int(22 * math.cos(r)), 32 + int(22 * math.sin(r))
            d.line([(32, 32), (x, y)], fill=W, width=5)
        d.rectangle([28, 10, 36, 18], fill=W)
    elif name == "snake":
        pts = [(12, 48), (24, 48), (24, 36), (40, 36), (40, 24), (52, 24)]
        d.line(pts, fill=W, width=8, joint="curve")
        d.ellipse([48, 16, 56, 28], fill=W)
        d.ellipse([50, 20, 53, 23], fill=(0, 0, 0, 255))
    elif name == "globe":
        d.ellipse([10, 10, 54, 54], outline=W, width=5)
        d.ellipse([10, 10, 54, 54], outline=W, width=5)
        d.line([(32, 10), (32, 54)], fill=W, width=4)
        d.line([(10, 32), (54, 32)], fill=W, width=4)
        d.arc([18, 10, 46, 54], 0, 360, fill=W, width=4)
    elif name == "shell":
        d.rectangle([10, 10, 54, 54], outline=W, width=5)
        d.line([(18, 24), (28, 32), (18, 40)], fill=W, width=5, joint="curve")
        d.line([(32, 44), (48, 44)], fill=W, width=5)
    elif name == "zletter":
        d.line([(16, 16), (48, 16)], fill=W, width=7)
        d.line([(48, 16), (16, 48)], fill=W, width=7)
        d.line([(16, 48), (48, 48)], fill=W, width=7)
    elif name == "path":
        d.line([(12, 48), (28, 32), (44, 32), (52, 24)], fill=W, width=6, joint="curve")
        d.polygon([(52, 24), (44, 20), (44, 30)], fill=W)
        d.ellipse([8, 44, 18, 54], fill=W)
        d.ellipse([26, 28, 36, 38], fill=W)
    elif name == "gear":
        d.ellipse([20, 20, 44, 44], outline=W, width=6)
        for a in range(0, 360, 45):
            import math
            r = math.radians(a)
            x1, y1 = 32 + int(12 * math.cos(r)), 32 + int(12 * math.sin(r))
            x2, y2 = 32 + int(20 * math.cos(r)), 32 + int(20 * math.sin(r))
            d.line([(x1, y1), (x2, y2)], fill=W, width=6)
        d.ellipse([28, 28, 36, 36], fill=W)
    elif name == "power":
        d.arc([16, 14, 48, 46], 300, 240, fill=W, width=6)
        d.line([(32, 10), (32, 34)], fill=W, width=7)
    elif name == "clipboard":
        d.rectangle([16, 12, 48, 54], outline=W, width=5)
        d.rectangle([24, 8, 40, 16], fill=W)
        d.line([(24, 26), (40, 26)], fill=W, width=4)
        d.line([(24, 36), (40, 36)], fill=W, width=4)
        d.line([(24, 46), (34, 46)], fill=W, width=4)
    elif name == "note":
        d.polygon([(14, 10), (42, 10), (50, 18), (50, 54), (14, 54)], fill=W)
        d.line([(22, 24), (42, 24)], fill=(0, 0, 0, 255), width=3)
        d.line([(22, 32), (42, 32)], fill=(0, 0, 0, 255), width=3)
        d.line([(22, 40), (36, 40)], fill=(0, 0, 0, 255), width=3)
    elif name == "clock":
        d.ellipse([12, 12, 52, 52], outline=W, width=5)
        d.line([(32, 32), (32, 20)], fill=W, width=5)
        d.line([(32, 32), (42, 38)], fill=W, width=5)
    elif name == "dos":
        d.rectangle([8, 14, 56, 50], outline=W, width=5)
        d.line([(16, 26), (26, 34), (16, 42)], fill=W, width=5, joint="curve")
        d.line([(32, 44), (48, 44)], fill=W, width=5)
    elif name == "brush":
        d.polygon([(14, 50), (34, 30), (46, 14), (50, 18), (38, 34), (20, 52)], fill=W)
        d.ellipse([42, 10, 52, 22], fill=W)
    elif name == "grid":
        for x in (12, 28, 44):
            for y in (12, 28, 44):
                d.rectangle([x, y, x + 10, y + 10], fill=W)
    else:
        d.rectangle([16, 16, 48, 48], outline=W, width=5)

def main():
    with open(os.path.join(OSC, "gui", "icons.json")) as f:
        man = json.load(f)
    for e in man["icons"]:
        im, d = canvas()
        glyph(e["glyph"], d)
        base = e["icon"].rsplit(".", 1)[0]
        im.save(os.path.join(OUT, base + ".png"))
        im.save(os.path.join(OUT, base + ".ico"), sizes=[(64, 64)])
        print("icon", e["app"], "->", base + ".ico")
    print("wrote", len(man["icons"]), "icons to", OUT)

if __name__ == "__main__":
    main()
