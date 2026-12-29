#!/usr/bin/env python3
"""Generate icon/badge/check images from tools/logo.b64 (XCC logo).
Binary images are not committed; CI runs this before building.
"""
import base64
import io
import os

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def save(im, rel):
    path = os.path.join(ROOT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    im.save(path)
    print("wrote", rel)


def main():
    with open(os.path.join(ROOT, "tools", "logo.b64"), "rb") as f:
        raw = base64.b64decode(f.read())
    logo = Image.open(io.BytesIO(raw)).convert("RGB")

    for rel, size in [
        ("installer/src/icon-256.png", 256),
        ("installer/ui/assets/logo-xcc-180.png", 180),
        ("installer/ui/assets/logo-xcc-240.png", 240),
        ("installer/ui/assets/logo-xcc-360.png", 360),
        ("installer/ui/assets/logo-xcc-480.png", 480),
    ]:
        save(logo.resize((size, size), Image.LANCZOS), rel)

    for rel, (w, h) in [
        ("plugin/data/ui/badge.png", (104, 92)),
        ("plugin/data/ui/badge@2x.png", (208, 184)),
    ]:
        save(logo.resize((w, h), Image.LANCZOS), rel)

    ico_path = os.path.join(ROOT, "installer", "src", "app.ico")
    logo.resize((256, 256), Image.LANCZOS).save(
        ico_path,
        sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)],
    )
    print("wrote installer/src/app.ico")

    # Simple purple checkmark used by the filter panel.
    for rel, s in [("plugin/data/ui/check.png", 36), ("plugin/data/ui/check@2x.png", 72)]:
        im = Image.new("RGBA", (s, s), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        d.ellipse([1, 1, s - 2, s - 2], fill=(124, 77, 214, 255))
        wdt = max(3, s // 9)
        d.line([(s * 0.28, s * 0.52), (s * 0.44, s * 0.68), (s * 0.74, s * 0.34)],
               fill=(255, 255, 255, 255), width=wdt, joint="curve")
        save(im, rel)


if __name__ == "__main__":
    main()
