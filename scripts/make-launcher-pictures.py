"""Make the website's pictures of the launcher and Setup in each of their languages (docs/WEBSITE.md "Pictures per language").

  python scripts/make-launcher-pictures.py        # needs Pillow, so not -I

Both programs draw their own screens off screen (--render): no game, no screen copy. Build them first when a text changed
(build-launcher.ps1, build-installer.ps1). Writes to site/media, then runs site/make-webp.py:
  launcher-<code>.jpg  en de fr ko zh  the launcher's home screen: Home's language section, and the manual's picture per language
  setup-2-<code>.jpg   de fr ko zh     Setup's first page, and setup-2.jpg for English (the manual's picture; a new name
                                       when the page changes: visitors' browsers keep /media/ for days)
each with the -full.jpg the viewer opens. The manual's English launcher.jpg is left alone.
Look at the pictures before publishing them.
"""
import os
import pathlib
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
MEDIA = ROOT / "site" / "media"
PICTURES = [  # name, program, its screen, languages
    ("launcher", ROOT / "tools/bin/launcher/Battle Lab.exe", "home.bmp", ("en", "de", "fr", "ko", "zh")),
    ("setup-2", ROOT / "tools/bin/installer/Battle Lab Setup.exe", "setup-welcome.bmp", ("en", "de", "fr", "ko", "zh")),
]


def main():
    with tempfile.TemporaryDirectory(prefix="blpics-") as tmp:
        for name, exe, screen, codes in PICTURES:
            if not exe.exists():
                raise SystemExit(f"{exe} is missing: build it first")
            for code in codes:
                out = pathlib.Path(tmp) / f"{name}-{code}"
                subprocess.run([exe, "--render", out, "200"], env=os.environ | {"YRQOL_TEST_LANG": code}, timeout=90)
                if not (out / screen).exists():
                    raise SystemExit(f"{exe.name} --render wrote no {screen} for {code}")
                im = Image.open(out / screen).convert("RGB")  # 1920x1200
                base = name if (name == "setup-2" and code == "en") else f"{name}-{code}"  # English Setup: the manual's own name
                for dest, pic in ((f"{base}-full.jpg", im), (f"{base}.jpg", im.resize((1280, 800), Image.LANCZOS))):
                    pic.save(MEDIA / dest, quality=82, progressive=True, optimize=True)
                    print(f"{dest:24} {(MEDIA / dest).stat().st_size // 1024:4} KB")
    subprocess.run([sys.executable, ROOT / "site" / "make-webp.py"], check=True)


if __name__ == "__main__":
    main()
