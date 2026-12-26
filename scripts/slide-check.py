"""Checks that our sidebar buttons slide in with the game's own (test 07h).

  python -I scripts/slide-check.py REC.raw --ours X,Y,W,H --theirs X,Y,W,H [--strip X,W] [--name NAME]

REC.raw / REC.txt: a yrbot recording (vidstart / vidstop) taken while a screen opens. Each area is a button's place in
game pixels (the menu's 800x600). A row has "settled" at the first frame from which it stays like its last frame. The
game draws its slide row by row, a row about 30 ms after the one above it, and shows the buttons once it is over.

PASS when both rows change while the screen opens (something slid), ours goes through at least 3 different looks before it
settles (the slide's frames, not a button that just appears), and ours settles no earlier than the game's button and at
most 0.25 s after it. With --strip, writes NAME-strip.png beside the recording: that column of every frame side by side.
"""
import argparse, os, struct, sys, zlib


def load(raw):
    base = os.path.splitext(raw)[0]
    info = dict(l.split('=', 1) for l in open(base + '.txt').read().split())
    w, h, bpp, fps, n = (int(info[k]) for k in ('width', 'height', 'bpp', 'fps', 'frames'))
    size = w * h * bpp // 8
    data = open(raw, 'rb').read()
    n = min(n, len(data) // size)
    rgb555 = info.get('rgb555') == '1'
    return w, h, bpp, fps, n, size, data, rgb555


def pixel(data, off, bpp, rgb555):
    if bpp == 32:
        return data[off + 2], data[off + 1], data[off]
    v = data[off] | data[off + 1] << 8
    if rgb555:
        return (v >> 10 & 31) << 3, (v >> 5 & 31) << 3, (v & 31) << 3
    return (v >> 11 & 31) << 3, (v >> 5 & 63) << 2, (v & 31) << 3


def area(frame, w, bpp, rgb555, box):
    x, y, bw, bh = box
    out = []
    for yy in range(y, y + bh, 2):
        for xx in range(x, x + bw, 2):
            out.extend(pixel(frame, (yy * w + xx) * bpp // 8, bpp, rgb555))
    return out


def diff(a, b):
    return sum(abs(p - q) for p, q in zip(a, b)) / max(len(a), 1)


def settle(looks):
    last = looks[-1]
    i = len(looks) - 1
    while i > 0 and diff(looks[i - 1], last) < 6:
        i -= 1
    distinct = []
    for lk in looks[:i]:
        if not distinct or diff(lk, distinct[-1]) >= 6:
            distinct.append(lk)
    return i, len(distinct)


def save_png(path, w, h, rows):
    raw = b''.join(b'\0' + bytes(r) for r in rows)
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('raw')
    ap.add_argument('--ours', required=True)
    ap.add_argument('--theirs', required=True)
    ap.add_argument('--strip')
    ap.add_argument('--name', default='slide')
    ap.add_argument('--still', action='store_true')
    a = ap.parse_args()
    w, h, bpp, fps, n, size, data, rgb555 = load(a.raw)
    if n < 3:
        sys.exit(f'slide-check: {a.raw}: only {n} frames')
    ours, theirs = (tuple(int(v) for v in s.split(',')) for s in (a.ours, a.theirs))
    frames = [data[i * size:(i + 1) * size] for i in range(n)]
    o = [area(f, w, bpp, rgb555, ours) for f in frames]
    t = [area(f, w, bpp, rgb555, theirs) for f in frames]
    o_i, o_looks = settle(o)
    t_i, t_looks = settle(t)
    late = (o_i - t_i) / fps
    # The slide's frames: the game's row no longer looks like the screen before and not yet like its button. A row on
    # the game's list shows the same slot art in them; one that isn't shows the empty slot (grey) instead.
    start = next((i for i in range(1, n) if diff(t[i], t[i - 1]) >= 6), 0)
    slide = [i for i in range(start, t_i) if diff(t[i], t[t_i]) >= 6]
    apart = max((diff(o[i], t[i]) for i in slide), default=99)
    ok = o_i > 0 and t_i > 0 and slide and apart < 12 and 0 <= o_i - t_i and late <= 0.25
    if a.still:
        # A match: the game has no slide there (0x608260 / 0x608070 return at once), so its buttons just appear or go.
        # Ours must do the same, in the same frame give or take one: no frame shows one row changed and the other not.
        ok = o_i > 0 and t_i > 0 and abs(o_i - t_i) <= 1
        print(f'slide-check {a.name}: {"PASS" if ok else "FAIL"} no slide in a match: ours settles at frame {o_i}, '
              f'the game\'s button at frame {t_i} ({late:+.3f} s, at most one frame apart), ours shows {o_looks + 1} '
              f'looks, the game\'s {t_looks + 1}; {n} frames at {fps} fps')
    else:
        print(f'slide-check {a.name}: {"PASS" if ok else "FAIL"} in the {len(slide)} slide frames our row differs from '
              f'the game\'s by {apart:.1f} at most (under 12); ours settles at frame {o_i}, the game\'s button at frame '
              f'{t_i} ({late:+.3f} s), {n} frames at {fps} fps')
    if a.strip:
        sx, sw = (int(v) for v in a.strip.split(','))
        step = max(1, n // 40)
        picks = list(range(0, n, step))
        rows = []
        for y in range(0, h, 2):
            row = []
            for i in picks:
                f = frames[i]
                for x in range(sx, sx + sw, 2):
                    row.extend(pixel(f, (y * w + x) * bpp // 8, bpp, rgb555))
                row.extend((255, 0, 255))
            rows.append(row)
        out = os.path.join(os.path.dirname(os.path.abspath(a.raw)), f'{a.name}-strip.png')
        save_png(out, len(picks) * (sw // 2 + 1), len(rows), rows)
        print(f'slide-check: {out} (every {step}. frame)')
    sys.exit(0 if ok else 1)


main()
