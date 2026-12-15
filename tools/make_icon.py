"""Generate the PlayZero application icon (run once; output is committed)."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter
import math

S = 1024
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)

# Rounded square dark navy glass tile.
d.rounded_rectangle((64, 64, S - 64, S - 64), radius=220, fill=(13, 21, 38, 255))

# Soft glowing ribbons.
layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
ld = ImageDraw.Draw(layer)
for k, (amp, color, phase, width) in enumerate([
    (52, (70, 190, 250, 210), 0.0, 34),
    (44, (122, 140, 255, 190), 1.8, 28),
    (38, (176, 108, 255, 170), 3.4, 22),
]):
    pts = []
    for i in range(61):
        x = 128 + (S - 256) * i / 60
        s = i / 60
        y = S / 2 + (math.sin(s * 8 + phase) * amp + math.sin(s * 15 + phase * 2) * amp * 0.35) * math.sin(math.pi * s)
        pts.append((x, y))
    ld.line(pts, fill=color, width=width, joint="curve")
layer = layer.filter(ImageFilter.GaussianBlur(18))
img = Image.alpha_composite(img, layer)
d = ImageDraw.Draw(img)

# Crisp central glass ribbon.
for pts_color, offset, width in [((110, 215, 255, 230), -10, 9), ((160, 150, 255, 210), 18, 7)]:
    pts = []
    for i in range(61):
        x = 128 + (S - 256) * i / 60
        s = i / 60
        y = S / 2 + 16 + (math.sin(s * 7 + 0.6) * 44 + math.sin(s * 13 + 1.5) * 16 + offset * 0.2) * math.sin(math.pi * s)
        pts.append((x, y))
    d.line(pts, fill=pts_color, width=width, joint="curve")

# Play mark in the middle.
d.ellipse((S / 2 - 168, S / 2 - 168, S / 2 + 168, S / 2 + 168), fill=(10, 16, 30, 175))
cx, cy = S / 2 + 8, S / 2
tri = [(cx - 54, cy - 84), (cx + 84, cy), (cx - 54, cy + 84)]
d.polygon(tri, fill=(245, 250, 255, 255))

# Subtle border.
d.rounded_rectangle((64, 64, S - 64, S - 64), radius=220, outline=(255, 255, 255, 46), width=10)

sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
out = Path(__file__).resolve().parent.parent / "resources" / "playzero.ico"
out.parent.mkdir(parents=True, exist_ok=True)
img.resize((256, 256), Image.LANCZOS).save(out, format="ICO", sizes=[(s, s) for s in sizes])
print(out)
