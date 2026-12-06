#!/usr/bin/env python3
"""Generate the mod's original sidebar art. Stdlib only, writes nothing outside --out.

  python -I scripts/makeart.py --out "E:/Games/Battle Lab/Game"     # writes tab00pp.shp .. tab03pp.shp
  python -I scripts/makeart.py selftest

tab0Xpp.shp: Phobos `ProducingProgress` bars, one per sidebar tab (0 Buildings, 1 Armory, 2 Infantry,
3 Vehicles). Phobos draws one while that tab's factory is producing, picking the frame from build progress
(frame = progress/54 * (frames-1)), and draws nothing when the factory is idle. So no bar = idle factory.

Look: a black track along the bottom of the tab that fills with white. The sidebar palette differs per
side (Allied sidec01, Soviet sidec02, Yuri sidec02md); index 1 (white) and 254 (black) are the only
colours that match in all three, so the bars use just those.

pips2qol.shp (with --game): the small pips over units, made readable at 4K. Frames 0-5 (empty, green, yellow,
white, red, blue: passenger and ore pips) go from 4x4 to 8x8 (a 1 px border around the original colours, each
inner pixel 3x3), centred on the same spot; the other frames are copied unchanged. Built from the player's own
game files at install time, so no game art is stored in the repo. Our Phobos build swaps it in for pips2.shp,
and doubles the pip spacing, while the "Large unit pips" setting is on (uimd/RA2MD [QoL] LargePips).

Colour-blind art (with --game), swapped in by our Phobos build while uimd/RA2MD [QoL] ColorBlindColors is on:
green, the colour red-green colour blindness confuses with yellow and red, becomes blue (same brightness,
nearest colour in the shape's own palette). placeqol.shp: the building placement footprint (valid cells
green -> blue; invalid stays red). pipsqol.shp: health bar pip frames 1 (buildings) and 16 (units) (full health green -> blue; yellow and
red stay). powerpqol_<art><side>.shp: the sidebar power meter (green "enough power" -> blue), for the Allied (a) and
Soviet (s) art as drawn with side 0 / 1 / 2's sidebar palette, stored in palette.pal colours because the
Soviet / Yuri sidebar palette has no blue (our Phobos draws these with palette.pal).

qolrdyg.pcx / qolrdyb.pcx / qolrdya.pcx (with --game): the game room's "ready" star, wolacpt.pcx recoloured green / sky blue / grey (AI rows)
(colour-blind mode); our Phobos shows the game's red star for players who haven't accepted yet.
"""
import argparse, os, struct, sys

CANVAS_W, CANVAS_H = 28, 27       # same canvas as the Allied tab art (tab00.shp in sidec01.mix)
BAR_Y, BAR_H = 22, 5              # bottom five rows of the tab: border, 3 rows track/fill, border
WHITE, BLACK = 1, 254             # sidebar.pal indices that match on every side (0 = transparent)
INNER = CANVAS_W - 2              # fill width inside the 1 px border
FRAMES = INNER + 1                # 0..INNER px filled

def bar_frame(filled: int) -> bytes:
    rows = []
    for y in range(BAR_H):
        if y in (0, BAR_H - 1):
            rows.append(bytes([BLACK]) * CANVAS_W)
        else:
            rows.append(bytes([BLACK]) + bytes([WHITE]) * filled + bytes([BLACK]) * (INNER - filled) + bytes([BLACK]))
    return b''.join(rows)

def build_shp(frames, canvas=(CANVAS_W, CANVAS_H)) -> bytes:
    """TS/RA2 SHP: header (0, w, h, count), 24-byte frame headers, then raw (uncompressed) pixel rows.
    frames: list of (x, y, w, h, pixels)."""
    out = bytearray(struct.pack('<4H', 0, canvas[0], canvas[1], len(frames)))
    off = 8 + 24 * len(frames)
    data = bytearray()
    for x, y, w, h, px in frames:
        assert len(px) == w * h
        # flags 0 = raw rows; colour (RGB+pad) is only a radar hint; reserved 0; offset to pixels
        out += struct.pack('<4HI4sII', x, y, w, h, 0, b'\xff\xff\xff\x00', 0, off + len(data))
        data += px
    return bytes(out + data)

def progress_shp() -> bytes:
    return build_shp([(0, BAR_Y, CANVAS_W, BAR_H, bar_frame(i)) for i in range(FRAMES)])

def read_shp(data: bytes):
    """TS/RA2 SHP -> (canvas_w, canvas_h, [(x, y, w, h, pixels)]), pixels decoded to raw rows."""
    _, cw, ch, n = struct.unpack_from('<4H', data)
    frames = []
    for i in range(n):
        x, y, w, h, flags = struct.unpack_from('<4HB', data, 8 + 24 * i)
        off = struct.unpack_from('<I', data, 8 + 24 * i + 20)[0]
        px = bytearray(w * h)
        if w and h and off:
            if flags & 2:                       # rows with a 2-byte length; with bit 1 also set, 0 n = n clear pixels
                p = off
                for row in range(h):
                    ln = struct.unpack_from('<H', data, p)[0]
                    q, col = p + 2, 0
                    while q < p + ln:
                        b = data[q]; q += 1
                        if b == 0 and flags & 1:
                            col += data[q]; q += 1
                        else:
                            px[row * w + col] = b; col += 1
                    p += ln
            else:
                px[:] = data[off:off + w * h]
        frames.append((x, y, w, h, bytes(px)))
    return cw, ch, frames

PIP_FRAMES = range(6)       # pips2.shp: empty, green, yellow, white, red, blue

def big_pip(x, y, w, h, px):
    """4x4 pip (border + 2x2 colour) -> 8x8 (1 px border + each inner pixel 3x3), same centre."""
    assert (w, h) == (4, 4), (w, h)
    border = px[0]
    out = bytearray([border]) * 64
    for yy in range(6):
        for xx in range(6):
            out[(yy + 1) * 8 + xx + 1] = px[(1 + yy // 3) * 4 + 1 + xx // 3]
    return (max(x - 2, 0), max(y - 2, 0), 8, 8, bytes(out))

def big_pips_shp(original: bytes) -> bytes:
    cw, ch, frames = read_shp(original)
    frames = [big_pip(*f) if i in PIP_FRAMES else f for i, f in enumerate(frames)]
    return build_shp(frames, (max(cw, 8), max(ch, 10)))

def write_pips(out_dir: str, game_dir: str):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import mix
    hits = mix.find_all(game_dir, 'pips2.shp')
    if not hits: sys.exit('pips2.shp not found in the game files')
    data = big_pips_shp(hits[0].read('pips2.shp'))
    p = os.path.join(out_dir, 'pips2qol.shp')
    with open(p, 'wb') as f: f.write(data)
    print(f'wrote {p} ({len(data)} bytes, passenger/ore pips 8x8)')

# ---------------------------------------------------------------- colour-blind recolours
import colorsys

def palette_rgb(pal: bytes):
    return [tuple(min(255, c * 4) for c in pal[i * 3:i * 3 + 3]) for i in range(256)]

def is_green(rgb) -> bool:
    h, s, v = colorsys.rgb_to_hsv(*(c / 255 for c in rgb))
    return 0.20 < h < 0.47 and s > 0.25 and v > 0.12

BLUE_HUE = 213 / 360                     # #2878D8-ish, the game's own blue pip

def blue_map(P, exclude=()):
    """palette index -> index: every green colour to the nearest blue of the same saturation and brightness."""
    out = {}
    candidates = [j for j in range(1, 256) if j not in exclude and not is_green(P[j])]
    for i in range(1, 256):
        if i in exclude or not is_green(P[i]):
            continue
        h, s, v = colorsys.rgb_to_hsv(*(c / 255 for c in P[i]))
        t = [c * 255 for c in colorsys.hsv_to_rgb(BLUE_HUE, s, v)]
        def dist(j):
            r, g, b = P[j]
            return 2 * (r - t[0]) ** 2 + 3 * (g - t[1]) ** 2 + 4 * (b - t[2]) ** 2
        out[i] = min(candidates, key=dist)
    return out

def recolour_shp(original: bytes, mapping: dict, frames=None) -> bytes:
    cw, ch, fr = read_shp(original)
    new = []
    for i, (x, y, w, h, px) in enumerate(fr):
        if frames is None or i in frames:
            px = bytes(mapping.get(b, b) for b in px)
        new.append((x, y, w, h, px))
    return build_shp(new, (cw, ch))

SIDE_MIXES = ['sidec01.mix', 'sidec02.mix', 'sidec02md.mix']   # side index 0 Allied, 1 Soviet, 2 Yuri

def write_colorblind(out_dir: str, game_dir: str):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import mix
    def load(name):
        hits = mix.find_all(game_dir, name)
        if not hits: sys.exit(f'{name} not found in the game files')
        return hits[0].read(name)
    def save(name, data, what):
        p = os.path.join(out_dir, name)
        with open(p, 'wb') as f: f.write(data)
        print(f'wrote {p} ({len(data)} bytes, {what})')
    P = palette_rgb(load('palette.pal'))
    m = blue_map(P)
    save('placeqol.shp', recolour_shp(load('place.shp'), m), 'colour-blind placement: valid cells blue')
    save('pipsqol.shp', recolour_shp(load('pips.shp'), m, {1, 16}), 'colour-blind health pips: full health blue')
    # The two power meter arts: Allied 12 px wide, Soviet 16 px. The Soviet / Yuri sidebar palette has no blue, so
    # ours is stored in palette.pal colours (our Phobos draws it with that palette): every colour of the side's
    # sidebar palette to its nearest palette.pal colour, green to blue first. Remap indices 16-31 are left out.
    arts = {}
    for hit in mix.find_all(game_dir, 'powerp.shp'):
        data = hit.read('powerp.shp')
        w = struct.unpack_from('<4H', data)[1]
        arts.setdefault('a' if w <= 12 else 's', data)
    allowed = [j for j in range(1, 256) if not 16 <= j <= 31]
    def nearest(t):
        return min(allowed, key=lambda j: 2 * (P[j][0] - t[0]) ** 2 + 3 * (P[j][1] - t[1]) ** 2 + 4 * (P[j][2] - t[2]) ** 2)
    for side, name in enumerate(SIDE_MIXES):
        # Yuri's sidec02md.mix only overrides some art; its sidebar palette comes from sidec02.mix.
        pal = None
        for candidate in (name, SIDE_MIXES[1]):
            parents = mix.find_all(game_dir, candidate)
            if parents and parents[0].sub(candidate).has('sidebar.pal'):
                pal = parents[0].sub(candidate).read('sidebar.pal')
                break
        if not pal:
            print(f'  no sidebar.pal for side {side}; no colour-blind power meter there')
            continue
        SP = palette_rgb(pal)
        to_main = {}
        for i in range(1, 256):
            rgb = SP[i]
            if is_green(rgb):
                h, sat, v = colorsys.rgb_to_hsv(*(c / 255 for c in rgb))
                rgb = [c * 255 for c in colorsys.hsv_to_rgb(BLUE_HUE, max(sat, 0.6), v)]
            to_main[i] = nearest(rgb)
        for art, data in arts.items():
            save(f'powerpqol_{art}{side}.shp', recolour_shp(data, to_main), f'colour-blind power meter, side {side} (palette.pal)')

def ready_star_pcx(original: bytes, blue: bool, grey: bool = False) -> bytes:
    """wolacpt.pcx (the room's red "accepted" star) recoloured: green, or sky blue for colour-blind mode. Only the
    256-colour palette at the end of the file changes; index 255 (magenta) is the transparent colour and stays."""
    if len(original) < 769 or original[-769] != 12: sys.exit('wolacpt.pcx: no 256-colour palette')
    pal = bytearray(original[-768:])
    for i in range(255):
        r, g, b = pal[i * 3:i * 3 + 3]
        if grey:   # AI rows (board iww1pcjdar4kj7q3h7j3): the star's own shading in grey
            v = max(r, g, b) * 4 // 5
            pal[i * 3:i * 3 + 3] = bytes((v, v, v))
            continue
        pal[i * 3:i * 3 + 3] = bytes((g, min(255, r * 55 // 100), r)) if blue else bytes((g, r, b))
    return original[:-768] + bytes(pal)

def write_ready_stars(out_dir: str, game_dir: str):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import mix
    hits = mix.find_all(game_dir, 'wolacpt.pcx')
    if not hits: sys.exit('wolacpt.pcx not found in the game files')
    data = hits[0].read('wolacpt.pcx')
    for name, blue, grey in (('qolrdyg.pcx', False, False), ('qolrdyb.pcx', True, False), ('qolrdya.pcx', False, True)):
        p = os.path.join(out_dir, name)
        out = ready_star_pcx(data, blue, grey)
        with open(p, 'wb') as f: f.write(out)
        print(f'wrote {p} ({len(out)} bytes, game room ready star)')

YURI_HUE = 280 / 360                     # Yuri purple, as in FactionTheme.cpp and UIBKGDY.PAL
YURI_SIDEBAR_PAL = 0x0B8D57C4            # sidec02md.mix's sidebar palette (its file name is not known)

def is_gold(rgb) -> bool:
    h, s, v = colorsys.rgb_to_hsv(*(c / 255 for c in rgb))
    return (h < 70 / 360 or h > 340 / 360) and s > 0.25 and v > 0.08

def purple_map(P, used):
    """palette index -> index: each gold/red colour in `used` to the nearest purple of the same saturation and
    brightness. Remap indices 16-31 (house colour) are never picked."""
    candidates = [j for j in range(1, 256) if not 16 <= j <= 31 and not is_gold(P[j])]
    out = {}
    for i in used:
        if i == 0 or 16 <= i <= 31 or not is_gold(P[i]):
            continue
        _, s, v = colorsys.rgb_to_hsv(*(c / 255 for c in P[i]))
        t = [c * 255 for c in colorsys.hsv_to_rgb(YURI_HUE, s, v)]
        out[i] = min(candidates, key=lambda j: sum(w * (a - b) ** 2 for w, a, b in zip((3, 4, 2), P[j], t)))
    return out

def write_yuri_radar(out_dir: str, game_dir: str):
    """radary.shp: the Yuri sidebar's radar box (sidec02md.mix) has gold strips down both edges, the only gold left
    on the otherwise purple Yuri sidebar. Same art with those colours purple, as a loose file (loose files win over
    the archives). Only the Yuri side loads radary.shp, so Allied and Soviet are untouched."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import mix
    hits = [m for m in mix.find_all(game_dir, 'radary.shp') if YURI_SIDEBAR_PAL in m.entries]
    if not hits:
        print('radary.shp / Yuri sidebar palette not found: Yuri radar box left as it is')
        return
    m = hits[0]
    P = palette_rgb(m._read(*m.entries[YURI_SIDEBAR_PAL]))
    original = m.read('radary.shp')
    _, _, fr = read_shp(original)
    mapping = purple_map(P, set().union(*(set(px) for *_, px in fr)))
    out = recolour_shp(original, mapping)
    p = os.path.join(out_dir, 'radary.shp')
    with open(p, 'wb') as f: f.write(out)
    print(f'wrote {p} ({len(out)} bytes, Yuri radar box: {len(mapping)} gold colours purple)')

def write_all(out_dir: str):
    shp = progress_shp()
    for i in range(4):
        p = os.path.join(out_dir, f'tab{i:02d}pp.shp')
        with open(p, 'wb') as f: f.write(shp)
        print(f'wrote {p} ({len(shp)} bytes, {FRAMES} frames)')

def selftest():
    d = progress_shp()
    z, w, h, n = struct.unpack_from('<4H', d)
    assert (z, w, h, n) == (0, CANVAS_W, CANVAS_H, FRAMES), (z, w, h, n)
    for i in range(n):
        x, y, fw, fh, flags, _, _, off = struct.unpack_from('<4HI4sII', d, 8 + 24 * i)
        px = d[off:off + fw * fh]
        assert (x, y, fw, fh, flags) == (0, BAR_Y, CANVAS_W, BAR_H, 0) and len(px) == fw * fh
        assert px.count(WHITE) == 3 * i, (i, px.count(WHITE))          # three fill rows, i px each
        assert set(px) <= {WHITE, BLACK}
    assert len(d) == 8 + 24 * n + n * CANVAS_W * BAR_H
    # big pips: a synthetic 4x4 pip (border 9, inner 1 2 / 3 4) round-trips through read_shp and scales up
    small = build_shp([(1, 4, 4, 4, bytes([9, 9, 9, 9, 9, 1, 2, 9, 9, 3, 4, 9, 9, 9, 9, 9]))] * 6 +
                      [(0, 0, 2, 2, bytes([5, 6, 7, 8]))], (8, 15))
    cw, ch, fr = read_shp(big_pips_shp(small))
    assert (cw, ch, len(fr)) == (8, 15, 7) and fr[0][:4] == (0, 2, 8, 8) and fr[6] == (0, 0, 2, 2, bytes([5, 6, 7, 8]))
    px = fr[0][4]
    assert px[0] == 9 and px[9] == 1 and px[9 + 3] == 2 and px[4 * 8 + 1] == 3 and px[6 * 8 + 6] == 4 and px[63] == 9
    print(f'selftest ok: {n} frames, {len(d)} bytes; big pips ok')

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cmd', nargs='?', choices=['selftest'])
    ap.add_argument('--out', help='folder to write the SHP files into (the dev game copy)')
    ap.add_argument('--game', help='game folder (MIX files) to build pips2qol.shp and the colour-blind art from; skipped if not given')
    a = ap.parse_args()
    if a.cmd == 'selftest': selftest(); return
    if not a.out: ap.error('--out is required')
    if not os.path.isdir(a.out): ap.error(f'not a folder: {a.out}')
    write_all(a.out)
    if a.game:
        write_pips(a.out, a.game)
        write_colorblind(a.out, a.game)
        write_ready_stars(a.out, a.game)
        write_yuri_radar(a.out, a.game)

if __name__ == '__main__':
    main()
