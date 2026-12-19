#!/usr/bin/env python3
"""Read-only Westwood MIX archive tool for Tiberian Sun / Red Alert 2 / Yuri's Revenge.

Handles plain and encrypted (RSA-wrapped Blowfish) headers and nested archives. Never writes to the game.

  python scripts/mix.py selftest
  python scripts/mix.py list  "<game>/ra2md.mix"                 # entries (nested: ra2md.mix/localmd.mix)
  python scripts/mix.py find  rulesmd.ini --game "<game>"        # every copy, in game load priority
  python scripts/mix.py extract "<game>/ra2md.mix/localmd.mix/rulesmd.ini" out.ini
  python scripts/mix.py extract-base --game "<game>" --out mod/base   # vanilla rulesmd/artmd/aimd/... (highest priority copy)
"""
import argparse, base64, os, re, struct, sys, zlib

M32 = 0xFFFFFFFF

# ------------------------------------------------------------------ filename hash (TS/RA2 "new" MIX ids)
def mix_id(name: str) -> int:
    s = name.upper().encode('ascii')
    n = len(s); a = n >> 2
    if n & 3:
        s += bytes([n - (a << 2)])
        s += bytes([s[a << 2]]) * (3 - (n & 3))
    return zlib.crc32(s) & M32

# ------------------------------------------------------------------ Blowfish (constants = hex digits of pi, computed)
_PI_WORDS = None
def _pi_words(count):
    global _PI_WORDS
    if _PI_WORDS is None or len(_PI_WORDS) < count:
        digits = count * 8 + 16
        prec = digits * 4 + 64
        one = 1 << prec
        def atan_inv(x):
            total = term = one // x; x2 = x * x; k = 1; sign = -1
            while term:
                term //= x2
                total += sign * (term // (2 * k + 1)); sign = -sign; k += 1
            return total
        pi = 16 * atan_inv(5) - 4 * atan_inv(239)
        frac = (pi - (3 << prec)) >> (prec - digits * 4)
        h = format(frac, '0%dx' % digits)
        _PI_WORDS = [int(h[i * 8:i * 8 + 8], 16) for i in range(count)]
    return _PI_WORDS[:count]

class Blowfish:
    def __init__(self, key: bytes):
        w = _pi_words(18 + 1024)
        assert w[0] == 0x243F6A88 and w[17] == 0x8979FB1B, 'pi constants wrong'
        self.P = list(w[:18]); self.S = [list(w[18 + 256 * i:18 + 256 * (i + 1)]) for i in range(4)]
        j = 0
        for i in range(18):
            d = 0
            for _ in range(4):
                d = (d << 8) | key[j % len(key)]; j += 1
            self.P[i] ^= d
        l = r = 0
        for i in range(0, 18, 2):
            l, r = self._enc(l, r); self.P[i], self.P[i + 1] = l, r
        for s in self.S:
            for i in range(0, 256, 2):
                l, r = self._enc(l, r); s[i], s[i + 1] = l, r

    def _f(self, x):
        S = self.S
        return ((((S[0][x >> 24] + S[1][(x >> 16) & 255]) & M32) ^ S[2][(x >> 8) & 255]) + S[3][x & 255]) & M32

    def _enc(self, l, r):
        P = self.P
        for i in range(16):
            l ^= P[i]; r ^= self._f(l); l, r = r, l
        l, r = r, l
        return l ^ P[17], r ^ P[16]

    def _dec(self, l, r):
        P = self.P
        for i in range(17, 1, -1):
            l ^= P[i]; r ^= self._f(l); l, r = r, l
        l, r = r, l
        return l ^ P[0], r ^ P[1]

    def _blocks(self, data, fn, fmt):
        out = bytearray()
        for o in range(0, len(data) - len(data) % 8, 8):
            l, r = struct.unpack_from(fmt, data, o)
            out += struct.pack(fmt, *fn(l, r))
        return bytes(out)

    def encrypt(self, data, fmt='>II'): return self._blocks(data, self._enc, fmt)
    def decrypt(self, data, fmt='>II'): return self._blocks(data, self._dec, fmt)

# ------------------------------------------------------------------ Westwood key derivation
# Public key published in every TS/RA2 era MIX reader (XCC, OpenRA): DER INTEGER, exponent 65537.
_WW_PUBKEY = 'AihRvNoIbTn85FZRYNZRcT+i6KpU+maCsEqr3Q5q+LDB5tH7Tz2qQ38V'

def _modulus(byteorder):
    der = base64.b64decode(_WW_PUBKEY)
    assert der[0] == 2
    return int.from_bytes(der[2:2 + der[1]], byteorder)

def blowfish_key(key_source: bytes, byteorder='big') -> bytes:
    n = _modulus(byteorder); e = 0x10001
    a1 = (n.bit_length() - 1 - 1) // 8          # XCC: len = bitlen-1; a1 = (len-1)/8
    out = bytearray(); src = key_source
    while src:
        chunk, src = src[:a1 + 1], src[a1 + 1:]
        v = pow(int.from_bytes(chunk, 'little'), e, n)
        out += v.to_bytes(a1 + 1, 'little')[:a1]
    return bytes(out[:56])

# ------------------------------------------------------------------ archive
class Mix:
    """A MIX archive at [base, base+size) inside file object f."""
    _cfg = None   # (pubkey byteorder, blowfish block format) proven to work on the first encrypted archive

    def __init__(self, f, base=0, size=None, label='?'):
        self.f, self.base, self.label = f, base, label
        if size is None:
            f.seek(0, 2); size = f.tell() - base
        self.size = size
        self.entries = {}       # id -> (offset relative to archive, size)
        self._parse()

    def _read(self, off, n):
        self.f.seek(self.base + off); b = self.f.read(n)
        if len(b) != n: raise ValueError('short read')
        return b

    def _parse(self):
        first = self._read(0, 4)
        flags = struct.unpack('<I', first)[0]
        if flags & 0xFFFF == 0 and flags in (0, 0x10000, 0x20000, 0x30000):
            if flags & 0x20000:
                self._parse_encrypted(); return
            hdr_off = 4
        else:
            hdr_off = 0     # old RA1/TD format: no flags word
        count, body = struct.unpack('<HI', self._read(hdr_off, 6))
        idx = self._read(hdr_off + 6, count * 12)
        self._load_index(count, body, idx, hdr_off + 6 + count * 12)

    def _parse_encrypted(self):
        ks = self._read(4, 80)
        cfgs = [Mix._cfg] if Mix._cfg else [(bo, fmt) for bo in ('big', 'little') for fmt in ('>II', '<II')]
        last = None
        for bo, fmt in cfgs:
            try:
                bf = Blowfish(blowfish_key(ks, bo))
                b0 = bf.decrypt(self._read(84, 8), fmt)
                count, body = struct.unpack_from('<HI', b0)
                enc_len = (6 + count * 12 + 7) & ~7
                plain = bf.decrypt(self._read(84, enc_len), fmt)
                self._load_index(count, body, plain[6:6 + count * 12], 84 + enc_len)
                Mix._cfg = (bo, fmt)
                return
            except ValueError as ex:
                last = ex; self.entries = {}
        raise ValueError(f'cannot decrypt header of {self.label}: {last}')

    def _load_index(self, count, body, idx, body_start):
        if not (0 < count < 65535) or body_start + body > self.size + 20 or len(idx) != count * 12:
            raise ValueError('not a MIX header')
        for i in range(count):
            eid, off, sz = struct.unpack_from('<III', idx, i * 12)
            if off + sz > body: raise ValueError('entry outside body')
            self.entries[eid] = (body_start + off, sz)

    def has(self, name): return mix_id(name) in self.entries
    def read(self, name):
        off, sz = self.entries[mix_id(name)]; return self._read(off, sz)
    def sub(self, name):
        off, sz = self.entries[mix_id(name)]
        return Mix(self.f, self.base + off, sz, f'{self.label}/{name}')

    def nested(self):
        """Yield (entry id, Mix) for entries that parse as archives."""
        for eid, (off, sz) in sorted(self.entries.items(), key=lambda kv: kv[1][0]):
            if sz < 16: continue
            try:
                yield eid, Mix(self.f, self.base + off, sz, f'{self.label}/{KNOWN.get(eid, "%08X" % eid)}')
            except Exception:
                pass

# Names we can show in listings (ids are hashes; names are only known if guessed).
KNOWN_NAMES = """rulesmd.ini artmd.ini aimd.ini soundmd.ini evamd.ini thememd.ini battlemd.ini mpmodesmd.ini uimd.ini
missionmd.ini mapselmd.ini keyboardmd.ini rules.ini art.ini ai.ini sound.ini eva.ini theme.ini battle.ini mpmodes.ini
ra2md.csf ra2.csf localmd.mix local.mix cachemd.mix cache.mix conqmd.mix conquer.mix genermd.mix generic.mix
isosnomd.mix isourbmd.mix isotemmd.mix isodesmd.mix isolunmd.mix isonatmd.mix isosnow.mix isourb.mix isotemp.mix
snowmd.mix urbanmd.mix temperatmd.mix desertmd.mix lunarmd.mix urbannmd.mix sidec01md.mix sidec02md.mix
audiomd.mix audio.mix cameomd.mix cameo.mix multimd.mix langmd.mix language.mix mapsmd03.mix
""".split()
KNOWN = {mix_id(n): n for n in KNOWN_NAMES}

# ------------------------------------------------------------------ the stock game
# The top-level files of Yuri's Revenge 1.001 as Steam and the EA app sell it: name (lower case), required, size in
# bytes. Required: the game doesn't start without it ("Failed to initialize"), so Setup refuses a folder that lacks it.
# gamemd.exe imports binkw32.dll; a start with every other file moved out of the dev copy reached the main menu
# (2026-12-18). Size: the same in the English, German, French, Korean and Traditional Chinese Steam editions
# (C:\BattleLab-lang plus English Steam, 2026-12-18); None where it differs by language (text, voices, films). A size
# that differs is only a soft warning: CD and Origin sizes weren't collected. mod/launcher/stockfiles.h holds the same
# table for the launcher (scripts/test-installer.py checks the two agree).
STOCK_FILES = (
    ('ra2.mix', True, 281888480), ('ra2md.mix', True, 204527696),
    ('language.mix', True, None), ('langmd.mix', True, None),
    ('multi.mix', False, 18666588), ('multimd.mix', True, 31264268),
    ('maps01.mix', False, 3823604), ('maps02.mix', False, 3170324), ('mapsmd03.mix', True, 4419780),
    ('expandmd01.mix', True, 4813968),
    ('theme.mix', False, 76862662), ('thememd.mix', False, 46859102), ('wdt.mix', False, 6181704),
    ('movies01.mix', False, None), ('movies02.mix', False, None), ('movmd03.mix', True, None),
    ('binkw32.dll', True, 286208), ('blowfish.dll', False, 225331),
)
STOCK_MIXES = {n for n, _, _ in STOCK_FILES if n.endswith('.mix')}
# Required files a CD install can leave on the Yuri's Revenge disc, in its main folder (ticket
# bug-setup-cd-install-files-on-disc; from players' guides, no disc of our own was checked).
DISC_FILES = ('multimd.mix', 'mapsmd03.mix', 'movmd03.mix')
# Loose INIs the game reads before its archives' copies: another mod's rules. Never copied, never a base.
MOD_INI = re.compile(r'^(rulesmd|artmd|aimd|mp.*md)\.ini$', re.I)


def stock_report(game):
    """What the folder lacks or has on top of the stock game: (missing required, missing other, extra .mix, size
    differs), each a list of the names as the table spells them (extra: as on disk)."""
    have = {}
    for f in os.listdir(game):
        p = os.path.join(game, f)
        if os.path.isfile(p):
            have[f.lower()] = (f, os.path.getsize(p))
    need = [n for n, req, _ in STOCK_FILES if req and n not in have]
    other = [n for n, req, _ in STOCK_FILES if not req and n not in have]
    extra = sorted(f for k, (f, _) in have.items() if k.endswith('.mix') and k not in STOCK_MIXES)
    differs = [have[n][0] for n, _, size in STOCK_FILES if size and n in have and have[n][1] != size]
    return need, other, extra, differs


# ------------------------------------------------------------------ game search
def game_mixes(game, stock_only=True):
    """Top-level archives in YR's lookup priority: expandmd99..00, ra2md.mix, then RA2 archives, then the rest.
    stock_only: only the stock game's archives (STOCK_MIXES), so another mod's expandmd##.mix in the folder never
    becomes Battle Lab's base."""
    files = {f.lower(): f for f in os.listdir(game) if f.lower().endswith('.mix') and (not stock_only or f.lower() in STOCK_MIXES)}
    order = []
    for i in range(99, -1, -1):
        k = f'expandmd{i:02d}.mix'
        if k in files: order.append(files.pop(k))
    for k in ('ra2md.mix', 'langmd.mix', 'multimd.mix'):
        if k in files: order.append(files.pop(k))
    for i in range(99, -1, -1):
        k = f'expand{i:02d}.mix'
        if k in files: order.append(files.pop(k))
    for k in ('ra2.mix', 'language.mix', 'multi.mix'):
        if k in files: order.append(files.pop(k))
    order += sorted(files.values())
    return [os.path.join(game, f) for f in order]

def find_all(game, name):
    target = mix_id(name); hits = []
    def walk(m, depth):
        if target in m.entries: hits.append(m)
        if depth < 3:
            for _, sub in m.nested(): walk(sub, depth + 1)
    for path in game_mixes(game):
        f = open(path, 'rb')
        try: walk(Mix(f, label=os.path.basename(path)), 0)
        except ValueError as ex: print(f'  skip {os.path.basename(path)}: {ex}', file=sys.stderr)
    return hits

def open_path(path):
    """'<dir>/a.mix/b.mix[/file]' -> (Mix, remaining name or None)."""
    if os.name == 'nt' and re.match(r'^/[a-zA-Z]/', path):   # Git Bash style /e/... (not auto-converted for non-existent paths)
        path = path[1] + ':' + path[2:]
    parts = re.split(r'[\\/]', path)
    for i in range(len(parts), 0, -1):
        p = os.sep.join(parts[:i])
        if os.path.isfile(p):
            m = Mix(open(p, 'rb'), label=parts[i - 1]); rest = parts[i:]
            while len(rest) > 1:
                m = m.sub(rest[0]); rest = rest[1:]
            return m, (rest[0] if rest else None)
    raise FileNotFoundError(path)

# ------------------------------------------------------------------ commands
BASE_FILES = ['rulesmd.ini', 'artmd.ini', 'aimd.ini', 'soundmd.ini', 'evamd.ini', 'thememd.ini']

def cmd_selftest(_):
    bf = Blowfish(bytes(8))
    assert bf.encrypt(bytes(8)).hex() == '4ef997456198dd78', 'Blowfish test vector failed'
    bf = Blowfish(bytes.fromhex('0123456789ABCDEFF0E1D2C3B4A59687'))
    ct = bf.encrypt(b'7654321 Now is the time for \0\0\0\0')
    assert bf.decrypt(ct) == b'7654321 Now is the time for \0\0\0\0'
    print('Blowfish test vectors OK; pubkey modulus bits:', _modulus('big').bit_length())

def cmd_list(a):
    m, rest = open_path(a.archive)
    if rest: m = m.sub(rest)
    print(f'{m.label}: {len(m.entries)} entries')
    for eid, (off, sz) in sorted(m.entries.items(), key=lambda kv: kv[1][0]):
        print(f'  {eid:08X}  {sz:>11,}  {KNOWN.get(eid, "")}')

def cmd_find(a):
    hits = find_all(a.game, a.name)
    if not hits: print(f'{a.name}: not found'); return 1
    for i, m in enumerate(hits):
        print(f'{"*" if i == 0 else " "} {m.label}/{a.name}  ({m.entries[mix_id(a.name)][1]:,} bytes)')
    print('* = copy the game actually loads')

def cmd_extract(a):
    m, rest = open_path(a.path)
    if not rest: sys.exit('path must end with a file name')
    data = m.read(rest)
    with open(a.out, 'wb') as fo: fo.write(data)
    print(f'{m.label}/{rest} -> {a.out} ({len(data):,} bytes)')

def cmd_extract_base(a):
    """The stock archives' copies only: a loose INI or another mod's archive in the game folder is that mod's, not
    the game's."""
    os.makedirs(a.out, exist_ok=True)
    for name in BASE_FILES:
        hits = find_all(a.game, name)
        if os.path.isfile(os.path.join(a.game, name)):
            print(f'  {name}: loose file in game folder left out (another mod\'s); using the game\'s archives')
        if hits:
            data = hits[0].read(name); src = hits[0].label
        else:
            print(f'  {name}: not found'); continue
        with open(os.path.join(a.out, name), 'wb') as fo: fo.write(data)
        print(f'  {name}: {len(data):,} bytes from {src}')

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest='cmd', required=True)
    s.add_parser('selftest').set_defaults(fn=cmd_selftest)
    x = s.add_parser('list'); x.add_argument('archive'); x.set_defaults(fn=cmd_list)
    x = s.add_parser('find'); x.add_argument('name'); x.add_argument('--game', required=True); x.set_defaults(fn=cmd_find)
    x = s.add_parser('extract'); x.add_argument('path'); x.add_argument('out'); x.set_defaults(fn=cmd_extract)
    x = s.add_parser('extract-base'); x.add_argument('--game', required=True); x.add_argument('--out', required=True); x.set_defaults(fn=cmd_extract_base)
    a = p.parse_args(); sys.exit(a.fn(a) or 0)

if __name__ == '__main__':
    main()
