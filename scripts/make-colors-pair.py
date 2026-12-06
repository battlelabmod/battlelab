"""The Field Manual's colorblind picture: the same spot of a standard-colour shot and a colorblind-colour shot, close up,
stacked, each labelled. Product, 2026-12-01: "needs to be more obvious", then "show the colorblind view, the health too".
  python scripts/make-colors-pair.py RUN OUT x,y,w,h [--pair 9j-b-fight,9k-b-fight] [--cvd]
RUN = tests/out/<run>; x,y,w,h in the 1920x1080 shots; not -I (needs Pillow). Writes OUT.jpg (640 wide) and
OUT-full.jpg (960 wide). --cvd shows both as a red-green colour-blind (deuteranopia) player sees them: the Machado et
al. 2009 matrix (severity 1.0) applied in linear light.
"""
import argparse
from PIL import Image, ImageDraw, ImageFont

ap = argparse.ArgumentParser()
ap.add_argument('run'); ap.add_argument('out'); ap.add_argument('box')
ap.add_argument('--pair', default='9c-b-fight,9d-b-fight')
ap.add_argument('--cvd', action='store_true')
a = ap.parse_args()
x, y, w, h = (int(v) for v in a.box.split(','))
std, cb = a.pair.split(',')
PW, PH = 960, 540
font = ImageFont.truetype('C:/Windows/Fonts/segoeuib.ttf', 26)
small = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 20)

DEUTAN = ((0.367322, 0.860646, -0.227968), (0.280085, 0.672501, 0.047413), (-0.011820, 0.042940, 0.968881))
TO_LIN = [((c / 255) / 12.92 if c / 255 <= 0.04045 else ((c / 255 + 0.055) / 1.055) ** 2.4) for c in range(256)]


def to_srgb(v):
    v = min(max(v, 0.0), 1.0)
    v = v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
    return round(v * 255)


def deutan(im):
    cache, px = {}, im.load()
    for j in range(im.height):
        for i in range(im.width):
            c = px[i, j]
            if c not in cache:
                r, g, b = (TO_LIN[v] for v in c)
                cache[c] = tuple(to_srgb(m[0] * r + m[1] * g + m[2] * b) for m in DEUTAN)
            px[i, j] = cache[c]
    return im


panels = []
for name, label in ((std, 'Standard colors'), (cb, 'Colorblind-friendly colors')):
    im = Image.open(f'{a.run}/{name}.png').convert('RGB').crop((x, y, x + w, y + h)).resize((PW, PH), Image.LANCZOS)
    if a.cvd:
        im = deutan(im)
    dr = ImageDraw.Draw(im)
    sub = 'as a red-green colorblind player sees them' if a.cvd else ''
    bw = max(dr.textlength(label, font=font), dr.textlength(sub, font=small) if sub else 0)
    dr.rounded_rectangle([12, 12, 12 + bw + 24, 12 + (70 if sub else 44)], 6, fill=(0, 0, 0))
    dr.text((24, 17), label, fill=(255, 214, 64), font=font)
    if sub:
        dr.text((24, 51), sub, fill=(230, 230, 230), font=small)
    panels.append(im)
full = Image.new('RGB', (PW, PH * 2 + 4), (0, 0, 0))
full.paste(panels[0], (0, 0)); full.paste(panels[1], (0, PH + 4))
full.save(a.out + '-full.jpg', quality=90)
full.resize((PW * 2 // 3, (PH * 2 + 4) * 2 // 3), Image.LANCZOS).save(a.out + '.jpg', quality=88)
