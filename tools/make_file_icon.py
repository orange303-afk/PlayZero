"""Generate the PlayZero associated-file icon from the supplied artwork.

The supplied image is a white document with the triple-play mark on a pale
background.  This script cuts out the document silhouette, adds a soft shadow
and writes a multi-resolution Windows .ico used as resource 102 (IDI_FILE_ICON).
Run from the project root:  python tools/make_file_icon.py
"""
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter
from scipy import ndimage as ndi

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "resources" / "playzero-file-source.jpg"
OUT = ROOT / "resources" / "playzero-file.ico"
MASTER_PNG = ROOT / "resources" / "playzero-file-master.png"
PREVIEW = ROOT / "build" / "file-icon-preview.png"

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
CANVAS = 1024


def document_mask(rgb: np.ndarray) -> np.ndarray:
    # The artwork's document is separated from its shadow by a sharp rim;
    # gradient-bounded flood-fill from inside gives the exact silhouette.
    gray = np.array(Image.fromarray(rgb).convert("L"), dtype=float)
    gray = ndi.gaussian_filter(gray, 1.0)
    mag = np.hypot(ndi.sobel(gray, axis=1), ndi.sobel(gray, axis=0))
    labels, _ = ndi.label(mag <= 25.0)
    seed = labels[600, 600]
    mask = ndi.binary_fill_holes(labels == seed)
    mask = ndi.binary_closing(mask, iterations=2)
    mask = ndi.binary_fill_holes(mask)
    labels, _ = ndi.label(mask)
    return labels == labels[600, 600]


def resize_premultiplied(rgba: np.ndarray, width: int, height: int) -> np.ndarray:
    rgb = rgba[..., :3].astype(np.float32)
    alpha = rgba[..., 3].astype(np.float32)
    premul = rgb * alpha[..., None]
    chans = []
    for c in range(3):
        chans.append(np.array(Image.fromarray(premul[..., c], mode="F").resize((width, height), Image.LANCZOS)))
    a = np.array(Image.fromarray(alpha, mode="F").resize((width, height), Image.LANCZOS))
    out = np.zeros((height, width, 4), dtype=np.float32)
    safe = np.maximum(a, 1e-6)
    for c in range(3):
        out[..., c] = np.clip(chans[c] / safe, 0.0, 1.0)
    out[..., 3] = np.clip(a, 0.0, 1.0)
    return out


def main() -> None:
    source = np.array(Image.open(SRC).convert("RGB"))
    mask = document_mask(source)
    box = Image.fromarray((mask * 255).astype("uint8")).getbbox()
    x0, y0, x1, y1 = box
    rgb = source[y0:y1, x0:x1]
    a = mask[y0:y1, x0:x1].astype(np.float32)
    cropped = np.dstack([rgb.astype(np.float32) / 255.0, a])

    # Fit the document into a square canvas with room for its soft shadow.
    doc_h = 876
    doc_w = round((x1 - x0) / (y1 - y0) * doc_h)
    doc = resize_premultiplied(cropped, doc_w, doc_h)
    master = np.zeros((CANVAS, CANVAS, 4), dtype=np.float32)
    ox = (CANVAS - doc_w) // 2
    oy = 56
    master[oy:oy + doc_h, ox:ox + doc_w] = doc

    # Soft shadow generated from the silhouette, offset downwards.
    alpha_img = Image.fromarray((master[..., 3] * 255).astype("uint8"), mode="L")
    shadow_mask = Image.new("L", (CANVAS, CANVAS), 0)
    shadow_mask.paste(alpha_img, (0, 12))
    shadow = np.array(shadow_mask.filter(ImageFilter.GaussianBlur(16)), dtype=np.float32) / 255.0
    shadow = np.clip(shadow * 0.32, 0.0, 0.42)

    canvas = np.zeros((CANVAS, CANVAS, 4), dtype=np.float32)
    canvas[..., 0] = 9 / 255.0
    canvas[..., 1] = 14 / 255.0
    canvas[..., 2] = 26 / 255.0
    canvas[..., 3] = shadow
    # Straight-alpha "over" compositing of the document on the shadow.
    da = master[..., 3:4]
    sa = canvas[..., 3:4]
    out_a = da + sa * (1.0 - da)
    out_rgb = (master[..., :3] * da + canvas[..., :3] * sa * (1.0 - da)) / np.maximum(out_a, 1e-6)
    result = np.dstack([np.clip(out_rgb, 0, 1), np.clip(out_a, 0, 1)])
    icon = Image.fromarray((result * 255.0 + 0.5).astype("uint8"), mode="RGBA")

    icon.save(OUT, format="ICO", sizes=[(s, s) for s in SIZES])
    icon.save(MASTER_PNG, format="PNG")

    # Preview master on white and dark backgrounds for visual review.
    PREVIEW.parent.mkdir(parents=True, exist_ok=True)
    preview = Image.new("RGB", (1024, 512), (245, 247, 250))
    preview.paste((24, 32, 46), (512, 0, 1024, 512))
    small = icon.resize((384, 384), Image.LANCZOS)
    preview.paste(small, (64, 64), small)
    preview.paste(small, (576, 64), small)
    preview.save(PREVIEW)
    print(OUT)


if __name__ == "__main__":
    main()
