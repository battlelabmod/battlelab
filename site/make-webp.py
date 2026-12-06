"""Make the WebP copies the pages use from the JPEGs in site/media (gitignored). Needs Pillow, so run it without -I:

  python make-webp.py          # writes what is missing or older than its JPEG
  python make-webp.py --force  # rewrites all

For each screenshot or loop poster NAME.jpg (not the *-full.jpg pictures the viewer opens): NAME.webp at the same size
(loop posters and 2x screens) and NAME-640.webp, 640 px wide (1x screens; same size when the JPEG is narrower).
site.html serves them through <picture> / poster with the JPEG as the fallback. docs/WEBSITE.md "Media weight".
"""
import pathlib
import sys

from PIL import Image

MEDIA = pathlib.Path(__file__).resolve().parent / "media"
QUALITY = 80


def write(im, dest, src, force):
    if not force and dest.exists() and dest.stat().st_mtime >= src.stat().st_mtime:
        return 0
    im.save(dest, "WEBP", quality=QUALITY, method=6)
    return 1


def main():
    force = "--force" in sys.argv
    made = before = after = 0
    for src in sorted(MEDIA.glob("*.jpg")):
        if src.stem.endswith("-full"):
            continue
        im = Image.open(src).convert("RGB")
        small = im if im.width <= 640 else im.resize((640, round(im.height * 640 / im.width)), Image.LANCZOS)
        made += write(im, src.with_suffix(".webp"), src, force)
        made += write(small, src.with_name(src.stem + "-640.webp"), src, force)
        before += src.stat().st_size
        after += src.with_suffix(".webp").stat().st_size
    print(f"webp files written: {made}; full-size webp {after // 1024} KB vs jpg {before // 1024} KB")


if __name__ == "__main__":
    main()
