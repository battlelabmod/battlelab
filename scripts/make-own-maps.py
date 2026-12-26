#!/usr/bin/env python3
"""Battle Lab's own two maps and one game mode, for the website's pictures of custom maps and modes (ticket
ux-site-custom-content-showcase: product wants only maps and modes we make ourselves there).

  python -I scripts/make-own-maps.py [--test] OUT_DIR

Writes "Barley Crossroads.yrm" (4 players, farmland), "White Pines.yrm" (2 players, snow) and "Big Guns.blmode" (--test: under
names with _ for a space, which test lines can't hold). The maps are drawn by
this script from nothing (no stock map is read), and the same file comes out every time. The land is flat: grass, fields, rock, ice and
roads are the game's own ground tiles, each layer with its 16 edge pieces (piece number = which of the four neighbours is another
ground: 1 = y-1, 2 = x+1, 4 = y+1, 8 = x-1; learnt from the stock maps, where it holds without an exception for rough and sand).
Two layers never touch, as the game has edge pieces only to clear ground.
"""
import base64, math, os, random, struct, sys

# First tile number of each layer and of its edge pieces (temperatmd.ini / snowmd.ini, [General] and the tile sets' order)
TILES = {'TEMPERATE': {'rough': (131, 132), 'field': (418, 419), 'green': (493, 494), 'pave': (534, 463)},
         'SNOW': {'rough': (131, 132), 'field': (696, 697), 'green': (713, 714), 'pave': (734, 749)}}
COLOURS = {'TEMPERATE': {'clear': (86, 104, 52), 'rough': (64, 84, 38), 'field': (150, 128, 78), 'green': (104, 126, 58), 'pave': (128, 126, 120)},
           'SNOW': {'clear': (206, 214, 224), 'rough': (150, 160, 140), 'field': (148, 144, 142), 'green': (150, 186, 212), 'pave': (128, 128, 130)}}
ORE, GEM = 102, 27     # the first overlay of each (OverlayTypes): 20 pictures of ore, 12 of gems
FULL = 11              # overlay data: the richest cell


class Noise:
    """Smooth value noise, 0 to 1."""
    def __init__(self, seed, step):
        r = random.Random(seed)
        self.g, self.s = [[r.random() for _ in range(80)] for _ in range(80)], step

    def __call__(self, x, y):
        x, y = x / self.s, y / self.s
        i, j = int(x), int(y)
        f = lambda t: t * t * (3 - 2 * t)
        a, b = f(x - i), f(y - j)
        g = self.g
        return (g[i][j] * (1 - a) + g[i + 1][j] * a) * (1 - b) + (g[i][j + 1] * (1 - a) + g[i + 1][j + 1] * a) * b


class Map:
    def __init__(self, name, theater, w, h, seed):
        self.name, self.theater, self.w, self.h = name, theater, w, h
        self.r = random.Random(seed)
        self.cells = [(x, y) for y in range(1, w + h + 1) for x in range(1, w + h + 1) if w + 1 <= x + y <= w + 2 * h and abs(x - y) < w]
        self.ground = {c: 'clear' for c in self.cells}
        self.overlay, self.trees, self.buildings, self.starts, self.taken = {}, {}, [], [], set()

    def at(self, right, down):
        """The cell that far right of and below the map's middle on the screen, in cells."""
        c = (self.w + 1 + self.h) / 2
        return round(c + (right + down) / 2), round(c + (down - right) / 2)

    def shown(self, x, y, edge=0):
        u, v = x - y + self.w - 1, x + y - self.w - 1
        return 8 + edge <= u < 2 * self.w - 8 - edge and 10 + edge <= v < 2 * self.h - 12 - edge

    def lay(self, kind, wanted):
        """Puts that ground where wanted(x, y) says so, never beside another layer."""
        for x, y in self.cells:
            if self.ground[x, y] == 'clear' and wanted(x, y) and all(
                    self.ground.get((x + i, y + j), 'clear') in ('clear', kind) for i in (-1, 0, 1) for j in (-1, 0, 1)):
                self.ground[x, y] = kind

    def ore(self, cx, cy, radius, first=ORE, kinds=20):
        for x, y in self.cells:
            d = math.hypot(x - cx, y - cy)
            if d <= radius - self.r.random() and self.ground[x, y] != 'pave' and (x, y) not in self.taken:
                self.overlay[x, y] = first + self.r.randrange(kinds), max(2, FULL - int(d * 2))
                self.taken.add((x, y))

    def drill(self, x, y, kind):
        self.overlay.pop((x, y), None)
        self.trees[x, y] = kind
        self.taken.add((x, y))

    def build(self, kind, x, y, w, h):
        cells = [(x + i, y + j) for i in range(-1, w + 1) for j in range(-1, h + 1)]
        inside = [(x + i, y + j) for i in range(w) for j in range(h)]
        if any(c in self.taken or c not in self.ground for c in cells) or any(self.ground[c] == 'pave' for c in inside):
            return
        self.taken.update(cells)
        self.buildings.append((kind, x, y))

    def start(self, x, y):
        self.starts.append((x, y))
        self.taken.update((x + i, y + j) for i in range(-6, 7) for j in range(-6, 7))

    def wood(self, kinds, chance):
        for x, y in self.cells:
            if (x, y) not in self.taken and self.ground[x, y] in ('clear', 'rough') and self.r.random() < chance(x, y):
                self.trees[x, y] = self.r.choice(kinds)
                self.taken.add((x, y))

    # ---- the file
    def tile(self, x, y):
        kind = self.ground[x, y]
        if kind == 'clear':
            return 0
        whole, edge = TILES[self.theater][kind]
        piece = sum(bit for i, j, bit in ((0, -1, 1), (1, 0, 2), (0, 1, 4), (-1, 0, 8)) if self.ground.get((x + i, y + j), kind) != kind)
        return edge + piece if piece else whole

    def picture(self):
        """The preview: two pixels a cell across, one down."""
        w, h = 2 * (self.w - 8), self.h - 11
        out = bytearray()
        for py in range(h):
            for px in range(w):
                u, v = 8 + px, 10 + 2 * py
                v += (u + v + self.w) % 2 == 0       # the cell whose upper half this is
                x = (u - self.w + 1 + v + self.w + 1) // 2
                y = v + self.w + 1 - x
                c = COLOURS[self.theater][self.ground.get((x, y), 'clear')]
                if (x, y) in self.overlay: c = (214, 176, 40) if self.overlay[x, y][0] >= ORE else (150, 70, 170)
                elif (x, y) in self.trees: c = tuple(k * 5 // 9 for k in c)
                elif any(0 <= x - bx < 2 and 0 <= y - by < 2 for _, bx, by in self.buildings): c = (170, 70, 52)
                out += bytes(c)
        return w, h, bytes(out)

    def text(self):
        pw, ph, preview = self.picture()
        iso = b''.join(struct.pack('<HHiBBB', x, y, self.tile(x, y), 0, 0, 0) for x, y in self.cells) + bytes(11)
        kinds, data = bytearray(b'\xff' * 262144), bytearray(262144)
        for (x, y), (kind, amount) in self.overlay.items():
            kinds[x + 512 * y], data[x + 512 * y] = kind, amount
        out = [('Basic', [f'Name={self.name}', 'Author=Battle Lab', 'NewINIFormat=4', 'MultiplayerOnly=1', 'Official=no', 'GameMode=standard',
                          'MinPlayer=2', f'MaxPlayer={len(self.starts)}', 'TiberiumGrowthEnabled=yes', 'EndOfGame=no', 'SkipScore=no', 'InitTime=10000']),
               ('Preview', [f'Size=0,0,{pw},{ph}']), ('PreviewPack', packed(lzo, preview)),
               ('Map', [f'Theater={self.theater}', f'Size=0,0,{self.w},{self.h}', f'LocalSize=4,5,{self.w - 8},{self.h - 11}']),
               ('SpecialFlags', ['TiberiumGrows=yes', 'TiberiumSpreads=yes', 'DestroyableBridges=yes', 'FogOfWar=no', 'Inert=no', 'Meteorites=no', 'IonStorms=no']),
               ('Lighting', ['Ambient=1.000000', 'Red=1.000000', 'Green=1.000000', 'Blue=1.000000', 'Ground=0.000000', 'Level=0.032000',
                             'IonAmbient=0.700000', 'IonRed=0.700000', 'IonGreen=0.700000', 'IonBlue=1.000000', 'IonGround=0.000000', 'IonLevel=0.000000']),
               ('Waypoints', [f'{i}={y * 1000 + x}' for i, (x, y) in enumerate(self.starts)]),
               ('IsoMapPack5', packed(lzo, iso)),
               ('Terrain', [f'{y * 1000 + x}={t}' for (x, y), t in sorted(self.trees.items())]),
               ('Structures', [f'{i}=Neutral,{k},256,{x},{y},64,None,0,0,1,0,0,None,None,None,1,0' for i, (k, x, y) in enumerate(self.buildings)]),
               ('OverlayPack', packed(lcw, bytes(kinds))), ('OverlayDataPack', packed(lcw, bytes(data)))]
        return ('; Made by Battle Lab: scripts/make-own-maps.py\r\n' + ''.join(f'[{s}]\r\n' + '\r\n'.join(l) + '\r\n\r\n' for s, l in out)).encode('ascii')


def lzo(b):
    """LZO1X without packing: the bytes as they are, then the end mark."""
    n = len(b)
    if n < 239:
        return bytes([17 + n]) + b + b'\x11\0\0'
    zeros, last = divmod(n - 18, 255)
    if not last: zeros, last = zeros - 1, 255
    return bytes(1 + zeros) + bytes([last]) + b + b'\x11\0\0'


def lcw(b):
    out, i = bytearray(), 0
    while i < len(b):
        n = 1
        while i + n < len(b) and b[i + n] == b[i]: n += 1
        if n > 3:
            out += struct.pack('<BHB', 0xFE, n, b[i])
            i += n
            continue
        j = i
        while j < len(b) and j - i < 63 and b[j:j + 4] != b[j:j + 1] * 4: j += 1
        out += bytes([0x80 | j - i]) + b[i:j]
        i = j
    return bytes(out) + b'\x80'


def packed(pack, b):
    raw = b''
    for i in range(0, len(b), 8192):
        part = b[i:i + 8192]
        p = pack(part)
        raw += struct.pack('<HH', len(p), len(part)) + p
    t = base64.b64encode(raw).decode()
    return [f'{i // 70 + 1}={t[i:i + 70]}' for i in range(0, len(t), 70)]


def barley():
    m = Map('Barley Crossroads', 'TEMPERATE', 72, 68, 11)
    cx, cy = m.at(0, 0)
    m.lay('pave', lambda x, y: abs(x - cx) < 2 or abs(y - cy) < 2)
    for right, down in ((-36, -36), (36, -36), (-36, 36), (36, 36)):
        m.start(*m.at(right, down))
    # The fields: strips on both sides of the roads
    for i, j in ((1, 1), (1, -1), (-1, 1), (-1, -1)):
        for k in range(3):
            fx, fy = cx + i * (11 + 9 * k), cy + j * 9
            m.lay('field' if k % 2 == 0 else 'green', lambda x, y: abs(x - fx) <= 3 and abs(y - fy) <= 5)
    n = Noise(5, 7)
    m.lay('rough', lambda x, y: n(x, y) > 0.60)
    for right, down in ((-36, -36), (36, -36), (-36, 36), (36, 36)):
        x, y = m.at(right * 0.62, down * 0.95)
        m.ore(x, y, 5)
        m.drill(x, y, 'TIBTRE02')
    # The village at the crossroads
    for kind, i, j, w, h in (('CAHSE01', 4, 4, 3, 2), ('CAHSE02', -8, 4, 3, 2), ('CAHSE01', 4, -7, 3, 2), ('CAHSE02', -8, -7, 3, 2)):
        m.build(kind, cx + i, cy + j, w, h)
    for i, j in ((1, 1), (-1, -1), (1, -1), (-1, 1)):
        m.build('CAFRMA', cx + i * 7, cy + j * 17, 2, 2)
        m.build('CABARN02', cx + i * 11, cy + j * 17, 2, 2)
        m.build('CAFARM02', cx + i * 7, cy + j * 21, 1, 1)
        m.build('CAOILD', cx + i * 30, cy + j * 4, 2, 2)
    n2 = Noise(23, 6)
    m.wood(['TREE01', 'TREE02', 'TREE03', 'TREE04', 'TREE05', 'TREE06', 'TREE07', 'TREE08', 'TREE10', 'TREE11', 'TREE12'],
           lambda x, y: 0.45 if n2(x, y) > 0.68 else 0.012)
    return m


def pines():
    m = Map('White Pines', 'SNOW', 58, 62, 7)
    cx, cy = m.at(0, 0)
    edge = Noise(3, 5)
    m.lay('green', lambda x, y: math.hypot((x - y) * 0.7, (x + y - cx - cy) * 0.95) < 15 + 8 * edge(x, y))     # the frozen lake
    for right, down in ((-30, -34), (30, 34)):
        m.start(*m.at(right, down))
    n, n1 = Noise(8, 6), Noise(19, 6)
    m.lay('field', lambda x, y: n(x, y) > 0.66)
    m.lay('rough', lambda x, y: n1(x, y) > 0.66)
    for s in (-1, 1):
        x, y = m.at(s * 14, s * 38)
        m.ore(x, y, 5)
        m.drill(x, y, 'TIBTRE01')
        x, y = m.at(s * 36, s * 12)
        m.ore(x, y, 4)
        m.drill(x, y, 'TIBTRE01')
        x, y = m.at(-s * 30, s * 26)
        m.ore(x, y, 3, GEM, 12)
        m.build('CAOILD', *m.at(-s * 34, s * 6), 2, 2)
        m.build('CAOILD', *m.at(-s * 12, s * 34), 2, 2)
        m.build('CAFRMA', *m.at(s * 4, s * 26), 2, 2)
        m.build('CAHSE01', *m.at(s * 10, s * 24), 3, 2)
    n2 = Noise(31, 5)
    m.wood(['TREE24', 'TREE25', 'TREE23', 'TREE26', 'TREE22', 'TREE27', 'TREE21'], lambda x, y: 0.5 if n2(x, y) > 0.62 else 0.02)
    return m


MODE = """; Made by Battle Lab: scripts/make-own-maps.py
[Mode]
Name=Big Guns
Base=Battle
AI=yes
Tooltip=Armies start with the heaviest tanks of their side

; Which units a player gets at the start of a match. The usual tanks step back...
[MTNK]
AllowedToStartInMultiplayer=no
[HTNK]
AllowedToStartInMultiplayer=no
[LTNK]
AllowedToStartInMultiplayer=no

; ...for the big ones.
[SREF]
AllowedToStartInMultiplayer=yes
[BFRT]
AllowedToStartInMultiplayer=yes
[APOC]
AllowedToStartInMultiplayer=yes
[TTNK]
AllowedToStartInMultiplayer=yes
[TELE]
AllowedToStartInMultiplayer=yes
[YTNK]
AllowedToStartInMultiplayer=yes
"""


def main():
    args = [a for a in sys.argv[1:] if a != '--test']
    if len(args) != 1:
        sys.exit(__doc__)
    out = args[0]
    os.makedirs(out, exist_ok=True)
    files = {f'{m.name}.yrm': m.text() for m in (barley(), pines())}
    files['Big Guns.blmode'] = MODE.replace('\n', '\r\n').encode('ascii')
    for name, data in files.items():
        if '--test' in sys.argv:
            name = name.replace(' ', '_')
            if name.endswith('.blmode'): data = b'; Battle Lab test file\r\n' + data     # yrbot deletepacks removes only such packs
        with open(os.path.join(out, name), 'wb') as f:
            f.write(data)
        print(f'{name}: {len(data):,} bytes')


if __name__ == '__main__':
    main()
