"""netpeer: a stand-in second player for one-PC multiplayer tests.

Speaks the game's Network-lobby protocol over UDP, the way our wsock32 layer (mod/engine/net) carries it.
The game must run with YRQOL_NET_PEERPORT=<our port> so its broadcasts are copied to us (ipxemu-style LAN
can't share the game's port 5000 on one PC). Design: docs/MULTIPLAYER-ONLINE.md.

Packet = 20-byte header + payload (475 bytes for lobby messages):
  0  u32  checksum: rotate-left-1-and-add over little-endian u32 words of bytes 4.., tail zero-padded
  4  u16  magic 0x1236
  6  u8   code: 0 = data, wants an ack; 1 = data, no ack (broadcasts); 2 = ack
  8  u32  packet id (sequence)
  18 u16  0xAA04 (constant in every packet seen)
  20 u32  command (Westwood NetCommandType: 0 query game, 1 answer game, 2 query player, 3 answer player,
          4 chat announce, ...)
  24      player name (ASCII, zero padded)

Online: with --zt-join-dir DIR --zt-secret S (join the game's session; DIR = the game's
zerotier identity folder), --zt-code CODE or --zt-host SECRET, netpeer starts tools/bin/net-qol/ztbridge.exe (a
second ZeroTier identity running our transport, mod/engine/net/zt.c) and talks through it instead of loopback UDP.
Addresses are then "zt:<virtual address>"; the default destination is every member (the lobby's broadcasts).
It waits for the bridge's "zt: connected" (joiner) or "waiting for joiners" (host) line before the mode runs.
Version gate: the bridge tells the host our identity = the game folder's gameplay files
(--zt-game-dir, default the dev folder) + mod/VERSION; --fake-version X / --fake-files GROUP make it differ, and a
refused bridge prints "zt: the host refused us" (then netpeer ends: nothing more can happen).

usage:
  python -I tools/netpeer/netpeer.py announce NAME [SECONDS] [--port 5001] [--game 127.0.0.1:5000]
  python -I tools/netpeer/netpeer.py listen [SECONDS] [--port 5001]
Prints one line per packet received ("recv cmd=N name=... from=...").
"""
# What's in this file, in order (each part starts with a "# ------ name" line):
#   lobby packets    the Network lobby's packet format: checksum, build, parse
#   Peer             one stand-in player in the lobby (directly, or through ZeroTier with zt=)
#   match packets    in-match packet format and the match file our layer writes
#   save transfer    the save-transfer datagrams, built as mod/engine/net/savexfer.c builds them
#   Match            the in-match side of a null player: loading, lockstep frames, stalls
#   lobby text       chat text, room ids and lobby payloads
#   main             the commands listed above
import argparse
import hashlib
import random
import socket
import struct
import os
import sys
import time

# ------------------------------------------------------------------ lobby packets
MAGIC = 0x1236
LOBBY_LEN = 475
HEADER_LEN = 20

CMD_NAMES = {0: 'query_game', 1: 'answer_game', 2: 'query_player', 3: 'answer_player', 4: 'chat_announce'}


def checksum(body: bytes) -> int:
    s = 0
    if len(body) % 4:
        body = body + b'\0' * (4 - len(body) % 4)
    for (v,) in struct.iter_unpack('<I', body):
        s = ((((s << 1) | (s >> 31)) & 0xFFFFFFFF) + v) & 0xFFFFFFFF
    return s


def packet(code: int, pid: int, payload: bytes) -> bytes:
    hdr = struct.pack('<HBBI', MAGIC, code, 0, pid) + b'\0' * 6 + b'\x04\xaa'
    body = hdr + payload
    return struct.pack('<I', checksum(body)) + body


def parse(data: bytes):
    if len(data) < HEADER_LEN:
        return None
    crc, magic, code, _, pid = struct.unpack_from('<IHBBI', data)
    if magic != MAGIC or crc != checksum(data[4:]):
        return None
    out = {'code': code, 'id': pid, 'len': len(data)}
    if len(data) >= 24 + 1:
        out['cmd'] = struct.unpack_from('<I', data, 20)[0]
        out['name'] = data[24:24 + 32].split(b'\0', 1)[0].decode('latin-1')
    return out


ROOT = __file__.rsplit('tools', 1)[0]
BRIDGE = ROOT + 'tools/bin/net-qol/ztbridge.exe'
BRIDGE_ID = ROOT + 'tools/bin/net-qol/zt-peer'   # the netpeer's own ZeroTier identity (gitignored)
BRIDGES = []   # running bridges: each says goodbye and exits when its stdin closes
STOP_FILE = ''   # --stop-file: once this file exists the run ends as if its seconds were up (yrbot peerstop)


def running(end):
    return time.time() < end and not (STOP_FILE and os.path.exists(STOP_FILE))


# ------------------------------------------------------------------ Peer
class Peer:
    def __init__(self, port: int, game: str, zt=None, ident=None, zt_id=None, zt_port=9995, bind='127.0.0.1'):
        host, gport = game.split(':')
        self.game = (host, int(gport))
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for tries in range(40):   # a netpeer that just ended may still hold the port for a moment
            try:
                self.sock.bind((bind, port))
                break
            except OSError:
                if tries == 39:
                    raise
                time.sleep(0.25)
        self.sock.settimeout(0.05)
        self.pid = random.randint(1, 1 << 20)
        self.zt = None
        self.ident = ident or {}
        self.zt_id, self.zt_port = zt_id or BRIDGE_ID, zt_port
        if zt:
            self.start_bridge(port, zt)

    def start_bridge(self, port: int, zt):
        """zt = ['host', SECRET] | ['join', CODE] | ['join-dir', DIR, SECRET]. Waits until the session is up."""
        import subprocess
        import threading
        os.makedirs(self.zt_id, exist_ok=True)
        bport = port + 100
        env = dict(os.environ)
        env.update({'ZTB_' + k.upper(): v for k, v in self.ident.items() if v})
        self.bridge = subprocess.Popen([BRIDGE, self.zt_id, str(self.zt_port), str(bport), str(port)] + zt + ['600'],
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                       text=True, creationflags=0x08000000, env=env)
        ready = threading.Event()
        self.refused = False

        def relay():
            waits = 0
            for line in self.bridge.stdout:
                print(line.rstrip(), flush=True)
                if line.startswith('zt: waiting for the host to let us in'):   # once per stay at the door
                    waits += 1
                    print(f'door waits {waits}', flush=True)
                if line.startswith('zt: connected') or 'waiting for joiners' in line or '(no session yet)' in line:
                    ready.set()
                if line.startswith('zt: the host refused us') or line.startswith("zt: the host didn't let us in") \
                        or line.startswith("zt: the host's game is for friends only"):
                    self.refused = True
                    ready.set()
        threading.Thread(target=relay, daemon=True).start()
        BRIDGES.append(self.bridge)   # closed and waited for at the end (main's finally)
        self.zt = ('127.0.0.1', bport)
        self.game = ('zt:ffffffff', 5000)
        if not ready.wait(90):
            print('zt: not connected after 90 s', flush=True)
            sys.exit(1)
        if self.refused:
            # --zt-inject: the bridge sends its frames once refused (15, one a second): keep it running meanwhile
            time.sleep(18.0 if self.ident.get('inject') else 1.0)   # let the notice line through
            print('refused by the host: done', flush=True)
            sys.exit(0)

    lag = 0.0   # seconds added before each packet we send (artificial lag for ping tests)
    # A bad link: --jitter adds 0..J s more to each packet we send (packets can overtake
    # one another, as on the internet), --loss-out / --loss-in drop that share of what we send / hear. They act only
    # once a match starts (impair = True in Match.start), so the lobby's join steps stay clean and the test is about
    # the match. Their own random numbers (--net-seed), so a run can be repeated.
    jitter, loss_out, loss_in, impair = 0.0, 0.0, 0.0, False
    net_rng = random.Random(1)
    dropped_out = dropped_in = 0

    def _out(self, data: bytes, to):
        if self.zt:   # through the bridge: [u32 destination virtual address][u16 socket][packet]
            data = struct.pack('>IH', int(to[0][3:], 16), to[1]) + data
            to = self.zt
        delay = self.lag
        if self.impair:
            if self.loss_out and self.net_rng.random() < self.loss_out:
                self.dropped_out += 1
                return
            if self.jitter:
                delay += self.net_rng.uniform(0, self.jitter)
        if delay:
            import threading
            threading.Timer(delay, self.sock.sendto, (data, to)).start()
        else:
            self.sock.sendto(data, to)

    def send(self, code: int, payload: bytes, to=None):
        self.pid += 1
        self._out(packet(code, self.pid, payload), to or self.game)

    def ack(self, pid: int, to):
        hdr = struct.pack('<HBBI', MAGIC, 2, 0, pid) + b'\0' * 6 + b'\x04\xaa'
        self._out(struct.pack('<I', checksum(hdr)) + hdr, to)

    def pump(self, until: float, on_packet=None):
        while time.time() < until:
            try:
                data, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except ConnectionResetError:
                continue
            if self.zt:
                if addr != self.zt or len(data) < 6:
                    continue
                vaddr, sock = struct.unpack_from('>IH', data)
                data, addr = data[6:], (f'zt:{vaddr:08x}', sock)
            if self.impair and self.loss_in and self.net_rng.random() < self.loss_in:
                self.dropped_in += 1   # --loss-in: lost on the way to us
                continue
            p = parse(data)
            if p:   # a packet of the game's own (not a map's or a pack's): how long was it silent? (pack_raw)
                now = time.time()
                self.quiet = max(getattr(self, 'quiet', 0), now - getattr(self, 'heard_at', now))
                self.heard_at = now
            if not p and getattr(self, 'raw', None):
                self.raw(data, addr)
                continue
            if not p:
                print(f'recv junk len={len(data)} from={addr[0]}:{addr[1]}', flush=True)
                continue
            if getattr(self, 'mute', False):   # a vanished player: no acks, no prints; the mode still sees packets
                if on_packet:
                    on_packet(p, data, addr)
                continue
            if p['code'] == 0:
                self.ack(p['id'], addr)
            if p['code'] != 2:
                cmd = p.get('cmd')
                print(f"recv code={p['code']} cmd={cmd}({CMD_NAMES.get(cmd, '?')}) name={p.get('name', '')} "
                      f"from={addr[0]}:{addr[1]}", flush=True)
            if getattr(self, 'dump', None):
                self.dump(p, data, addr)
            if on_packet:
                on_packet(p, data, addr)


# ------------------------------------------------------------------ match packets
GAME_MAGIC = 0xAA04   # in-match packets: [u32 checksum][u16 0xAA04][u8 code][u8 0][u32 id][6 zero][payload]
GAME_HEADER = 18
# Data bytes of each order type (gamemd 0x8208EC), as they follow one another in a match packet's frame event.
ORDER_SIZES = bytes.fromhex('00050504171805050005051000040c0c0c050800100505040400000107000a04050200040468400004050a0005040c00')


def game_packet(code: int, pid: int, payload: bytes, magic: int = GAME_MAGIC) -> bytes:
    body = struct.pack('<HBBI', magic, code, 0, pid) + b'\0' * 6 + payload
    return struct.pack('<I', checksum(body)) + body


# The save transfer of a rejoin (mod/engine/net/savexfer.c): "YQSV", type, version,
# body length (u16), body, FNV-1a 32 of everything before.
SX_OFFER, SX_DATA, SX_ACK, SX_GO, SX_GOACK, SX_CANCEL = 1, 2, 3, 4, 5, 6
# The Ready step after a rejoin's load (step 3b-1): "my player's Ready for the load with this id", repeated until
# acknowledged. The game keeps it by the sender's address and the load's id. Step 3b-2: id, state (1 ready, 0 not
# ready), a number that grows with every press; READYACK id + number. A "not ready" numbered above 4 (a third
# take-back) is taken as "ready" by every game.
SX_READY, SX_READYACK = 7, 8
# The request (step 3b-1): a restarted game asks the players of its match file to get back in (match id, its house, a
# try number, once a second); a player answers 1 dropped, 2 ended or 3 heard (a save is coming).
SX_ASK, SX_ANSWER = 9, 10
VERDICTS = {1: 'dropped', 2: 'ended', 3: 'heard'}
# Chat in the waiting boxes (step 3b-2 part 7): CHAT number (u32) + printable text (at most 80),
# repeated until CHATACK number; the game shows a line once per sender and number.
SX_CHAT, SX_CHATACK = 11, 12
SX_CHUNK = 1024


def read_match_file(path):
    """The game's match file (Phobos NetRejoin.cpp, BLMATCH.NET): (match id, the game's own house), or None."""
    try:
        with open(path, 'rb') as f:
            data = f.read()
    except OSError:
        return None
    # version 1 = a LAN match; version 2 = an online match, the same plus 16 bytes of room code
    if (len(data), data[4:5]) not in ((12 + 8 * 48, b'\x01'), (12 + 8 * 48 + 16, b'\x02')) or data[:4] != b'BLMF':
        return None
    return struct.unpack_from('<I', data, 8)[0], data[5]


# ------------------------------------------------------------------ save transfer
def fnv32(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def sx_build(kind: int, body: bytes) -> bytes:
    f = b'YQSV' + bytes([kind, 1]) + struct.pack('<H', len(body)) + body
    return f + struct.pack('<I', fnv32(f))


def sx_parse(data: bytes):
    if len(data) < 12 or data[:4] != b'YQSV' or data[5] != 1:
        return None
    n = struct.unpack_from('<H', data, 6)[0]
    if n != len(data) - 12 or struct.unpack_from('<I', data, 8 + n)[0] != fnv32(data[:8 + n]):
        return None
    return data[4], data[8:8 + n]


def marker_for(rid: int) -> int:
    """The match-packet number every PC switches to when it loads the save with this id (Reconnect.cpp,
    QoL::NetMarkerFor): a function of the id alone."""
    m = 0x8000 | (rid & 0x7FFF)
    while m in (0xCDEF, GAME_MAGIC):
        m = 0x8000 | ((m + 1) & 0x7FFF)
    return m


# ------------------------------------------------------------------ map transfer
# A custom map from a room's host to a joiner (mod/engine/net/mapxfer.c): "YQMP", type, version 1, body length (u16),
# body, FNV-1a 32 of everything before. REQ joiner->host (id, length, file name[64], digest[34]); OFFER host->joiner
# (id, size, chunk size u16, SHA-256); DATA (id, chunk index, bytes); ACK joiner->host (id, lowest missing chunk, state
# 0 receiving / 1 all there / 2 stop); REFUSE (id, reason); CANCEL (id).
MX_REQ, MX_OFFER, MX_DATA, MX_ACK, MX_REFUSE, MX_CANCEL = 1, 2, 3, 4, 5, 6
# The same datagrams carry a custom game mode pack (custom modes G2 step 2) with 0x10 in the type: REQ (id, SHA-256),
# then OFFER / DATA / ACK / REFUSE / CANCEL as for a map.
MX_MODE = 0x10
MX_CHUNK = 1024
MX_WINDOW = 64


def mx_build(kind: int, body: bytes) -> bytes:
    f = b'YQMP' + bytes([kind, 1]) + struct.pack('<H', len(body)) + body
    return f + struct.pack('<I', fnv32(f))


def mx_parse(data: bytes):
    if len(data) < 12 or data[:4] != b'YQMP' or data[5] != 1:
        return None
    n = struct.unpack_from('<H', data, 6)[0]
    if n != len(data) - 12 or struct.unpack_from('<I', data, 8 + n)[0] != fnv32(data[:8 + n]):
        return None
    return data[4], data[8:8 + n]


# A random map's sixteen numbers in the host's room text "BLR1,...": (range, place in the digest), in the text's order
# (RandomMapRoom.cpp Fields).
RANDOM_MAP = [((0, 3), 11), ((0, 3), 12), ((2, 8), 6), ((0, 65535), 15), ((0, 4), 1), ((0, 1), 0), ((0, 3), 4), ((0, 100), 14),
              ((0, 100), 3), ((0, 100), 13), ((0, 100), 5), ((1, 100), 7), ((0, 100), 8), ((0, 100), 9), ((0, 100), 10), ((0, 3), 2)]


def random_map_lacks(options: str, numbers: str | None) -> bool:
    """A real joiner can't play the options' random map: the host's numbers for it aren't here (or are another map's)."""
    import re
    m = re.search(r',RandMap\.Sed,([^:,]+):', options, re.I)
    if not m:
        return False
    v = (numbers or '').split(',')
    if len(v) != 16 or not all(x.isdigit() and lo <= int(x) <= hi for x, ((lo, hi), _) in zip(v, RANDOM_MAP)):
        return True
    total = 0
    for _, x in sorted((place, int(x)) for x, (_, place) in zip(v, RANDOM_MAP)):
        total = ((total << 1) + x + (total >> 31)) & 0xFFFFFFFF
    return f'{total:08X}' != m[1]


def options_name(title: str) -> bytes:
    """A map's name as the room options carry it (gamemd 0x7B82E0): UTF-16 with its end, 7 bits a byte, lowest first, bit 7
    set on every byte but the last. In title: _ = a space, %XX and %uXXXX = that character."""
    import re
    text = re.sub(r'%u([0-9A-Fa-f]{4})|%([0-9A-Fa-f]{2})', lambda m: chr(int(m.group(1) or m.group(2), 16)), title.replace('_', ' '))
    bits = [(c >> n) & 1 for c in text.encode('utf-16-le') + b'\0\0' for n in range(8)]
    out = bytes(sum(b << n for n, b in enumerate(bits[i:i + 7])) | (0x80 if i + 7 < len(bits) else 0) for i in range(0, len(bits), 7))
    return out.rstrip(b'\0')


def stock_map(game_dir: str, name: str) -> bytes:
    """A stock multiplayer map, read from the game's own MIX archive NAME.mmx in game_dir (in memory only, never
    written into the repository): its largest entry that holds [IsoMapPack5], as scripts/test-launcher.py takes it."""
    import importlib.util
    spec = importlib.util.spec_from_file_location('mixtool', ROOT + 'scripts/mix.py')
    mix = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mix)
    with open(os.path.join(game_dir, name + '.mmx'), 'rb') as f:
        m = mix.Mix(f)
        best = max((m._read(off, size) for off, size in m.entries.values()), key=len)
    if b'[IsoMapPack5]' not in best:
        raise SystemExit(f'netpeer: {name}.mmx holds no map')
    return best


def odd_overlays(data: bytes, number: int = 254) -> bytes:
    """The map with overlay NUMBER, which the game has no overlay for, on every cell (and no overlay data)."""
    import base64
    import re
    import struct
    form = re.search(rb'(?mi)^NewINIFormat=(\d+)', data)
    if not form or not 1 < int(form.group(1)) < 5:
        raise SystemExit('netpeer: odd_overlays wants a map with one byte per overlay (NewINIFormat 2 to 4)')

    def section(name, value):
        # 32 chunks of 8,192 bytes, each one long fill (LCW: FE, count, value) and the end byte 80
        lcw = struct.pack('<BHBB', 0xFE, 8192, value, 0x80)
        text = base64.b64encode((struct.pack('<HH', len(lcw), 8192) + lcw) * 32)
        lines = [text[i:i + 70] for i in range(0, len(text), 70)]
        return b'[' + name + b']\r\n' + b''.join(b'%d=%s\r\n' % (i + 1, s) for i, s in enumerate(lines)) + b'\r\n'

    for name, value in ((b'OverlayPack', number), (b'OverlayDataPack', 0)):
        data, n = re.subn(rb'(?ms)^\[' + name + rb'\][^\n]*\n.*?(?=^\[|\Z)', lambda m: section(name, value), data)
        if n != 1:
            raise SystemExit(f'netpeer: the map has {n} sections {name.decode()}')
    return data


def mission_map(data: bytes) -> bytes:
    """The map with the [Basic] lines of a single-player mission: MultiplayerOnly=0 and Player=<house> (kind mission)."""
    import re

    def basic(m):
        body = re.sub(rb'(?mi)^(MultiplayerOnly|Player)=[^\n]*\n', b'', m.group(2))
        return m.group(1) + b'MultiplayerOnly=0\r\nPlayer=Americans\r\n' + body

    data, n = re.subn(rb'(?ms)^(\[Basic\][^\n]*\n)(.*?)(?=^\[|\Z)', basic, data)
    if n != 1:
        raise SystemExit(f'netpeer: the map has {n} [Basic] sections')
    return data


def foreign_map(data: bytes, noart: bool = False) -> bytes:
    """The map with objects of another mod near the first start position: one line each in [Units], [Infantry], [Aircraft],
    [Structures] and [Terrain] with a name the game doesn't have (kind foreign); noart: names the map's own type lists add,
    with rules and no picture in the game (kind noart)."""
    import re

    def add(name: str, lines: list[str]) -> None:
        nonlocal data
        text = ''.join(l + '\r\n' for l in lines).encode()
        head = re.compile(rb'(?m)^\[' + name.encode() + rb'\][^\n]*\n')
        data = head.sub(lambda m: m.group(0) + text, data, count=1) if head.search(data) else data + b'\r\n[' + name.encode() + b']\r\n' + text

    at = int(re.search(rb'(?ms)^\[Waypoints\].*?^0=(\d+)', data).group(1))
    x, y = at % 1000, at // 1000
    add('Units', [f'990=Neutral,BLXTANK,256,{x + 3},{y},64,Guard,None,0,-1,0,-1,1,0'])
    add('Infantry', [f'990=Neutral,BLXMAN,256,{x},{y + 3},0,Guard,64,None,0,-1,0,1,0'])
    add('Aircraft', [f'990=Neutral,BLXJET,256,{x + 3},{y + 3},64,Guard,None,0,-1,1,0'])
    add('Structures', [f'990=Neutral,BLXHUT,256,{x - 4},{y},64,None,1,0,1,0,0,None,None,None,1,0'])
    if noart:
        for types, name, more in (('VehicleTypes', 'BLXTANK', ['Speed=5', 'Locomotor={4A582741-9839-11d1-B709-00A024DDAFD1}']), ('InfantryTypes', 'BLXMAN', ['Speed=4']),
                                  ('AircraftTypes', 'BLXJET', ['Speed=10']), ('BuildingTypes', 'BLXHUT', [])):
            add(types, [f'990={name}'])
            add(name, ['UIName=Name:' + name, 'Name=' + name, 'Strength=300', 'Armor=light', 'Sight=5', 'Cost=500', 'TechLevel=1', 'Owner=Americans'] + more)
    else:
        add('Terrain', [f'{(y - 3) * 1000 + x}=BLXTREE'])
    return data


def terrain_map(data: bytes, tile: int = 5000) -> bytes:
    """The map with one more terrain block whose record puts tile number TILE, which no theater of the game has, on a cell:
    what a map made with a fan-made terrain pack looks like to the game (kind terrain)."""
    import base64
    import re

    def longer(m):
        raw = base64.b64decode(b''.join(l.split(b'=', 1)[1].strip() for l in m.group(2).splitlines() if b'=' in l))
        record = struct.pack('<HHiBBB', 50, 50, tile, 0, 0, 0)
        # LZO1X, stored; first, as the map's own data ends with cell 0,0, where the game stops reading
        raw = struct.pack('<HH', len(record) + 4, len(record)) + bytes([17 + len(record)]) + record + b'\x11\0\0' + raw
        text = base64.b64encode(raw)
        return m.group(1) + b''.join(b'%d=%s\r\n' % (i // 70 + 1, text[i:i + 70]) for i in range(0, len(text), 70)) + b'\r\n'

    data, n = re.subn(rb'(?ms)^(\[IsoMapPack5\][^\n]*\n)(.*?)(?=^\[|\Z)', longer, data)
    if n != 1:
        raise SystemExit(f'netpeer: the map has {n} terrain sections')
    return data


def first_expansion_tile(data: bytes) -> int:
    """The first tile number past the stock ones of the map's theater (mapcheck.h mc_theaters): the Terrain Expansion has it."""
    import re
    m = re.search(rb'(?mi)^Theater=(\w+)', data)
    return {'TEMPERATE': 838, 'SNOW': 964, 'URBAN': 1081, 'DESERT': 726, 'NEWURBAN': 1175, 'LUNAR': 198}[m.group(1).decode().upper() if m else 'TEMPERATE']


def client_map(data: bytes, nodigest: bool) -> bytes:
    """The map as community map tools for other clients write it (makemap client / nodigest)."""
    import re
    data = re.sub(rb'(?m)^(GameMode|Name|MinPlayer|MaxPlayer|Briefing)=[^\r\n]*\r?\n', b'', data)
    basic = (b'[Basic]\r\nName=' + (b'Bare Map' if nodigest else b'Client Map') + b'\r\nGameMode='
             + (b'standard' if nodigest else b'Battle, YR Ladder Maps') + b'\r\nMinPlayer=1\r\nMaxPlayer=2\r\nBriefing=' + b'word ' * 130 + b'\r\n')
    data = re.sub(rb'(?m)^\[Basic\][ \t]*\r?\n', lambda m: basic, data, count=1)
    if nodigest:
        return re.sub(rb'(?ms)^\[Digest\].*?(?=^\[|\Z)', b'', data)
    # What crashed the game on real community maps: a warhead line with fewer than the 11 armour types, a list that ends
    # in a comma, a lamp with range 0, an AI trigger line cut short,
    # construction yards no computer player can plan, and reinforcements (both kinds) for a start position nobody plays, 2 s into the match,
    # a unit that follows one the game doesn't create (an owner that doesn't exist), and an aircraft of the map's own with no picture.
    start = int(re.search(rb'(?ms)^\[Waypoints\].*?^0=(\d+)', data).group(1))
    x, y = start % 1000, start // 1000
    points = re.search(rb'(?ms)^\[Waypoints\][^\n]*\n(.*?)(?=^\[|\Z)', data).group(1)
    starts = [int(m) for m in re.findall(rb'(?m)^[0-7]=(\d+)', points)]   # the player's is one of them
    team = (b'Max=1', b'Full=0', b'Name=BL', b'Group=-1', b'House=<Player @ H>', b'Script=BLSCRIPT', b'Priority=5',
            b'Waypoint=A', b'TaskForce=BLTASK', b'VeteranLevel=1', b'MindControlDecision=0')
    for section, lines in ((b'SA', (b'Verses=100%,80%',)),
                           (b'Units', (b'990=BLNobody,HTNK,256,%d,%d,64,Guard,None,0,-1,0,-1,1,0' % (x + 3, y),
                                       b'991=Neutral,HTNK,256,%d,%d,64,Guard,None,0,-1,0,0,1,0' % (x + 3, y + 3))),
                           (b'AircraftTypes', (b'990=BLXJET',)),
                           (b'BLXJET', (b'UIName=Name:BLXJET', b'Name=BLXJET', b'Strength=300', b'Armor=light', b'Sight=5', b'Cost=500', b'TechLevel=1',
                                        b'Owner=Americans', b'Speed=10')),
                           (b'Aircraft', tuple(b'99%d=Neutral,BLXJET,256,%d,%d,64,Guard,None,0,-1,1,0' % (i, p % 1000 + 3, p // 1000 + 3) for i, p in enumerate(starts))),
                           (b'CABHUT', (b'LightVisibility=0', b'LightIntensity=0.1')),   # a 1x1 building on this map
                           *((yard, (b'TechLevel=11',)) for yard in (b'GACNST', b'NACNST', b'YACNST')),   # no base plan
                           (b'E1', (b'VeteranAbilities=STRONGER,FIREPOWER,',)),
                           (b'Triggers', (b'BLTRIG=Americans,<none>,BL,0,1,1,1,0',)),
                           (b'Events', (b'BLTRIG=1,13,0,2',)),
                           (b'Actions', (b'BLTRIG=2,80,1,BLTEAM,0,0,0,0,A,107,1,BLTEAM,0,0,0,0,A',)),
                           (b'Tags', (b'BLTAG=0,BL,BLTRIG',)),
                           (b'TeamTypes', (b'900=BLTEAM',)), (b'BLTEAM', team),
                           (b'TaskForces', (b'900=BLTASK',)), (b'BLTASK', (b'Name=BL', b'0=2,E1', b'Group=-1')),
                           (b'ScriptTypes', (b'900=BLSCRIPT',)), (b'BLSCRIPT', (b'Name=BL', b'0=5,5')),
                           # an AI trigger cut short after its house: the game's reader looks at every value it needs and drops the
                           # rest of the line, so the map loads
                           (b'AITriggerTypes', (b'BLAITRIG=BL,BLTEAM,<all>',))):
        text = b''.join(line + b'\r\n' for line in lines)
        data, n = re.subn(rb'(?m)^\[' + section + rb'\][ \t]*\r?\n', lambda m: m.group(0) + text, data, count=1)
        if not n:
            data += b'\r\n[' + section + b']\r\n' + text
    return data


def map_digest(data: bytes) -> str:
    """The value of [Digest] 1= of a map file: what the game compares with the room options' digest."""
    import re
    m = re.search(rb'(?ms)^\[Digest\]\s*$.*?^1=([^\r\n;]*)', data)
    return m.group(1).strip().decode('latin-1') if m else ''


# ------------------------------------------------------------------ Match
class Match:
    """The in-match side of a null player.

    After the host's start (cmd 11) both sides load and report progress (cmd 15, u32 percent at offset 67; 100 sent
    with an ack = loaded). Then the lockstep: every packet carries one 14-byte frame event first (the game's
    0x649CA0 / 0x64A000), [u8 type][u8 0][u8 house][u32 frame][u32 CRC][u16 command count][u8 delay], type 0x19
    FRAMESYNC (nothing to send) or 0x1C FRAMEINFO (followed by the sender's compressed events, 0x64B660). A player's
    game runs frame F only once it has every player's frame event for F. We answer each of the host's frame events
    with our own for the same frame: same type (FRAMEINFO with no events), our house, the host's CRC (its CRC of the
    frame it checks, which our state would match), command count 0. So we play a house that never gives an order.
    """

    def __init__(self, peer, name, dump=None, house=1, silent_at=None, silent_for=None, quit_at=None,
                 surrender_at=None):
        self.peer, self.name, self.dumpname, self.house = peer, name, dump, house
        self.silent_at, self.silent_for, self.quit_at = silent_at, silent_for, quit_at
        self.surrender_at = surrender_at
        self.host = None
        self.counts = {}
        self.f = None
        self.gid = 0   # id sequence of the code 1 packets (frame events only)
        self.rid = -1   # id sequence of the code 0 packets (frame event + our events: resent until acked)
        self.unacked = {}   # rid -> (packet, last sent)
        self.frame = None
        self.t_match = None   # when the first frame event came (the match runs)
        self.state = 'loading'   # loading -> playing -> silent -> playing ... -> quit -> gone
        self.sent = 0   # events we sent (the frame event's command count)
        self.drops_seen, self.drops_due = set(), []   # houses the host dropped; ... our own order for them is due
        self.forge_drop = None   # --match-forge-drop: (house, seconds into the match, the names still to use)
        self.forge_targets = None   # --match-forge-targets: (seconds into the match, the orders still to send)
        self.forge_late = None      # --match-forge-late: seconds into the match
        self.crcs = {}              # the host's CRC by frame, for the last frames (--match-forge-late)
        self.honest_orders = None   # --match-honest-orders: (seconds into the match, the orders, how many)
        self.forge_units = None   # --match-forge-units: the orders still to send; the host's units we know of
        self.host_units = set()
        self.forge_deploys, self.forge_deploy_at = [], 0.0   # --match-forge-units: the host's units still to DEPLOY
        self.forge_deployed = set()   # the numbers DEPLOY went to
        self.forge_place = None   # --match-forge-place: dict(step, at, numbers, ...), see forge_place_step
        self.forge_leave = None   # --match-forge-leave: (house, seconds after the match carried on)
        self.forge_leave_at, self.forge_left = None, [0x08, 0x13]   # when; DESTRUCT, then EXIT, one packet each
        self.magic = GAME_MAGIC   # the number our match packets start with; a loaded save changes it (resume)
        self.rx = None   # a save coming in
        self.tx = None   # a save we send (--save-send-back)
        self.saved = None   # the last save received whole
        self.save_rejoin = False   # --save-rejoin: while silent, still take a save; its GO brings us back
        self.send_back = None   # --save-send-back SECS: that long after a save's GO, send it back to the host
        self.save_corrupt = False   # --save-corrupt: ... a copy with one byte changed first (the host must refuse it)
        self.save_stall = False   # --save-stall: a save the host sends is taken but never finished
        self.offer_endless = None   # --offer-endless FROM:TO: a save of our own, offered and never finished
        self.endless = None   # ... that offer: dict(id, last, taken)
        self.loads = 0   # saves "loaded" so far (resume)
        self.saved_note = b''   # the note that came with it: the match's session, for a game that was started again
        self.serve = False   # --save-serve: when the host's game is gone, send it the save we hold (step 3a)
        self.serve_surrender = None   # --serve-surrender-after SECS: surrender that long after the served save runs
        self.move_from = None   # the host's first frame on the current marker
        self.ready_after = 1.0   # --rejoin-ready-after SECS: say Ready that long after a save was "loaded"; None = never
        self.ready = None   # our Ready flag: dict(id, t0, script, idx, seq, state, last, acked)
        self.ready_script = None   # --rejoin-ready-script: [(secs after the load, state)], else Ready once at ready_after
        self.match_file = None   # --match-file PATH: the game's match file (the match id an ask carries)
        self.match_id = None   # ... read once, kept (the game removes the file when its match ends)
        self.ask_after = None   # --ask-after-silent SECS: that long after going silent, ask to get back in (step 3b-1)
        self.ask_after_surrender = None   # --ask-after-surrender SECS: ask once more after our surrender (the game's
        #                                   match is over by then: it must answer "ended")
        self.ask = None   # our ask: dict(tries, last, until)
        self.serve_on_ask = False   # --serve-on-ask: serve the held save when the restarted game asks, not before
        self.ask_replies = ['serve']   # --ask-replies: per ask episode (a try number of 1 starts one): serve / dropped
        #                                / ended / none
        self.episode = -1

    def start(self, data, addr):
        self.host = addr
        self.t0 = time.time()
        print('playing: match starting (null player)', flush=True)
        p = self.peer
        if p.jitter or p.loss_out or p.loss_in:
            p.impair = True
            print(f'bad link on: jitter {p.jitter * 1000:.0f} ms, loss out {p.loss_out:.0%}, in {p.loss_in:.0%}',
                  flush=True)
        self.f = open(self.dumpname + '.match', 'a') if self.dumpname else None
        self.peer.raw = lambda d, a: self.on_packet(None, d, a)

    def game_send(self, code: int, payload: bytes, to=None):
        if code == 0:   # as the game sends a frame event that carries events: wants an ack, own id sequence
            self.rid += 1
            pkt = game_packet(0, self.rid, payload, self.magic)
            self.unacked[self.rid] = (pkt, time.time())
        else:
            self.gid += 1
            pkt = game_packet(code, self.gid, payload, self.magic)
        self.peer._out(pkt, to or self.host)

    def resend(self):
        for rid, (pkt, at) in list(self.unacked.items()):
            if time.time() - at > 0.3:
                self.unacked[rid] = (pkt, time.time())
                self.peer._out(pkt, self.host)

    def on_game(self, data: bytes, addr):
        code, pid = data[6], struct.unpack_from('<I', data, 8)[0]
        self.last_host = time.time()
        if self.state in ('silent', 'gone'):
            pl = data[GAME_HEADER:]
            if len(pl) >= 14 and pl[0] in (0x19, 0x1C):
                self.frame = struct.unpack_from('<I', pl, 3)[0]   # the host's frames, for the log
            return
        if code == 2:
            if self.unacked.pop(pid, None):
                print('match: events acked', flush=True)
            return
        no_ack = getattr(self, 'no_ack', None)
        if no_ack and self.t_match is not None:
            m = time.time() - self.t_match
            if no_ack[0] <= m < no_ack[0] + no_ack[1]:
                if not getattr(self, 'no_ack_said', False):
                    self.no_ack_said = True
                    print(f'match: acks off (host at frame {self.frame})', flush=True)
                if code == 0:
                    seen = self.__dict__.setdefault('no_ack_seen', set())
                    if pid in seen:
                        return   # the host's resend of a packet we already took (a game drops it by its id)
                    seen.add(pid)
                    code = -1   # --match-no-ack: no ack, the packet still counts
            elif m >= no_ack[0] + no_ack[1] and not getattr(self, 'no_ack_back', False):
                self.no_ack_back = True
                print(f'match: acks on again (host at frame {self.frame}, {getattr(self, "host_moves", 0)} host move '
                      f'order(s) taken so far)', flush=True)
        if code == 0:   # wants an ack: the header alone with code 2 and the packet's id
            body = struct.pack('<HBBI', self.magic, 2, 0, pid) + b'\0' * 6
            self.peer._out(struct.pack('<I', checksum(body)) + body, addr)
        pl = data[GAME_HEADER:]
        if len(pl) < 14 or pl[0] not in (0x19, 0x1C):
            return
        kind, house, frame, crc, count, delay = pl[0], pl[2], *struct.unpack_from('<IIHB', pl, 3)
        if self.t_match is None:
            self.t_match = time.time()
            self.state = 'playing'
            self.host_house = house
            print(f'in match: host house {house}, frame {frame}, delay {delay}', flush=True)
        if self.frame is not None and frame + 30 < self.frame:
            # the host loaded a save in place: its lockstep starts over at the saved frame
            # with every order count at 0 (Queue_AI_Network's re-init, 0x647825), so ours does too. A real second
            # game would have loaded the same save; we hold no game state, so following its frames is enough.
            print(f'match: followed the host back to frame {frame} (was {self.frame})', flush=True)
            self.sent, self.host_count = 0, 0
        self.frame = frame
        self.crcs[frame] = crc
        if len(self.crcs) > 400:
            self.crcs = {f: c for f, c in self.crcs.items() if f > frame - 200}
        if self.loads and self.move_from is None:
            self.move_from = frame   # the host's first frame event on the load's marker
        elif self.loads and self.move_from is not None and self.move_from >= 0 and frame >= self.move_from + 30:
            # only packets with the current marker get here: the host's lockstep runs on it
            print(f'match: frames move after load {self.loads} (marker {self.magic:04X}, frames {self.move_from} to {frame})',
                  flush=True)
            self.move_from = -1
            if self.serve_surrender is not None and self.tx and self.tx.get('serve'):
                self.surrender_at = (time.time() - self.t_match) + self.serve_surrender
            if getattr(self, 'silent_again', None) is not None and self.loads == 1:
                # --match-silent-again: gone once more, so the host saves and both load a second time
                self.silent_at = (time.time() - self.t_match) + self.silent_again
                self.silent_again = None
                print(f'match: going silent again in {self.silent_at - (time.time() - self.t_match):g} s', flush=True)
            elif getattr(self, 'surrender_moving', None) is not None:
                self.surrender_at = (time.time() - self.t_match) + self.surrender_moving
        if count != getattr(self, 'host_count', 0) or (kind == 0x1C and len(pl) > 14):
            # the host's own orders: its command count moved, or this frame event carries events
            self.host_count = count
            print(f'match: host events at frame {frame}: count {count}, crc {crc:08X}, bytes {pl[14:].hex() or "-"}', flush=True)
            if pl[14:] in (b'\x08\x13', b'\x13'):   # Quit: DESTRUCT + EXIT, or EXIT alone; they run `delay` frames on
                self.host_quit = frame + delay
                print(f'match: host quit at frame {frame} (its events run at frame {self.host_quit})', flush=True)
        if getattr(self, 'host_quit', None) is not None and frame >= self.host_quit:
            # the host's game must carry on to that frame: without its frame events up to it we could never run it
            print(f'match: host reached its quit frame ({frame})', flush=True)
            self.host_quit = None
        if self.state == 'playing' and getattr(self, 'back_frame', None) is not None and frame > self.back_frame + 30:
            print(f'match: resumed (host at frame {frame})', flush=True)
            self.back_frame = None
        if frame >= 300 and not getattr(self, 'said_running', False):
            self.said_running = True
            print(f'match running: frame {frame}', flush=True)
        if kind == 0x1C and len(pl) > 14:
            # --match-no-ack: count the host's move orders (MEGAMISSION) that reach us, and those after the acks came
            # back, which are the ones its game held while its send queue to us was full (20b). A resend of a packet
            # we already took while not acking carries old orders: the game drops it by its id, so don't count it.
            moves = sum(1 for k, _ in orders_in(pl[14:]) if k == 4)
            resend = code != -1 and pid in getattr(self, 'no_ack_seen', ())
            if moves and not resend:
                self.host_moves = getattr(self, 'host_moves', 0) + moves
                if getattr(self, 'no_ack_back', False):
                    self.host_moves_after = getattr(self, 'host_moves_after', 0) + moves
                    print(f'match: held orders arrived: {self.host_moves_after} host move order(s) after the acks came '
                          f'back (host at frame {frame})', flush=True)
        if kind == 0x1C:
            # The host dropped a player: every game that plays on drops them too and sends its own order, and the drop
            # needs them all (Reconnect.cpp, DropOrdered). Once per player; a load starts over (resume).
            for out in dropped_in(pl[14:]):
                if out != self.house and out not in self.drops_seen:
                    self.drops_seen.add(out)
                    self.drops_due.append(out)
            if self.forge_units is not None:
                # --match-forge-units: we hold no game state, but the host's own orders name its units
                for order, data in orders_in(pl[14:]):   # not `kind`: our answer below starts with the packet's
                    if order in (4, 9):   # the host's own missions and deploys, as bytes
                        print(f'match: host order {order:02X} {data.hex()}', flush=True)
                for unit in units_in(pl[14:]):
                    if unit not in self.host_units:
                        self.host_units.add(unit)
                        self.forge_units += orders_for(unit)
                        # DEPLOY waits until the units stand still (see forge_deploy_step)
                        self.forge_deploys.append(unit)
                        self.forge_deploy_at = time.time() + 5
                        print(f'match: the host ordered unit {len(self.host_units)} ({unit.hex()})', flush=True)
        events = b''
        if self.state == 'playing' and getattr(self, 'surrender_now', False) and kind == 0x1C:
            # surrender: the game's own DESTRUCT event (8, no data), as its in-match Surrender sends (0x48CBB3):
            # the house blows up and is defeated; we stay in the lockstep (a defeated player still sends frames)
            self.surrender_now = False
            events = bytes([0x08])
            self.surrendered = True
            self.surrendered_at = time.time()
            print(f'match: surrendered (DESTRUCT for frame {frame})', flush=True)
        if self.state == 'quit' and kind == 0x1C and not getattr(self, 'exit_sent', False):
            # leave: the game's own EXIT event (0x13, no data) in our next FRAMEINFO; every game executes it on
            # that frame (Execute_DoList 0x64C91B -> the disconnect routine 0x5DA750 with "left": "X has left the
            # game." and the connection is closed). Unlike a lost connection (0x5DA750 "lost" queues event 0x23 ->
            # Flag_To_Die) the leaver's house is NOT destroyed: it stays on the map (seen in 20-network-nullpeer)
            self.exit_sent = True
            events = bytes([0x13])
            print(f'match: quit (EXIT for frame {frame})', flush=True)
        n_events = len(events)
        if (self.state == 'playing' and kind == 0x1C and getattr(self, 'process_time', False)
                and not getattr(self, 'surrendered', False) and time.time() - getattr(self, 'process_at', 0) > 4):
            # PROCESS_TIME (0x21, u16 ms per frame), as every game sends every ~4 s: the host's
            # Generate_Real_Timing_Event (0x647BB4) waits until every player has reported one (player +0x73 != -1)
            # before it sends any TIMING event. 5 ms = a fast PC.
            self.process_at = time.time()
            events += bytes([0x21]) + struct.pack('<H', 5)
            n_events += 1
        if self.state == 'playing' and kind == 0x1C and self.drops_due:
            out = self.drops_due.pop(0)
            events += bytes([0x23]) + struct.pack('<I', out)
            n_events += 1
            print(f'match: dropped house {out} too', flush=True)
        sender = self.house
        if (self.state == 'playing' and kind == 0x1C and not events and self.forge_drop
                and time.time() - self.t_match >= self.forge_drop[1]):
            # --match-forge-drop: a packet's orders belong to the house its frame event names (0x64BE32), so this one
            # passes for another player's, whose PC would have dropped that house
            out, at, names = self.forge_drop
            sender = names.pop(0)
            events, n_events = bytes([0x23]) + struct.pack('<I', out), 1
            if not names:
                self.forge_drop = None
                print(f"match: ordered house {out} dropped in every player's name", flush=True)
        if (self.state == 'playing' and kind == 0x1C and not events and self.forge_targets
                and time.time() - self.t_match >= self.forge_targets[0] and frame & 0xFF in range(10, 60)):
            # --match-forge-targets: a move order (MEGAMISSION 4) for many units, which the game stores in list 0-7 of
            # ours (0x64BF63). A list past the table's end lands on the frames' checksums (0xB04474, 4 bytes each, a ring
            # of 256), so it is sent while the ring's start is in use: a game that stores it sees a desync.
            left = self.forge_targets[1]
            item = left.pop(0)
            events, n_events = item[:2]
            if len(item) > 2:
                # packets of their own, stamped with frames far past ours: the game treats their orders as late
                for far in item[2]:
                    self.game_send(0, struct.pack('<BBBIIHB', 0x1C, 0, sender, far, 0, self.sent, delay) + events, addr)
                    self.sent += n_events
                events, n_events = b'', 0
            if not left:
                self.forge_targets = None
                # Last, a packet of 14 bytes that starts with an order of 104 (0x25). The
                # game stops reading there, so it isn't one of the orders we sent.
                self.game_send(0, bytes([0x25, 0, self.house]) + bytes(11), addr)
                print('match: sent orders with impossible target lists', flush=True)
        if (self.state == 'playing' and kind == 0x1C and not events and self.honest_orders
                and time.time() - self.t_match >= self.honest_orders[0]):
            _, events, n_events = self.honest_orders
            self.honest_orders = None
            print('match: sent honest orders of the checked kinds', flush=True)
        if self.state == 'playing' and kind == 0x1C and not events and self.forge_units:
            events, n_events = self.forge_units.pop(0)
            if not self.forge_units:
                print(f"match: gave orders to the host's units ({len(self.host_units)})", flush=True)
        if self.state == 'playing' and kind == 0x1C and not events and self.forge_units is not None:
            events, n_events = self.forge_deploy_step()
        if self.state == 'playing' and kind == 0x1C and not events and self.forge_place is not None:
            events, n_events = self.forge_place_step()
        if (self.state == 'playing' and kind == 0x1C and not events and self.forge_leave_at and self.forge_left
                and time.time() >= self.forge_leave_at):
            # --match-forge-leave: a surrender, then a leave, that pass for another player's (see above)
            sender = self.forge_leave[0]
            events, n_events = bytes([self.forge_left.pop(0)]), 1
            if not self.forge_left:
                print(f"match: surrendered and left in house {sender}'s name", flush=True)
        if self.state in ('playing', 'quit'):
            # command count = events sent before this packet (as the host's own: 0 on the packet with its first)
            ours = struct.pack('<BBBIIHB', kind, 0, sender, frame, crc, self.sent, delay) + events
            self.sent += n_events
            self.game_send(0 if events else 1, ours, addr)
        old = frame - 60
        if (self.state == 'playing' and kind == 0x1C and self.forge_late is not None and old in self.crcs
                and time.time() - self.t_match >= self.forge_late):
            # --match-forge-late: an order of type 0x50 (nobody's) for a frame long past, with the host's CRC of that frame.
            # The game drops a late order after a log line that names its type from a 47-entry table (0x64C5C3).
            self.forge_late = None
            self.game_send(0, struct.pack('<BBBIIHB', 0x1C, 0, self.house, old, self.crcs[old], self.sent, delay) + bytes([0x50]), addr)
            self.sent += 1
            print(f'match: sent a late order of type 50 (frame {old})', flush=True)

    def forge_deploy_step(self):
        """--match-forge-units: DEPLOY for the host's units in one packet, 5 s after the last one was learned. The host's
        player scatters them (N + X), and a moving MCV doesn't deploy, so a DEPLOY sent with the other orders did nothing
        even with the refusal switched off. The host starts with four units and the
        test's N presses don't always reach the MCV, so the numbers right next to
        the learned ones get a DEPLOY too: the game numbers a player's starting units in a row. One learned later gets its
        own then. Returns (orders, how many)."""
        if self.forge_units or not self.forge_deploys or time.time() < self.forge_deploy_at:
            return b'', 0
        theirs = {struct.unpack('<I', u[:4])[0] for u in self.host_units}
        tail = self.forge_deploys[0][4:5]
        numbers = [n for n in range(min(theirs) - 1, max(theirs) + 2) if n > 0 and n not in self.forge_deployed]
        self.forge_deploys = []
        self.forge_deployed.update(numbers)
        print(f"match: sent DEPLOY to the host's units ({len(numbers)})", flush=True)
        return b''.join(bytes([0x09]) + struct.pack('<I', n) + tail for n in numbers), len(numbers)

    def forge_place_step(self):
        """--match-forge-place: build a building and place it far from our base, as a
        modified client could; the game must refuse each such place. We hold no game state, so: once the host's three
        units are known and their orders sent (--match-forge-units), DEPLOY goes to the numbers around theirs (the game
        numbers every player's starting units in a row: ours deploys our MCV; the host's are left out; a gone player's
        are gone); then PRODUCE for the given building numbers (the game checks no prerequisite there, only that we have
        a factory); then a PLACE every 2 s, at cells far apart, which reaches the check once the building is ready.
        Returns (orders, how many)."""
        fp, now = self.forge_place, time.time()
        if fp['step'] == 'wait':
            if len(self.host_units) < 3 or self.forge_units or self.forge_deploys:
                return b'', 0
            theirs = {struct.unpack('<I', u[:4])[0] for u in self.host_units}
            tail = next(iter(self.host_units))[4:5]
            numbers = [n for n in range(min(theirs) - 40, max(theirs) + 41) if n > 0 and n not in theirs]
            fp['deploy'] = [b''.join(bytes([0x09]) + struct.pack('<I', n) + tail for n in numbers[k:k + 20])
                            for k in range(0, len(numbers), 20)]
            fp['step'] = 'deploy'
        if fp['step'] == 'deploy':
            orders = fp['deploy'].pop(0)
            if not fp['deploy']:
                fp['step'], fp['at'] = 'produce', now + 8
                print('match: deployed our units (by number)', flush=True)
            return orders, len(orders) // 6
        if fp['step'] == 'produce' and now >= fp['at']:
            fp['step'], fp['at'], fp['tries'], fp['sent'] = 'place', now + 10, 0, 0
            print(f"match: started building ({', '.join(map(str, fp['numbers']))})", flush=True)
            return b''.join(struct.pack('<B3i', 0x0E, 7, n, 0) for n in fp['numbers']), len(fp['numbers'])
        if fp['step'] == 'place' and now >= fp['at'] and fp['tries'] < 45:
            orders = []
            for _ in range(fp['burst']):
                x, y = fp['cells'][fp['sent'] % len(fp['cells'])]
                fp['sent'] += 1
                orders.append(struct.pack('<B3i2h', 0x0B, 6, fp['numbers'][0], 0, x, y))
            fp['tries'] += 1
            fp['at'] = now + 2
            print(f"match: placed far from our base at {x if fp['burst'] == 1 else 'cells up to ' + str(x)},{y} "
                  f"(try {fp['tries']})", flush=True)
            return b''.join(orders), len(orders)
        return b'', 0

    def resume(self, rid: int, why: str):
        """What a game does when it has loaded a save in place: its match packets carry the load's marker from here
        on, and its connections start over (packet ids, queues, order counts)."""
        self.magic = marker_for(rid)
        self.gid, self.rid, self.unacked = 0, -1, {}
        self.sent, self.host_count = 0, 0
        self.drops_seen, self.drops_due = set(), []
        self.loads += 1
        self.move_from = None
        # The host's game is busy with the load now: its first packet on the new marker comes about 3.5 s after the go
        # (both directions, 2026-11-30). The "host is gone" clock (6 s, save-serve) starts here, not at its last packet
        # before the transfer, or a slower load counts as a crash.
        self.last_host = time.time()
        print(f'match: marker {self.magic:04X} ({why})', flush=True)
        # The Ready step: a real game's player presses Ready once the load is done and everyone has arrived.
        script = self.ready_script or ([] if self.ready_after is None else [(self.ready_after, 1)])
        if getattr(self, 'no_ready_from', None) and self.loads >= self.no_ready_from:
            script = []   # --rejoin-no-ready-from: away from the keyboard in this Ready step
            print(f'ready: we never say Ready in load {self.loads}', flush=True)
        self.ready = dict(id=rid, t0=time.time(), script=script, idx=-1, seq=0, state=0, last=0.0, acked=True) \
            if script else None

    def sx_send(self, kind: int, body: bytes, to=None):
        self.peer._out(sx_build(kind, body), to or self.host)

    def our_match_id(self):
        if self.match_id is None and self.match_file:
            m = read_match_file(self.match_file)
            if m:
                self.match_id = m[0]
        return self.match_id

    def on_ask(self, body: bytes, addr):
        """A restarted game asks to get back in (we play the PC that waits): the reply this episode calls for."""
        mid, house, tries = struct.unpack('<IBI', body)
        if mid != self.our_match_id():
            print(f'ask: for match {mid:08X}, ours {self.our_match_id() or 0:08X}: ignored', flush=True)
            return
        if tries == 1 or self.episode < 0:
            self.episode += 1
            reply = self.ask_replies[min(self.episode, len(self.ask_replies) - 1)]
            print(f'ask: we answer {reply}: the game asks to get back in (house {house}, match {mid:08X})', flush=True)
        reply = self.ask_replies[min(self.episode, len(self.ask_replies) - 1)]
        verdict = {'serve': 3, 'dropped': 1, 'ended': 2}.get(reply)
        if verdict:
            self.sx_send(SX_ANSWER, struct.pack('<IBB', mid, house, verdict), addr)
        if reply == 'serve':
            self.ask_serve = True

    def on_save(self, kind: int, body: bytes, addr):
        import hashlib
        if kind == SX_OFFER and len(body) >= 48:
            rid, frame, size, chunk, digest = struct.unpack_from('<IIII32s', body)
            tag, note = None, b''
            if len(body) != 48:
                # with a note (step 3a): [u8 our house][u16 length][the match's session, which a save does not hold]
                if len(body) < 51 or struct.unpack_from('<H', body, 49)[0] != len(body) - 51:
                    return
                tag, note = body[48], body[51:]
            if self.state == 'silent' and not self.save_rejoin:
                return
            if not (self.rx and self.rx['id'] == rid):
                self.rx = dict(id=rid, frame=frame, size=size, hash=digest, chunks={}, lowest=0, status=0, go=False,
                               n=(size + SX_CHUNK - 1) // SX_CHUNK, tag=tag, note=note)
                print(f'save: offered frame {frame}, {size} bytes'
                      + (f', note {len(note)} bytes, our house {tag}' if note else ''), flush=True)
            self.sx_send(SX_ACK, struct.pack('<IIB', rid, self.rx['lowest'], self.rx['status']), addr)
        elif kind == SX_DATA and len(body) >= 8 and self.rx and struct.unpack_from('<I', body)[0] == self.rx['id']:
            rx, index = self.rx, struct.unpack_from('<I', body, 4)[0]
            if rx['status'] == 0 and index < rx['n'] and not self.save_stall:
                rx['chunks'].setdefault(index, body[8:])
                while rx['lowest'] in rx['chunks']:
                    rx['lowest'] += 1
                if len(rx['chunks']) == rx['n']:
                    data = b''.join(rx['chunks'][i] for i in range(rx['n']))
                    ok = len(data) == rx['size'] and hashlib.sha256(data).digest() == rx['hash']
                    rx['status'] = 1 if ok else 2
                    if ok:
                        self.saved = (rx['frame'], data)
                        self.saved_note = rx['note']
                    print(f"save: received, hash {'ok' if ok else 'differs'} ({len(data)} bytes)", flush=True)
            self.sx_send(SX_ACK, struct.pack('<IIB', rx['id'], rx['lowest'], rx['status']), addr)
        elif kind == SX_GO and len(body) == 4 and self.rx and struct.unpack('<I', body)[0] == self.rx['id'] \
                and self.rx['status'] == 1:
            self.sx_send(SX_GOACK, body, addr)
            if not self.rx['go']:
                self.rx['go'] = True
                print(f"save: told to load (frame {self.rx['frame']})", flush=True)
                self.resume(self.rx['id'], 'loaded the save')
                if self.state == 'silent':   # the player who was gone is back in the match with the save
                    self.state = 'playing'
                    self.peer.mute = False
                    self.silent_for = None
                    print('match: back with the save', flush=True)
                if self.send_back is not None:
                    self.send_back_at = time.time() + self.send_back
        elif kind == SX_ACK and len(body) == 9 and self.endless and struct.unpack_from('<I', body)[0] == self.endless['id']:
            if not self.endless['taken'] and body[8] == 0:
                self.endless['taken'] = True
                print('save: the host takes our endless save', flush=True)
        elif kind == SX_ACK and len(body) == 9 and self.tx and struct.unpack_from('<I', body)[0] == self.tx['id']:
            tx, (nxt, status) = self.tx, struct.unpack_from('<IB', body, 4)
            tx['started'], tx['heard'] = True, time.time()
            if nxt > tx['base']:
                tx['base'], tx['progress'] = nxt, time.time()
            if status and not tx['status']:
                tx['status'] = status
                print('save: the host ' + {1: 'has our save', 2: 'refused our save', 3: 'is busy'}.get(status, '?'), flush=True)
                if status == 2 and (tx['corrupt'] or getattr(self, 'back_note', 0)):   # refused: now the real one (again)
                    self.send_back_at = time.time() + 2
        elif kind == SX_GOACK and len(body) == 4 and self.tx and struct.unpack('<I', body)[0] == self.tx['id'] \
                and not self.tx['goacked']:
            self.tx['goacked'] = True
            print('save: the host was told to load ours', flush=True)
            self.resume(self.tx['id'], 'the host loads our save')
            self.state = 'playing'   # back in the match, on the save both sides now hold
            self.peer.mute = False
        elif kind == SX_CANCEL:
            print('save: the host gave up', flush=True)
            self.rx = None
        elif kind == SX_READY and len(body) == 9:
            rid, state, seq = struct.unpack('<IBI', body)
            if seq > getattr(self, 'host_ready_seq', -1) or rid != getattr(self, 'host_ready_id', None):
                if rid == getattr(self, 'host_ready_id', None) and seq > 1:
                    print(f"ready: the host is {'ready' if state else 'not ready'} again (load {rid:08X}, number {seq})",
                          flush=True)
                self.host_ready_id, self.host_ready_seq = rid, seq
            if state and rid != getattr(self, 'host_ready', None):
                self.host_ready = rid
                print(f'ready: the host is ready (load {rid:08X}, host at frame {self.frame})', flush=True)
                # Had the host's lockstep run on before its own player was ready, its frames on the load's marker
                # would have moved by now (move_from: None = no frame event yet, a frame = the first one's, -1 = moved).
                if self.move_from == -1:
                    print('ready: the match MOVED before the host was ready', flush=True)
                else:
                    print(f'ready: the match stood still until the host was ready (first frame event {self.move_from})',
                          flush=True)
            self.sx_send(SX_READYACK, struct.pack('<II', rid, seq), addr)
        elif kind == SX_READYACK and len(body) == 8 and self.ready and not self.ready['acked'] \
                and struct.unpack('<II', body)[0] == self.ready['id'] and struct.unpack('<II', body)[1] >= self.ready['seq']:
            self.ready['acked'] = True
            print(f"ready: the host has our {'Ready' if self.ready['state'] else 'Not ready'} (number {self.ready['seq']})",
                  flush=True)
        elif kind == SX_CHAT and len(body) >= 5:
            seq = struct.unpack_from('<I', body)[0]
            self.sx_send(SX_CHATACK, struct.pack('<I', seq), addr)
            seen = self.__dict__.setdefault('chat_seen', set())
            if seq not in seen:
                seen.add(seq)
                print(f"chat heard: {body[4:].decode('latin-1')}", flush=True)
        elif kind == SX_CHATACK and len(body) == 4:
            c = getattr(self, 'chat_out', None)
            if c and not c['acked'] and struct.unpack('<I', body)[0] == c['seq']:
                c['acked'] = True
                print(f"chat: the host has our line (number {c['seq']})", flush=True)
        elif kind == SX_ASK and len(body) == 9:
            self.on_ask(body, addr)
        elif kind == SX_ANSWER and len(body) == 6 and self.ask:
            mid, house, verdict = struct.unpack('<IBB', body)
            what = VERDICTS.get(verdict, '?')
            if what not in self.ask['heard']:
                self.ask['heard'].add(what)
                print(f'ask: answered {what} (match {mid:08X}, house {house})', flush=True)

    def endless_tick(self):
        """--offer-endless FROM:TO: the player being waited for offers a save
        from FROM to TO seconds after going silent and sends only its first chunk, again and again."""
        if not self.offer_endless or self.state != 'silent':
            return
        now, (start, end) = time.time(), self.offer_endless
        t = now - self.silent_since
        if t < start:
            return
        if not self.endless:
            self.endless = dict(id=random.randint(1, 0xFFFFFFFF), last=0.0, taken=False)
            print('save: offering an endless save', flush=True)
        e = self.endless
        if t >= end:
            self.sx_send(SX_CANCEL, struct.pack('<I', e['id']))
            self.offer_endless = self.endless = None
            print('save: the endless save is cancelled', flush=True)
        elif now - e['last'] >= 0.3:
            e['last'] = now
            if e['taken']:
                self.sx_send(SX_DATA, struct.pack('<II', e['id'], 0) + bytes(SX_CHUNK))
            else:
                self.sx_send(SX_OFFER, struct.pack('<IIII32s', e['id'], self.frame or 0, 2 << 20, SX_CHUNK, bytes(32)))

    def save_tick(self):
        """--save-send-back: our side of sending a save (offer, chunks, repeats, GO), as savexfer.c's worker."""
        now = time.time()
        if getattr(self, 'send_back_at', None) and now >= self.send_back_at and self.saved \
                and (not self.tx or self.tx['status'] == 2):
            self.send_back_at = None
            frame, data = self.saved
            sent = bytearray(data)
            corrupt, self.save_corrupt = self.save_corrupt, False
            if corrupt:
                sent[len(sent) // 2] ^= 0xFF
            import hashlib
            rid = random.randint(1, 0xFFFFFFFF)
            while marker_for(rid) == self.magic:   # as the game's own saver: a marker other than the current one
                rid = random.randint(1, 0xFFFFFFFF)
            self.tx = dict(id=rid, frame=frame, data=bytes(sent), corrupt=corrupt,
                           hash=hashlib.sha256(data).digest(), n=(len(data) + SX_CHUNK - 1) // SX_CHUNK, base=0, next=0,
                           started=False, status=0, offer=0.0, progress=now, go=0.0, goacked=False)
            if getattr(self, 'back_note', 0) and not corrupt and self.saved_note:
                self.back_note -= 1
                note = bytearray(self.saved_note)
                note[5] = note[7] = self.house   # the saver, and who gets back in
                self.tx['tag'], self.tx['note'] = 0, bytes(note)
            if self.state == 'playing':
                # The host takes a save only while its match waits for a player (the reconnect dialog is up), so we
                # leave the lockstep first, as a player whose PC makes the save for someone else's rejoin would not;
                # for the host it looks the same: the match stands, and a save comes from a player of the match.
                self.state = 'silent'
                self.silent_for = None
                self.peer.mute = True
                print(f'match: silent again (host at frame {self.frame})', flush=True)
            print(f"save: sending {'a damaged copy' if corrupt else 'it back'} to the host ({len(data)} bytes, frame {frame})",
                  flush=True)
        tx = self.tx
        if not tx or tx['goacked'] or tx['status'] in (2, 3):
            return
        if tx['status'] == 1:
            if now - tx['go'] >= 0.2:
                tx['go'] = now
                self.sx_send(SX_GO, struct.pack('<I', tx['id']))
            return
        offer = False
        if not tx['started']:
            offer = now - tx['offer'] >= 0.3
        else:
            if now - tx['progress'] > 0.3:
                offer = tx['base'] >= tx['n']
                if now - tx.get('heard', now) > 2.0:
                    # as savexfer.c: the game that answered is gone (a
                    # stalled game's network thread answered, then it was ended and started again); the new one
                    # ignores chunks of a transfer it was never offered: offer again, from the first chunk
                    offer, tx['base'], tx['heard'] = True, 0, now
                    print('save: no answer for 2 s: offered again from the start', flush=True)
                tx['next'], tx['progress'] = tx['base'], now
            tx['next'] = max(tx['next'], tx['base'])
            for _ in range(12):
                if tx['next'] >= tx['n'] or tx['next'] >= tx['base'] + 48:
                    break
                at = tx['next'] * SX_CHUNK
                self.sx_send(SX_DATA, struct.pack('<II', tx['id'], tx['next']) + tx['data'][at:at + SX_CHUNK])
                tx['next'] += 1
        if offer:
            tx['offer'] = now
            body = struct.pack('<IIII32s', tx['id'], tx['frame'], len(tx['data']), SX_CHUNK, tx['hash'])
            if tx.get('note'):
                body += bytes([tx['tag']]) + struct.pack('<H', len(tx['note'])) + tx['note']
            self.sx_send(SX_OFFER, body)

    def on_packet(self, p, data, addr):
        if p and p['code'] != 2 and getattr(self, 'surrendered', False) and not getattr(self, 'lobby_said', False):
            # The match is over and the host's game talks in the lobby again. Every lobby packet carries the game's
            # "product" (0xAA04, offset 18) and games drop one that carries anything else: a marker left over from
            # a load must not show up here (fresh-eyes review of step 2).
            self.lobby_said = True
            print(f"lobby: the host is heard again, product {struct.unpack_from('<H', data, 18)[0]:04X}", flush=True)
        sx = sx_parse(data) if not p else None
        if sx:
            self.on_save(sx[0], sx[1], addr)
            return
        if p and p['code'] != 2 and p.get('cmd') == 12 and self.t_match is not None:
            # chat typed in the match: the game's global cmd 12 packet, sent to each
            # recipient's address (0x55EFAF); wide text at packet offset 68
            print(f'match chat heard: {wide_text(data).strip()}', flush=True)
        if p and p['code'] != 2 and p.get('cmd') == 0x1C and self.state == 'playing' and len(data) >= HEADER_LEN + 0x37:
            # The host votes a player out (drop_vote's packet). A game that sees them gone too votes by itself; we hear
            # only the host, so everybody else is gone for us.
            out = struct.unpack_from('<I', data, HEADER_LEN + 0x2F)[0]
            agreed = self.__dict__.setdefault('votes_agreed', set())
            if out != self.house and out not in agreed:
                agreed.add(out)
                self.agree_at = (time.time() + (getattr(self, 'vote_agree_after', None) or 0), out)
        if p and p['code'] != 2 and p.get('cmd') in (0x20, 0x21) and self.t_match is not None \
                and len(data) >= HEADER_LEN + 0x3D:
            # The game's beacons (BeaconManagerClass::PlaceBeacon 0x430BA0 / DeleteBeacon 0x4311C0): a global packet,
            # cmd 0x20 place, 0x21 delete; the beacon's slot at +0x3B and its house at +0x3C (place: X, Y, Z at +0x2F).
            what = 'place' if p['cmd'] == 0x20 else 'delete'
            print(f'match beacon heard: {what} house {data[HEADER_LEN + 0x3C]} id {data[HEADER_LEN + 0x3B]}', flush=True)
        if (not p and len(data) >= GAME_HEADER and struct.unpack_from('<I', data)[0] == checksum(data[4:])):
            magic = struct.unpack_from('<H', data, 4)[0]
            self.last_any = time.time()   # the host's game is alive, whatever marker its packets carry
            if magic != self.magic and magic >= 0x8000 and magic not in (0xCDEF, GAME_MAGIC) and self.state == 'playing' \
                    and len(data) >= GAME_HEADER + 14 and not (self.rx and self.rx['go']) and not self.tx:
                # the host loaded a save in place by itself (the tests' frame switch, no transfer): its packets carry
                # a new marker and its connections started over. A real second game would have loaded too.
                self.magic = magic
                self.gid, self.rid, self.unacked = 0, -1, {}
                self.sent, self.host_count = 0, 0
                print(f'match: followed the host to marker {magic:04X}', flush=True)
            if magic == self.magic:
                self.on_game(data, addr)
            else:
                self.stale = getattr(self, 'stale', 0) + 1
                if self.stale == 1:
                    print(f'match: a packet with another marker ({magic:04X}, ours {self.magic:04X}): ignored', flush=True)
        if (getattr(self, 'late_progress', False) and not getattr(self, 'late_sent', False) and self.t_match is None
                and p and p.get('cmd') == 15 and len(data) >= 71 and struct.unpack_from('<I', data, 67)[0] >= 10):
            # --late-progress: the host is loading; our "100%" and then an older report, as a network that swaps two
            # packets delivers them. No 100% follows, as with a real game, which sends it once (acked).
            self.late_sent = True
            self.progress(100, 0)
            self.progress(98, 1)
            print('loaded (100%), then a late 98%', flush=True)
        key = (p['code'], p.get('cmd')) if p else ('raw', len(data))
        if p and p['code'] != 2:
            key = (p['code'], p.get('cmd'), len(data))
        self.counts[key] = self.counts.get(key, 0) + 1
        if self.f:
            self.f.write(f"{time.time() - self.t0:.3f} {key} {data.hex()}" + chr(10))
            self.f.flush()

    def progress(self, pct: int, code: int):
        # cmd 15 = loading progress, u32 percent at packet offset 67 (as the host's own); 100 sent with an ack
        # (code 0) to the host is "loaded", which the host's loading screen waits for
        msg = bytearray(lobby_payload(15, self.name))[:71 - HEADER_LEN]
        struct.pack_into('<I', msg, 67 - HEADER_LEN, pct)
        self.peer.send(code, bytes(msg), self.host if code == 0 else None)

    def drop_vote(self, out: int, voter: int):
        # The game's Drop vote (0x64AAE0 -> 0x64ABD9): a global packet of 0x1C7 bytes, cmd 0x1C, the voter's
        # name at +4 (20 bytes), the dropped player's id at +0x2F, the voter's at +0x33, sent with an ack.
        # The game queues it (0x48D594 -> 0x64AC90) and counts it in Wait_For_Players (0x64910E), where every PC that
        # sees that player gone votes too and all votes together drop them (Reconnect_OneVote).
        vote = bytearray(lobby_payload(0x1C, ''))
        vote[4:4 + 20] = self.name.encode('latin-1')[:19].ljust(20, b'\0')
        struct.pack_into('<II', vote, 0x2F, out & 0xFFFFFFFF, voter & 0xFFFFFFFF)
        self.peer.send(0, bytes(vote), self.host)

    def tick(self):
        if getattr(self, 'agree_at', None) and time.time() >= self.agree_at[0]:
            out, self.agree_at = self.agree_at[1], None
            self.drop_vote(out, self.house)
            print(f'match: agreed to drop house {out}', flush=True)
        t = time.time() - self.t0
        if self.t_match is None and not getattr(self, 'late_progress', False):
            pct = min(100, int(t * 40))
            if pct < 100 and pct // 10 != getattr(self, 'lastpct', -1):
                self.lastpct = pct // 10
                self.progress(pct, 1)
            elif pct >= 100 and time.time() - getattr(self, 'lastdone', 0) > 1:
                self.lastdone = time.time()
                self.progress(100, 0)
                if not getattr(self, 'saiddone', False):
                    self.saiddone = True
                    print('loaded (100%)', flush=True)
        self.resend()
        # --serve-again: a served save the host's game took (go acknowledged) can be served once more when that game
        # is gone again (one match, several restarts: 84-net-rejoin-closes)
        again = (getattr(self, 'serve_again', False) and self.tx and self.tx.get('serve') and self.tx.get('goacked'))
        # --save-send-back with --save-serve (71-net-rejoin-cold): the send-back the host answered is over, so the held
        # save can be served once the host's game is gone. The host refused that send-back and waits on its old marker,
        # which we no longer hear as the match (our marker moved on): "gone" is then no packet of any marker for 6 s.
        back = bool(self.tx and not self.tx.get('serve') and self.tx.get('goacked'))
        heard = getattr(self, 'last_host', time.time())
        if back:
            heard = max(heard, getattr(self, 'last_any', 0))
        if (self.serve and self.state == 'playing' and self.saved and self.saved_note and self.loads
                and (not self.tx or again or back)
                and (getattr(self, 'ask_serve', False) if self.serve_on_ask
                     else time.time() - heard > 6)):
            # The host's game is gone: it crashed or was closed (no packet of the match for six seconds, and no
            # goodbye). We are the PC that waits. When its game is back and listens for its save (step 3a: a game
            # that was started again), it gets the one we hold, with the match's note: we are the saver now, the
            # host's house is the one that gets back in.
            import hashlib
            frame, data = self.saved
            note = bytearray(self.saved_note)
            host_house = note[5]   # the note's "saver" (offset 5) made this save: the host
            note[5] = self.house
            note[7] = host_house   # who gets back in (offset 7)
            self.serves = getattr(self, 'serves', 0) + 1
            if getattr(self, 'note_bad_mode', 0) == self.serves:   # GameModeOptions.MPModeIndex: the options start at offset 84
                struct.pack_into('<i', note, 84, 999)
                print('save: the note goes out with game mode 999', flush=True)
            if getattr(self, 'note_bad_house', 0) == self.serves:   # our house in the note: the head's byte 5, each node's byte 50
                note[5] = 8
                for at in range(388, 388 + 64 * note[8], 64):
                    if note[at + 50] == self.house:
                        note[at + 50] = 8
                print('save: the note goes out with house 8', flush=True)
            if note[4] != 2:
                print(f'save: the note has version {note[4]}, this netpeer knows 2', flush=True)
            rid = random.randint(1, 0xFFFFFFFF)
            while marker_for(rid) == self.magic:
                rid = random.randint(1, 0xFFFFFFFF)
            now = time.time()
            self.tx = dict(id=rid, frame=frame, data=data, corrupt=False, hash=hashlib.sha256(data).digest(),
                           n=(len(data) + SX_CHUNK - 1) // SX_CHUNK, base=0, next=0, started=False, status=0, offer=0.0,
                           progress=now, go=0.0, goacked=False, tag=host_house, note=bytes(note), serve=True)
            self.state = 'silent'
            self.silent_for = None
            print(f'match: the host is gone (frame {self.frame}); serving it the save of frame {frame} '
                  f'({len(data)} bytes, note {len(note)} bytes, its house {host_house}, serve {self.serves})', flush=True)
        self.save_tick()
        self.endless_tick()
        now = time.time()
        if (self.ask_after is not None and self.state == 'silent' and not self.loads and not self.rx
                and now - getattr(self, 'silent_since', now) >= self.ask_after and not self.ask):
            self.ask = dict(tries=0, last=0.0, until=now + 60, heard=set(), stop_on_offer=True)
            print(f'ask: we ask to get back in (house {self.house}, host at frame {self.frame})', flush=True)
        if (self.ask_after_surrender is not None and getattr(self, 'surrendered_at', None)
                and now - self.surrendered_at >= self.ask_after_surrender and not getattr(self, 'asked_late', False)):
            self.asked_late = True
            self.ask = dict(tries=0, last=0.0, until=now + 15, heard=set(), stop_on_offer=False)
            print('ask: we ask again after the match ended', flush=True)
        a = self.ask
        if a and now < a['until'] and not (a['stop_on_offer'] and self.rx) and now - a['last'] >= 1.0 \
                and self.our_match_id():
            a['last'], a['tries'] = now, a['tries'] + 1
            self.sx_send(SX_ASK, struct.pack('<IBI', self.our_match_id(), self.house, a['tries']))
        r = self.ready
        if r and self.state == 'playing':
            while r['idx'] + 1 < len(r['script']) and time.time() >= r['t0'] + r['script'][r['idx'] + 1][0]:
                r['idx'] += 1
                r['seq'], r['state'], r['acked'], r['last'] = r['idx'] + 1, r['script'][r['idx']][1], False, 0.0
                print(f"ready: we say {'Ready' if r['state'] else 'Not ready'} (load {r['id']:08X}, number {r['seq']}, "
                      f"host at frame {self.frame})", flush=True)
            if not r['acked'] and r['seq'] and time.time() - r['last'] >= 0.25:
                r['last'] = time.time()
                self.sx_send(SX_READY, struct.pack('<IBI', r['id'], r['state'], r['seq']))
        # --wait-chat-say TEXT@S: S seconds after going silent, say TEXT (_ = space) in the host's waiting box (the game's CHAT).
        if getattr(self, 'chat_say', None) and self.state == 'silent' and getattr(self, 'silent_since', None) \
                and time.time() - self.silent_since >= self.chat_say[1]:
            text = self.chat_say[0]
            self.chat_say = None
            self.chat_out = dict(seq=1, text=text, t0=time.time(), last=0.0, acked=False)
            print(f'chat: we say "{text}"', flush=True)
        c = getattr(self, 'chat_out', None)
        if c and not c['acked'] and time.time() - c['t0'] < 10 and time.time() - c['last'] >= 0.25:
            c['last'] = time.time()
            self.sx_send(SX_CHAT, struct.pack('<I', c['seq']) + c['text'].encode('latin-1')[:80])
        if self.t_match is not None:
            m = time.time() - self.t_match
            beacons = getattr(self, 'match_beacon', None)
            if beacons and self.state == 'playing' and m >= beacons[0][0]:
                # --match-beacon S: place a beacon as a game does (BeaconManagerClass::PlaceBeacon 0x430BA0, the send
                # loop at 0x430E0C): global cmd 0x20, our name at +4, X, Y, Z at +0x2F, slot at +0x3B, our house at
                # +0x3C (our --house unless the option names one). Cell 40,40 (lepton 256 a cell, its middle), slot 0;
                # with a count, one a second, slots 0, 1, 2, 0, ... at cells 40,40, 45,45, 50,50, ... A SLOT puts
                # that slot in every one (a forged packet: an honest game sends 0-2). Several specs run one after another.
                # KIND delete (0x21) has the same two bytes; text (0x22) has slot at +0x2F, house at +0x30 and wide text
                # from +0x31 (EditBeaconMessage).
                at, house, count, done, slot, kind = beacons[0]
                house = self.house if house is None else house
                msg = bytearray(lobby_payload({'place': 0x20, 'delete': 0x21, 'text': 0x22}[kind], ''))
                msg[4:4 + 20] = self.name.encode('latin-1')[:19].ljust(20, b'\0')
                cell = 40 + 5 * done
                beacon = (done % 3 if slot is None else slot) & 0xFF
                if kind == 'text':
                    msg[0x2F], msg[0x30] = beacon, house & 0xFF
                    msg[0x31:0x31 + 8] = 'BL!\0'.encode('utf-16-le')
                else:
                    struct.pack_into('<iii', msg, 0x2F, cell * 256 + 128, cell * 256 + 128, 0)
                    msg[0x3B], msg[0x3C] = beacon, house & 0xFF
                self.peer.send(0, bytes(msg), self.host)
                done += 1
                if done < count:
                    beacons[0] = (at + 1.0, beacons[0][1], count, done, slot, kind)
                else:
                    beacons.pop(0)
                did = {'place': 'placed a beacon', 'delete': 'deleted a beacon', 'text': 'wrote on a beacon'}[kind]
                print(f'match: {did} as house {house}' + (f' slot {slot}' if slot is not None else '')
                      + (f' ({done} of {count})' if count > 1 else ''), flush=True)
            say = getattr(self, 'match_say', None)
            if say and self.state == 'playing' and m >= say[1]:
                # --match-say TEXT@S: chat to the host as a game does in a match (0x55EDC8..0x55F02B): global cmd 12,
                # 0x1C7 bytes, our name at +4 (ASCII), wide text at +0x30, colour at +0x110, at +0x114 the id of the
                # game's name (0x5DAC00 over 0xA8D610 = the host's name: the receiver drops another id, 0x48D8F0)
                self.match_say = None
                msg = bytearray(lobby_payload(12, self.name))
                text = say[0].encode('utf-16-le')
                msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
                struct.pack_into('<I', msg, 292 - HEADER_LEN, 1)
                struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(getattr(self, 'host_name', '') or 'test'))
                self.peer.send(0, bytes(msg), self.host)
                print(f'match: said "{say[0]}"', flush=True)
            if self.state == 'playing' and self.silent_at is not None and m >= self.silent_at:
                self.silent_at = None
                self.state = 'silent'   # no replies, no acks: like a pulled cable or a Wi-Fi blip
                self.silent_since = time.time()
                self.peer.mute = True
                print(f'match: silent (host at frame {self.frame})', flush=True)
            elif (self.state == 'silent' and getattr(self, 'vote_bad', None) is not None and self.vote_after is not None
                  and time.time() - self.silent_since >= self.vote_after - 4):
                # --match-vote-bad: first as the player voted out, then as the voter against the host
                bad, self.vote_bad = self.vote_bad, None
                self.drop_vote(bad, self.house)
                self.drop_vote(getattr(self, 'host_house', 0), bad)
                print(f'match: sent two Drop votes with player number {bad}', flush=True)
            elif (self.state == 'silent' and getattr(self, 'vote_after', None) is not None
                  and time.time() - self.silent_since >= self.vote_after
                  and getattr(self, 'votes_sent', 0) < 5 and time.time() - getattr(self, 'vote_last', 0) >= 1.0):
                # Sent a few times: a repeat from the same voter counts once.
                self.vote_last = time.time()
                self.votes_sent = getattr(self, 'votes_sent', 0) + 1
                other = getattr(self, 'vote_house', None)
                if other is not None:
                    # --match-vote-house: a player who is still there, as a modified client could, each time in another
                    # player's name (0-3)
                    self.drop_vote(other, self.votes_sent % 4)
                    if self.votes_sent == 4:
                        print(f"match: voted to drop house {other} in every player's name", flush=True)
                    return
                self.drop_vote(getattr(self, 'host_house', 0), self.house)
                if self.votes_sent == 1:
                    print(f"match: voted to drop the host (house {getattr(self, 'host_house', 0)}, host at frame "
                          f"{self.frame})", flush=True)
            elif (self.state == 'silent' and self.silent_for is not None
                  and time.time() - self.silent_since >= self.silent_for):
                self.state = 'playing'
                self.peer.mute = False
                self.back_frame = self.frame
                print(f'match: back after {self.silent_for:g} s (host at frame {self.frame})', flush=True)
            elif self.state == 'playing' and self.surrender_at is not None and m >= self.surrender_at:
                self.surrender_at = None
                self.surrender_now = True
            elif self.state == 'playing' and self.quit_at is not None and m >= self.quit_at:
                self.quit_at = None
                self.state = 'quit'
                self.quit_since = time.time()
            elif self.state == 'quit' and time.time() - self.quit_since > 5:
                self.state = 'gone'
                self.peer.mute = True
                print('match: gone', flush=True)
        if time.time() - getattr(self, 'last', 0) > 5:
            now, last, last_frame = time.time(), getattr(self, 'last', 0), getattr(self, 'last_frame', None)
            self.last, self.last_frame = now, self.frame
            print(f'match frame {self.frame} packets ' + ' '.join(f'{k}={v}' for k, v in sorted(self.counts.items(), key=str)), flush=True)
            if self.peer.impair and (self.peer.dropped_out or self.peer.dropped_in):   # only once some are lost
                print(f'bad link dropped out={self.peer.dropped_out} in={self.peer.dropped_in}', flush=True)
            if self.state == 'playing' and self.frame is not None and last_frame is not None and last:
                # the host's frame rate over the last ~5 s (a laggy link must not crawl)
                fps = (self.frame - last_frame) / (now - last)
                ok = fps >= getattr(self, 'expect_fps', 1e9)
                print(f'match fps {"ok " if ok else ""}{fps:.0f}', flush=True)
                # a wait on another player (the reconnect dialog) and the match carrying on afterwards
                if fps < 2 and not getattr(self, 'stalled', False):
                    self.stalled = True
                    print('match: stalled', flush=True)
                elif fps >= 10 and getattr(self, 'stalled', False):
                    self.stalled = False
                    print(f'match: carried on ({fps:.0f} fps)', flush=True)
                    if self.forge_leave:
                        self.forge_leave_at = time.time() + self.forge_leave[1]


def orders_in(orders: bytes):
    """A match packet's orders, one by one: the type and its data."""
    i = 0
    while i < len(orders) and orders[i] < len(ORDER_SIZES):
        kind, i = orders[i], i + 1
        size = ORDER_SIZES[kind]
        if kind == 4:   # MEGAMISSION: a count first, then one target of 5 bytes for each after the first (0x64BE4C)
            size, i = size + (max(0, orders[i] - 1) * 5 if i < len(orders) else 0), i + 1
        if i + size <= len(orders):
            yield kind, orders[i:i + size]
        i += size


def dropped_in(orders: bytes) -> list:
    """The houses a match packet's orders drop (event 0x23, a u32 house)."""
    return [struct.unpack('<I', data)[0] for kind, data in orders_in(orders) if kind == 0x23]


def units_in(orders: bytes) -> list:
    """The units a match packet's orders are for (5 bytes each, as the packet has them)."""
    out = []
    for kind, data in orders_in(orders):
        if kind in (4, 6, 7, 9):   # MEGAMISSION, IDLE, SCATTER, DEPLOY: the unit comes first
            out.append(data[:5])
        if kind == 4:
            out += [data[i:i + 5] for i in range(ORDER_SIZES[4], len(data), 5)]
    return out


def orders_for(unit: bytes) -> list:
    """Every order that names the unit or building carrying it out, for this one: (packet's orders, how many). DETONATE
    isn't there: it needs a bomb. DEPLOY isn't either: it comes later, once the units stand still (forge_deploy_step). Ares's 0x60 (soldiers move between garrisoned
    buildings: a cell, then the building they leave) comes last: it is not in ORDER_SIZES."""
    nobody = struct.pack('<iB', 0x7FFFFFF0, 0)
    plain = [bytes([kind]) + unit for kind in (0x01, 0x02, 0x06, 0x07, 0x11, 0x15, 0x16)]
    move = unit + bytes([2, 0]) + nobody * 3 + bytes(1)
    orders = plain + [bytes([0x04, 1]) + move, bytes([0x05]) + move + bytes(1),
                      bytes([0x1E]) + unit + nobody, bytes([0x2A]) + unit + nobody, bytes([0x60]) + nobody + unit]
    return [(b''.join(orders), len(orders))]


# ------------------------------------------------------------------ lobby text
def wide_text(data: bytes, base: int = 68) -> str:
    """Room texts (slots, chat) are wide strings that start at packet offset 67 or 68 depending on the message:
    take the alignment whose first character is printable ASCII. A leading U+2060 (the mark of a line the game says,
    not a player: the Start countdown) is dropped."""
    for start in (base, base - 1, base + 1):
        t = data[start:].decode('utf-16-le', 'replace').split('\0', 1)[0].lstrip('⁠')
        if t and 32 <= ord(t[0]) < 127:
            return t.replace('�', '')
    return ''


def option_rows(text: str):
    """The rows of a room's options text ("...:name,side,colour,start,team,0,0,0,...:@:AI rows"): what a joiner
    compares to decide whether it is still ready. Players without their colour, then the AI rows as they are."""
    _, _, rows = text.partition(':')
    people, sep, ai = rows.partition(':@:')
    if not sep:
        return None
    f = people.split(',')
    return [(f[i], f[i + 1], f[i + 3], f[i + 4]) for i in range(0, len(f) - 7, 8)], ai


def room_id(name: str) -> int:
    """The game's id for a room (gamemd 0x5DAC00): h = rotl32(h, 1) + c over the upper-case name."""
    h = 0
    for c in name.upper():
        h = (((h << 1) | (h >> 31)) + ord(c)) & 0xFFFFFFFF
    return h


def swap_names(body: bytes, names: dict) -> bytes:
    """Room packet with player names replaced, whatever their length; the packet keeps its size. A name field (ended by
    zeros) takes the longer name's room from those zeros; in the options text (names between commas) the text grows and
    the packet's trailing zeros give way."""
    out, i, size = bytearray(), 0, len(body)
    forms = [(old.encode(enc), new.encode(enc), w) for old, new in names.items()
             for enc, w in (('latin-1', 1), ('utf-16-le', 2))]
    while i < size:
        for old, new, w in forms:
            if body.startswith(old, i):
                i += len(old)
                out += new
                grow = len(new) - len(old)
                if body[i:i + w] == bytes(w):   # a fixed field: keep what follows it in place
                    if grow > 0:
                        i += grow
                    else:
                        out += bytes(-grow)
                break
        else:
            out.append(body[i])
            i += 1
    return bytes(out[:size]).ljust(size, bytes(1))


def lobby_payload(cmd: int, name: str, chat_id: int = 0) -> bytes:
    pl = bytearray(LOBBY_LEN - HEADER_LEN)
    struct.pack_into('<I', pl, 0, cmd)
    pl[4:4 + len(name)] = name.encode('latin-1')[:15]
    if chat_id:
        struct.pack_into('<I', pl, 68 - HEADER_LEN, chat_id)   # the random id seen at offset 68 of chat announces
    return bytes(pl)


# ------------------------------------------------------------------ main
def read_args():
    ap = argparse.ArgumentParser()
    ap.add_argument('--title', help='makemap: the name the map gives itself (_ = a space, %%XX = that character)')
    ap.add_argument('--from', dest='from_map', help='makemap, host --serve-maps: start from this map file instead of the stock map ({repo} = this checkout)')
    ap.add_argument('--tile', type=int, default=5000, help='makemap terrain: the tile number the added cell names')
    ap.add_argument('--theater', help='makemap: the map\'s [Map] Theater= is this one (TEMPERATE, SNOW, URBAN, DESERT, NEWURBAN, LUNAR)')
    ap.add_argument('mode', choices=['announce', 'listen', 'query', 'host', 'join', 'remove', 'signoff', 'modetext', 'makemap'])
    ap.add_argument('--bind', default='127.0.0.1', help='local address to send from (127.0.0.2 etc.: another player on '
                    'the LAN as the game sees it)')
    ap.add_argument('args', nargs='*')
    ap.add_argument('--port', type=int, default=5001)
    ap.add_argument('--game', default='127.0.0.1:5000')
    ap.add_argument('--dump', help='append every packet received (hex) to this file')
    ap.add_argument('--lag', type=float, default=0, help='milliseconds of artificial delay on everything we send')
    ap.add_argument('--jitter', type=float, default=0, help='from the match start: 0..N ms more delay on each packet '
                    'we send, at random (packets can arrive out of order)')
    ap.add_argument('--loss-out', type=float, default=0, help='from the match start: percent of the packets we send '
                    'that are lost')
    ap.add_argument('--loss-in', type=float, default=0, help='from the match start: percent of the packets sent to us '
                    'that are lost')
    ap.add_argument('--net-seed', type=int, default=1, help='seed of the --jitter / --loss-* random numbers')
    ap.add_argument('--say', help='join: send this chat line once joined')
    ap.add_argument('--chat-at', action='append', help='join: TEXT@S = S seconds after joining, send room chat TEXT (_ = space; repeatable; the website loop 9i)')
    ap.add_argument('--spoof-chat', action='store_true', help='join, with --say: after it, two lines that pass as Battle '
                    'Lab lines: one with the U+2060 marker in front, one under the name "Battle Lab" '
                    '(the host must drop both)')
    ap.add_argument('--say-more', action='append', help='join, with --say: after it (and --spoof-chat), say this line too (_ = space; repeatable)')
    ap.add_argument('--say-flood', type=int, default=0, help='join, with --say: after the other lines, this many '
                    'lines of 55 one-letter words at once (the game lets 3 lines per 2 s '
                    'from one sender through and drops the rest)')
    ap.add_argument('--say-raw', action='store_true', help='join, with --say: after the other lines, one chat line '
                    'with no end: 112 wide letters and no zero, a 4-byte colour and nonzero padding to 475 bytes '
                    '(the game must drop it and stay up)')
    ap.add_argument('--go', action='store_true', help='announce: after the first announce, send the match start (cmd 11) '
                                                    'as if we hosted the room the game is in')
    ap.add_argument('--freeze-after-accept', type=float, help='join: right after the accept (cmd 7, acked) read and send '
                    'nothing for this many seconds, as a slow PC building its Join screen does')
    ap.add_argument('--leave-after', type=float, help='join: sign off this many seconds after joining')
    ap.add_argument('--silent-lobby', action='store_true', help='join, with --silent-after: while silent, send the '
                    "lobby screen's game query (cmd 0) to the host once a second, as a game that left the room does")
    ap.add_argument('--silent-after', type=float, help='join: stop answering this many seconds after joining; '
                    'host --room: this many seconds after a player joined, stop sending anything (no options, no '
                    'broadcasts, no acks) but keep listening, as a host the joiner no longer hears '
                    '')
    ap.add_argument('--learn', help="file for the join request's version/rules fields: 'host' saves the game's, "
                                    "'join' sends them (they differ per install)")
    ap.add_argument('--zt-join-dir', help="online: join the session hosted by the identity in this folder (the game's "
                                         "zerotier folder) with --zt-secret")
    ap.add_argument('--zt-secret', help="online: the host's 4-character secret (default: the folder's battlelab.secret, "
                                        "where the game keeps it when it hosts from the Multiplayer hub)")
    ap.add_argument('--zt-code', help='online: join this invite code')
    ap.add_argument('--zt-id', help="online: our own ZeroTier identity folder (default tools/bin/net-qol/zt-peer; made on "
                                    "first use). Several netpeers at once each need their own, plus their own "
                                    "--zt-port and --port")
    ap.add_argument('--zt-port', type=int, default=9995, help="online: our ZeroTier node's UDP port")
    ap.add_argument('--zt-idle', action='store_true', help='online, no session: only presence (friends'
                                                          ')')
    ap.add_argument('--presence', help='online: tell --friend-dir this status (_ = space: Online, Friend_request, "Hosting..." carries our '
                                       'code); presence heard from anyone is logged as "zt: presence NAME | STATUS"')
    ap.add_argument('--friend-dir', help="online: the friend's identity folder ({game}/zerotier = the game)")
    ap.add_argument('--friend-token', help="online: the friend token our friend request carries (default: the "
                                           "--friend-dir folder's friend.token)")
    ap.add_argument('--no-token', action='store_true', help='online: send our friend request without a token (the '
                                                          'game drops it: "without our token dropped")')
    ap.add_argument('--name', help="our player name where the mode doesn't take one (listen: 'peer'; the website's Friends hub still, test 9l)")
    ap.add_argument('--zt-host', help='online: host a session with this 4-character secret')
    ap.add_argument('--zt-open', action='store_true', help='online host with --presence Hosting: an Open room, under its '
                    "own short-lived ID, opened once the friend has been heard")
    ap.add_argument('--zt-game-dir', help='online: game folder whose gameplay files the bridge reports (version gate)')
    ap.add_argument('--fake-version', help='online: report this Battle Lab version instead of mod/VERSION')
    ap.add_argument('--fake-files', help='online: report this file group as changed (rules, art, ai, engine; hooks = the loaded hook DLL list)')
    ap.add_argument('--door', help='online host: strangers wait at the door; allow:SECS / deny:SECS answers each after SECS '
                    '')
    ap.add_argument('--zt-match', action='store_true', help='online: the bridge counts everything we send as match '
                    'packets (a joiner whose match is running)')
    ap.add_argument('--friends-only', action='store_true', help='online host: only friends get in, everyone else is '
                    'turned away at once')
    ap.add_argument('--zt-inject', help="online joiner: once the host refused us, send a room data frame straight to the "
                                        "node of this identity folder, 15 times (bridge env ZTB_INJECT"
                                        ")")
    ap.add_argument('--zt-poke', help='online join: SECS:PORT = SECS after joining, send every member one datagram for '
                                      'IPX socket PORT (the game must drop it '
                                      'unless it bound that socket)')
    ap.add_argument('--ping-delay', help='online: the bridge answers pings this many ms late (a slow link)')
    ap.add_argument('--door-stall', help='online host with --door allow: after letting a player in, answer nothing for SECS '
                    '(the let-in answer arrives late, as over a slow relay)')
    ap.add_argument('--reject', default='256', help='host without --room: the reason(s) a join is turned away with, '
                    "one per join request in turn (the game's reject codes: 0 name already used, 1 game full; the default 256 is no reason the game knows: only \"Request denied.\" in its chat), e.g. 1,0")
    ap.add_argument('--no-answer', action='store_true', help='host: stay listed but never answer a join request')
    ap.add_argument('--pick', action='append', help='join: SECS:R<country>,<colour>,<start>,<team>, our own row change '
                                                    'SECS after joining (repeatable; -3 = Observer, -2 = Random)')
    ap.add_argument('--pick-as', action='append', help='join: SECS:NAME:R<country>,<colour>,<start>,<team>, a row change '
                    'sent under another player\'s NAME, as a modified client could ('
                    'the host must drop it)')
    ap.add_argument('--signoff-on-reject', action='store_true', help='join: sign off when the host removes us, as a real game does')
    ap.add_argument('--say-after-reject', metavar='TEXT', help='join: once the host removes us, post this chat line in '
                    'its room anyway (_ = space), as a modified client could; the host must drop it')
    ap.add_argument('--ask-again-after-reject', type=float, help='join: this many seconds after the host removes us, ask '
                    'to join its room again from the same session (still a ZeroTier member)')
    ap.add_argument('--ask-again-after-deny', type=float, help='join, with --ask-again-after-reject: turned away at the '
                    'door, keep polling the room (cmd 0 every 2 s, as the room list of a real game does) and ask once more '
                    'after SECS; the second answer ends it')
    ap.add_argument('--room', action='store_true', help='host: run a real game room (confirm the join, send slots and '
                                                        'options, replayed from room-templates.json) instead of '
                                                        'turning joiners away')
    ap.add_argument('--fake-map', nargs='?', const='BLNOMAPX.MAP', metavar='NAME',
                    help='host --room: advertise a map the joiner does not have. '
                         "Rewrites the options (cmd 23) map file to NAME (default BLNOMAPX.MAP) and its hash to a "
                         'different value, both same-length so the packet keeps its size, so the joiner fails its '
                         'local map check and would download the file from us.')
    ap.add_argument('--random-map', choices=('bad', 'other', 'late'),
                    help="host --room: the options name a random map (RandMap.Sed). Its numbers (room text BLR1, RandomMapRoom.cpp) "
                         "are bad: one out of range; other: another map's; late: another map's for 6 s after the join, then the right ones")
    ap.add_argument('--serve-maps', metavar='KIND:NAME,...',
                    help='host --room: offer custom maps through the map transfer (mapxfer.c), one after another. Each '
                         'stage advertises NAME (a .yrm the joiner lacks; options official 0, pack and nopack 1) and serves it on '
                         'request; NAME=TITLE gives the map that name in the options (_ = a space, %%XX and %%uXXXX = that '
                         'character; else the template map\'s). KIND: good (as a Battle Lab host does), rules (good plus a [General] section: it changes the game\'s rules), hash (the offer\'s SHA-256 is wrong), '
                         'oversize (the offer claims 4 MB), check (the file fails the map check: no [IsoMapPack5]), '
                         'terrain (it names a terrain tile the game doesn\'t have), expansion (the same, a tile the Terrain Expansion has), mission (a single-player mission), foreign (good, with objects the game doesn\'t have), '
                         'digest (the options give another digest than the file\'s), nodigest (a map with no [Digest] '
                         'section; the options give the game\'s own default "No Digest", as a real host does), silent (requests get no answer), '
                         'taken (served as good, but the joiner already has another file of that name and must never '
                         'ask), change (as good, but once half of it is sent the options name the next map at once, as '
                         'a host that picks another one), other (the joiner has a file of that name, size and '
                         '[Digest] line with one other byte: it must not ask), same (the joiner has the host\'s own '
                         'file: over once it answers K1), edit (as good; then no options until the joiner is ready, '
                         'and 5 s later the host\'s file has one other byte, same size), newmode (as good, but once half of '
                         'it is sent the options name the next --pack-modes stage, with the same map), cant (refused as a host '
                         'that can not send the file; 2 s later the options name the next --pack-modes stage), pack (expansion, and '
                         'the room text BLT1 says it is played with the terrain pack --map-pack), nopack (the same with a pack '
                         'nobody has: the joiner must not ask). '
                         'A stage ends once the joiner has all of it, refuses it or cancels (silent: 10 s after its '
                         'first request; taken, other: 8 s after it is first named); 2 s later the options name the next one.')
    ap.add_argument('--map-pack', metavar='ID', default='2.02a', help='host --serve-maps pack: the terrain pack\'s id (yrbot packstore prints it), or 2.02a')
    ap.add_argument('--pack-modes', metavar='NUMBER:FILE,...',
                    help='host --room: the options name custom mode NUMBER (field 11), and before each options packet '
                         'a room text "BLM1,<NUMBER>,<SHA-256 of FILE>,<its [Mode] Name=, hex>" says which pack that '
                         'is, as a Battle Lab host does (CustomModes.cpp). One stage after another: a stage ends 2 s '
                         'after the joiner answers it (K1 / KM / K0); the last stays. FILE is any .blmode file. A '
                         'joiner\'s request for the stage\'s pack (mapxfer.c, by its SHA-256) is served, see --mode-serve.')
    ap.add_argument('--map-and-mode', action='store_true',
                    help='host --serve-maps with --pack-modes: the options name the next map and the next mode at the '
                         'same time, 2 s after the joiner answers K1 (it has both of this stage)')
    ap.add_argument('--mode-serve', default='good', metavar='KIND,...',
                    help='host --pack-modes: how each new request for the pack is answered, one kind per request (the '
                         'last one repeats): good (as a Battle Lab host does), hash (the offer\'s SHA-256 is wrong), '
                         'silent (no answer), hold (offered, but no data comes: the options name the next mode 2 s '
                         'later, as a host that picks another one; as the first kind only). With --map-and-mode, for any '
                         'request: hold = 2 s later the options name the next map and the next mode, pause = 2 s later they '
                         'name the next map, and the mode is then sent')
    ap.add_argument('--fetch-map', type=int, metavar='N',
                    help="join --ready: when the host's options name a .yrm map, answer K0 and, once N other players are "
                         'in the room, get the file through the map transfer (mapxfer.c) at about 8 KB per 0.25 s; then '
                         'check its size and the SHA-256 of the host\'s BLF1 text and answer K1')
    ap.add_argument('--lacks', metavar='pack,map,mode',
                    help='join --ready: a joiner without these: answers K0D / KMD, gets them from the host in that order (once --fetch-map N '
                         'other players are in the room), checks their SHA-256 and then answers K1; a line says how long the host was silent')
    ap.add_argument('--lacks-pause', type=float, default=0, metavar='SECS', help='join --lacks: wait this long before the last thing')
    ap.add_argument('--lacks-pack', action='store_true',
                    help="join --ready: print the terrain pack the host's BLT1 text names and answer LACKS (mapxfer.c); use with --answer-k K0")
    ap.add_argument('--ai-row', nargs='?', const='2,2,5,-2,-2', metavar='D,SIDE,COLOUR,START,TEAM',
                    help='host --room: the options have a computer player in the third row (a match the joiner watches '
                         'needs two sides, or it ends at once). Other values than the default: what a modified host '
                         'could send (-2 = Random, which a real host settles before its start)')
    ap.add_argument('--echo-picks', action='store_true',
                    help="host --room: put the joiner's own Side / Colour / Start / Team picks into its row of the "
                         'options, as a real host does')
    ap.add_argument('--options-once', action='store_true',
                    help='host --room: send the room options only in the first 4 s after a player joins (the joiner '
                         'may miss the ones sent with the join) and when a stage changes, never again after that (the '
                         'harder case: a real host repeats unchanged options about every second)')
    ap.add_argument('--options-at',
                    help='host --room: S[,S...] = send the room options exactly once at each of these seconds after a '
                         'player joins, and never otherwise (does the joiner hear a single send that early?)')
    ap.add_argument('--log-options', action='store_true',
                    help='join: print every room options text heard, with the seconds since the join and same / '
                         'changed (does a real host repeat unchanged options?)')
    ap.add_argument('--options-long', action='store_true',
                    help='host --room: 6 more players with 19-character names in the options (about 520 bytes, more '
                         'than the packet\'s 400-byte field), sent in pieces "BLO1,<id>,<piece>,<pieces>,<bytes>" as a '
                         'Battle Lab host sends long options (RoomOptions.cpp)')
    ap.add_argument('--answer-k', default='K1', metavar='TAG',
                    help="join --ready: the map / mode answer to send instead of 'K1' (e.g. KM: a missing game mode)")
    ap.add_argument('--serve-stock', default='NewHghts', metavar='NAME',
                    help='host --serve-maps: the stock map every stage is made from (NAME.mmx in --zt-game-dir)')
    ap.add_argument('--map-files', metavar='DIR', help="host --serve-maps: write the joiner's copy of each stage to "
                                                       'DIR/NAME at the start (other, edit: one byte is not the host\'s)')
    ap.add_argument('--pack-dir', metavar='DIR', help='host --serve-maps pack: serve the .mix files there as the pack --map-pack to a joiner that asks')
    ap.add_argument('--during-pack', choices=['map', 'mode', 'both'],
                    help='host --pack-dir: with 20 MB of the pack sent, the options name the next map (of the same pack), the next mode, or both')
    ap.add_argument('--map-dump', metavar='DIR', help='host --serve-maps: write the bytes of each good stage to DIR/NAME')
    ap.add_argument('--start-after-k1', type=float, metavar='SECS',
                    help='host --serve-maps / --pack-modes: broadcast GO this many seconds after the joiner says K1 '
                         '(has the map / the mode) for the last stage')
    ap.add_argument('--preview-after', type=float, metavar='SECS',
                    help="host --room: this many seconds after a player joined, send the map preview offer (cmd 25) "
                         "as a host does for a random map; prints 'room: preview acked' if the joiner answers it "
                         '(cmd 26), which is the start of its Preview.bin download. Battle Lab joiners ignore it.')
    ap.add_argument('--spoof-options', metavar='IP:PORT@SECS', help='host --room: SECS seconds after a player joined, '
                         'for 3 seconds, another room member, "spoofer" at IP:PORT (a second socket of ours), sends the '
                         'joiner our options with game mode 1, whole and in BLO1 pieces, as a modified client in the '
                         'room could. The game must take options only from the host.')
    ap.add_argument('--start-after', type=float, metavar='SECS',
                    help='host --room: broadcast the match start GO (cmd 11) this many seconds after a player joined, '
                         "as the host's Start Game does. With --fake-map this drives the joiner into its download "
                         'path, so a map-transfer block can be tested.')
    ap.add_argument('--press-start', metavar='SECS:READY', help="host --room: press Start Game as a Battle Lab host does, "
                         'SECS seconds after a player joined and again READY seconds after each time they say Ready. '
                         'Not ready: they are asked to press Ready (cmd 0x28). Ready: the countdown runs in the room chat '
                         '("5..." to "1...", "Countdown stopped: ..." when they say Not Ready), then GO. With --play we '
                         'stay in the match as its host (house 0); --match-quit-after leaves it again')
    ap.add_argument('--kick-after', type=float, help='host --room: remove the joiner this many seconds after it '
                                                     "joined, as the game's host does when it sets the joiner's row to "
                                                     'Open / Closed (cmd 8, reason 0)')
    ap.add_argument('--close-after', type=float, help='host --room: close the room (sign off) this many seconds after '
                                                      'a player joined')
    ap.add_argument('--options-after', type=float, help='host --room: send the first room options only this many '
                    'seconds after a player joined (a slow link)')
    ap.add_argument('--options-hostile', action='store_true',
                    help='host --room --options-long: first send two made-up options texts in pieces that no game can '
                         'build, as a modified host could: one over 1024 bytes, then one with a 420-byte name (under '
                         '1024 in all). The joiner must drop both and still take the real ones after them')
    ap.add_argument('--ready', action='store_true', help="join: check in like a real joiner (tell the host we have "
                                                          "the map and accept its options), so the host's Start Game "
                                                          "works; once the host starts the match, go silent (the "
                                                          "game's own disconnect handling drops us"
                                                          ")")
    ap.add_argument('--ready-after', type=float, help="join --ready: wait this many seconds after joining before "
                                                      "the first check-in (the room shows us unready meanwhile)")
    ap.add_argument('--accept-after', type=float, help="join --ready: check in with 'K1' (has the map) at once but "
                                                       "send 'A1' (ready) only this many seconds after joining")
    ap.add_argument('--unaccept-on-chat', help="join --ready: once a room chat line contains this text (_ = space), "
                                               "send 'A0' (not ready) at once, once")
    ap.add_argument('--reaccept-after', type=float, help="join --ready, with --unaccept-on-chat: 'A1' again at the "
                                                         "host's next options this many seconds after the 'A0'")
    ap.add_argument('--rejoin-after', type=float, help="join --ready: after going silent at the match start, come back "
                                                       "once this many seconds have passed and the host's game is in "
                                                       "the lobby again (it announces itself): find its game and join "
                                                       "and check in again. --leave-after then "
                                                       "counts from the rejoin")
    ap.add_argument('--play', action='store_true', help="join --ready: don't go silent at the match start: load "
                                                         "with the host and play as a player who gives no orders "
                                                         "")
    ap.add_argument('--house', type=int, default=1, help='join --play: our house index in the match (the host is 0 '
                                                         'in a 2-player room)')
    ap.add_argument('--match-silent-after', type=float, help='join --play: go silent (no replies, no acks) this many '
                                                             'seconds into the match')
    ap.add_argument('--wait-chat-say', help='join --play, with --match-silent-after: TEXT@S = S seconds after going '
                    'silent, say TEXT in the host\'s waiting box (CHAT datagram, step 3b-2 part 7); lines the host '
                    'says are printed as "chat heard: ..."')
    ap.add_argument('--match-silent-for', type=float, help='join --play: ... and come back after this many seconds '
                                                           '(without it: silent for good)')
    ap.add_argument('--match-no-ack', metavar='FROM:FOR', help='join --play: FROM seconds into the match, stop acking '
                    "the host's packets for FOR seconds while still sending our frames (a link that loses the acks "
                    "only): the host's send queue to us fills")
    ap.add_argument('--match-beacon', metavar='S[:HOUSE[:N[:SLOT[:KIND]]]][,...]', help='join --play: S seconds into the '
                    'match, place a beacon (the game\'s global cmd 0x20) at cell 40,40, as a player pressing B and '
                    'clicking does; as HOUSE (default --house; empty = default); N beacons, one a second (slots 0, 1, '
                    '2, 0, ...); SLOT forces that slot (a forged packet); KIND place (default), '
                    'delete (cmd 0x21) or text (cmd 0x22). Several specs, comma-separated, run in turn')
    ap.add_argument('--match-say', help='join --play: TEXT@S = S seconds into the match, chat TEXT (_ = space) to the '
                    "host as the game's in-match chat does (cmd 12); chat the host types in the match is printed as "
                    '"match chat heard: ..."')
    ap.add_argument('--late-progress', action='store_true', help='join --play: while the host loads, report 100%% once '
                                                                 'and then a late 98%%')
    ap.add_argument('--match-vote-after', type=float, help='join --play, with --match-silent-after: this many seconds '
                                                           "after going silent, cast the game's Drop vote against the "
                                                           'host (as a player who no longer hears it would'
                                                           ')')
    ap.add_argument('--match-vote-bad', type=int, metavar='N', help='join --play, with --match-vote-after: 4 s before '
                    'that vote, send two with the made-up player number N (outside 0-7), which the game must ignore '
                    '')
    ap.add_argument('--match-agree-after', type=float, metavar='S', help="join --play: agree to the host's Drop vote only "
                    'after S seconds, as a player who still hears the one being dropped and has to press Drop')
    ap.add_argument('--match-forge-drop', metavar='H@S', help="join --play: S seconds into the match, order house H "
                    "dropped (the game's event 0x23), though it is still there, in our own and every other player's name, "
                    'as a modified client could (the game must not drop it)')
    ap.add_argument('--match-forge-late', metavar='S', type=float, help='join --play: S seconds into the match, send an '
                    'order of a type no game has (0x50) for a frame 60 frames past (the '
                    "game's late-order log line)")
    ap.add_argument('--match-forge-targets', metavar='S', type=float, help='join --play: S seconds into the match, send '
                    'orders whose list of targets lies outside the table or is longer than the packet, as a modified '
                    'client could, an ADDPLAYER order longer than the packet '
                    ', orders with a number outside the table it is looked up in '
                    ', orders of a type or with a value no game sends'
                    ', and orders the packet ends in the middle of: '
                    'the match must carry on')
    ap.add_argument('--match-honest-orders', metavar='S', type=float, help='join --play: S seconds into the match, send '
                    'honest orders of the kinds the game checks the values of (production with a valid and a negative '
                    'number, missions -1 and 31), which do nothing for a player without a factory '
                    '(the game must not refuse them)')
    ap.add_argument('--match-forge-units', action='store_true', help="join --play: each time the host's player orders a "
                    'unit for the first time, give that unit every kind of order too, as a modified client could '
                    '(the game must ignore them)')
    ap.add_argument('--match-forge-place', metavar='N[,N...]', help='join --play, with --match-forge-units: once the '
                    "host's units are known, deploy ours, build building number N (its [BuildingTypes] entry minus 1; the first "
                    'one the game starts) and place it far from our base again and again, as a modified client could '
                    '(the game must refuse each place)')
    ap.add_argument('--match-forge-place-at', metavar='X,Y[:X,Y...][/B]', help='with --match-forge-place: the cells to '
                    'place at, in turn (default: six cells far apart); /B sends B of them in each try (a sweep: once one '
                    'works the building is gone, so the game logs no more refusals)')
    ap.add_argument('--match-forge-leave', metavar='H@S', help='join --play: S seconds after the match has carried on '
                    'from a wait, surrender and leave in the name of house H, who is still there, as a modified client '
                    'could (nothing may happen to that player)')
    ap.add_argument('--match-vote-house', type=int, metavar='H', help='join --play, with --match-vote-after: vote out the '
                    'player of house H instead of the host, who is still there, in every player\'s name '
                    '(the game must not drop them)')
    ap.add_argument('--match-surrender-after', type=float, help='join --play: surrender (the DESTRUCT event, as the '
                                                                "game's Surrender: the house blows up) this many seconds "
                                                                'into the match; netpeer plays on as a defeated house')
    ap.add_argument('--expect-fps', type=float, default=1e9, help="join --play: mark a 5 s window whose host frame "
                                                                  'rate reaches this as "match fps ok N"')
    ap.add_argument('--process-time', action='store_true', help='join --play: report a PROCESS_TIME event every 4 s '
                                                                "until we surrender, as a real game does, so the host's "
                                                                'TIMING events run')
    ap.add_argument('--save-rejoin', action='store_true', help="join --play: while silent (--match-silent-after), still "
                    "take a save the host sends; its GO brings us back into the match, as a "
                    "player whose game crashed and who rejoins")
    ap.add_argument('--save-send-back', type=float, help='join --play: this many seconds after a save was received and '
                    'its GO came, go silent again (the host takes a save only while its match waits), send the same '
                    'save back to the host and tell it to load (the host as the receiver)')
    ap.add_argument('--send-back-note', action='store_true', help="join --play, with --save-send-back: the save carries "
                    "its note, as a rejoin's save for our own house does; refused once, it is sent again"
                    "")
    ap.add_argument('--save-corrupt', action='store_true', help='join --play, with --save-send-back: first send a copy '
                    'with one byte changed (the host must refuse it: the hash differs), then the real one')
    ap.add_argument('--save-stall', action='store_true', help='join --play, with --save-rejoin: take the save the host '
                    'sends but never finish it (a link too slow, or a game that means harm)')
    ap.add_argument('--offer-endless', metavar='FROM:TO', help='join --play, with --match-silent-after: from FROM to TO '
                    'seconds after going silent, offer the host a save that never finishes coming in')
    ap.add_argument('--rejoin-ready-after', type=float, default=1.0, help='join --play: after a save was loaded (a rejoin), '
                    'say Ready this many seconds later (the Ready step: the match stays paused until every player '
                    'has; default 1)')
    ap.add_argument('--rejoin-no-ready', action='store_true', help='join --play: never say Ready after a rejoin (a '
                    'player who is away)')
    ap.add_argument('--rejoin-ready-script', help='join --play: after a save was loaded, press Ready / Not ready at '
                    'these seconds, e.g. 1:1,4:0,7:1 (state 1 Ready, 0 Not ready; each press gets the next number, as '
                    'the game numbers them; a third 0 plays a modified game: every game must ignore it)')
    ap.add_argument('--rejoin-no-ready-from', type=int, metavar='N', help='join --play: from load N on (1 = the first), '
                    'never say Ready: one match can hold a Ready step where the peer presses and then one where it is '
                    'away (72-net-rejoin-ready)')
    ap.add_argument('--match-silent-again', type=float, metavar='SECS', help='join --play, with --save-rejoin: this '
                    'many seconds after the frames move after load 1, go silent once more (as --match-silent-after), '
                    'so the host saves and both load a second time')
    ap.add_argument('--surrender-after-moving', type=float, metavar='SECS', help='join --play: surrender this many '
                    'seconds after the frames move after the last load (with --match-silent-again: after load 2)')
    ap.add_argument('--note-bad-mode', nargs='?', type=int, const=1, default=0, metavar='N',
                    help='join --play, with --save-serve: on serve N (default 1) send the note with a game mode index '
                    'out of range: the restarted game must refuse it')
    ap.add_argument('--note-bad-house', type=int, default=0, metavar='N', help='join --play, with --save-serve: on serve N '
                    'the note says we are house 8 (players are 0 to 7): the restarted game must '
                    'refuse it')
    ap.add_argument('--serve-again', action='store_true', help='join --play, with --save-serve: when the game that took '
                    'the served save is gone again (6 s), serve the save once more (each restart of one match gets it)')
    ap.add_argument('--save-serve', action='store_true', help="join --play: when the host's game is gone (no match "
                    "packet for 6 s) after a save was received, be the PC that waits: offer that save, with its note, "
                    "to the host's address until its restarted game takes it")
    ap.add_argument('--serve-surrender-after', type=float, help='join --play, with --save-serve: surrender this many '
                    'seconds after the served save runs on the host')
    ap.add_argument('--match-file', help="join --play: the game's match file ({game}/BLMATCH.NET): the match id an ask "
                    "carries and the one a game's ask must carry (step 3b-1)")
    ap.add_argument('--ask-after-silent', type=float, help='join --play, with --match-silent-after and --save-rejoin: '
                    'this many seconds after going silent, ask the host to get back in (as a restarted game does), once '
                    'a second until a save is offered')
    ap.add_argument('--ask-after-surrender', type=float, help='join --play: this many seconds after our surrender ask '
                    "once more for 15 s (the host's match is over: it must answer \"ended\")")
    ap.add_argument('--serve-on-ask', action='store_true', help='join --play, with --save-serve: serve the save when the '
                    "host's restarted game asks for it (step 3b-1), not when its game has been gone six seconds")
    ap.add_argument('--ask-replies', default='serve', help="join --play: our reply to each ask episode in turn (a try "
                    "number of 1 starts the next): serve, dropped, ended or none; the last one repeats")
    ap.add_argument('--match-quit-after', type=float, help='join --play: surrender (the EXIT event) this many seconds '
                                                           'into the match (counted from the start of the match). '
                                                           'The others see "NAME has left the game."; the house stays '
                                                           '(only a lost connection blows it up)')
    ap.add_argument('--vanish-after', type=float, help='host --room: vanish this many seconds after a player joined '
                                                       '(no sign off; online: the bridge is killed, so no goodbye '
                                                       'either, like a crash or a pulled cable). host without --room: '
                                                       'vanish this many seconds after starting (a listed game crashes). '
                                                       'join: vanish this many seconds after joining (online: '
                                                       'the bridge is killed too, so the host hears nothing more)')
    ap.add_argument('--stop-file', help='end now, as if the seconds were up, once this file exists (yrbot peerstop)')
    return ap.parse_args()


def make_map(a):
    # makemap KIND FILE: write a custom map made from the stock map (--serve-stock) to FILE and end, for a test
    # that needs one in the game folder before a start. KIND: good (as it is), rules (plus a [General] section,
    # as --serve-maps rules: the launcher and the game mark it "rules changed") or rules-overlays (rules, and every
    # cell names an overlay the game doesn't have), client (as another client's maps: a name, only that client's
    # own modes in GameMode=, MinPlayer=1, a Briefing line longer than the game's 511 bytes and the rule and
    # trigger lines that crashed the game), nodigest (the same basics without [Digest], with standard modes) or
    # noname (as good, without [Basic] Name=: the game lists it as "No Name") or terrain (one cell has a terrain
    # tile the game doesn't have, as in a map made with a fan-made terrain pack; --tile N: that tile number instead), foreign (one unit, soldier, aircraft,
    # building and tree with names the game doesn't have, as in a map made for another mod) or noart (the same four
    # added to the type lists by the map, with no picture in the game), or two the launcher's Import refuses: damaged (a
    # letter in the packed terrain that is no base64) and fewstarts (one start position).
    # --from FILE starts from that map instead of the stock one; --theater NAME makes its theater another.
    if len(a.args) != 2 or a.args[0] not in ('good', 'rules', 'rules-overlays', 'client', 'nodigest', 'noname', 'terrain', 'foreign', 'foreign-rules', 'noart', 'damaged', 'fewstarts'):
        sys.exit('netpeer: makemap KIND FILE (KIND good, rules, rules-overlays, client, nodigest, noname, terrain, foreign, foreign-rules, noart, damaged or fewstarts)')
    if a.from_map:   # --from: a map of the test's own (one made with a terrain pack), not the stock one
        with open(a.from_map.replace('{repo}', ROOT.rstrip('/\\')), 'rb') as f:
            data = f.read()
    else:
        data = stock_map(a.zt_game_dir or r'C:\Games\Battle Lab\Game', a.serve_stock)
    if a.args[0] == 'rules-overlays':
        data = odd_overlays(data)
    if a.args[0] in ('client', 'nodigest'):
        data = client_map(data, a.args[0] == 'nodigest')
    elif a.args[0] == 'terrain':
        data = terrain_map(data, a.tile)
    elif a.args[0] in ('foreign', 'foreign-rules', 'noart'):
        data = foreign_map(data, a.args[0] == 'noart')
        if a.args[0] == 'foreign-rules':   # both marks
            data += b'\r\n[General]\r\nRepairStep=1\r\n'
    elif a.args[0] == 'damaged':
        import re
        data = re.sub(rb'(?m)(^\[IsoMapPack5\][^\n]*\n1=)..', rb'\1!!', data, count=1)
    elif a.args[0] == 'fewstarts':
        import re
        data = re.sub(rb'(?ms)^\[Waypoints\].*?(?=^\[)', lambda m: re.sub(rb'(?m)^[1-7]=[^\n]*\n', b'', m.group()), data, count=1)
    elif a.args[0] == 'noname':
        import re
        # the stock maps have none in [Basic] today; one there would be taken out
        data = re.sub(rb'(?ms)(^\[Basic\][^\n]*\n(?:(?!\[)[^\n]*\n)*?)Name=[^\n]*\n', rb'\1', data, count=1)
    elif a.args[0] != 'good':
        data += b'\r\n[General]\r\nRepairStep=1\r\n'
    if a.theater:   # --theater: the same terrain read as another theater's (its tiles' numbers then mean other tiles)
        import re
        data = re.sub(rb'(?mi)^Theater=[^\r\n]*', b'Theater=' + a.theater.upper().encode('ascii'), data, count=1)
    if a.title:   # --title: the map's own name ([Basic] Name=), %XX and _ (a space) as in test lines
        import re
        title = re.sub(r'%([0-9A-Fa-f]{2})', lambda m: chr(int(m.group(1), 16)), a.title.replace('_', ' ')).encode('latin-1')
        data = re.sub(rb'(?ms)(^\[Basic\][^\n]*\n(?:(?!\[)[^\n]*\n)*?)Name=[^\n]*\n', rb'\1', data, count=1)
        data = re.sub(rb'(?m)^\[Basic\][ \t]*\r?\n', lambda m: b'[Basic]\r\nName=' + title + b'\r\n', data, count=1)
    # yrbot's TEST_FILE_MARK first (an INI comment): deletetestfile and run-tests remove only files that start so
    data = b'; Battle Lab test file\r\n' + data
    with open(a.args[1], 'wb') as f:
        f.write(data)
    print(f'map: wrote {a.args[0]} {os.path.basename(a.args[1])} ({len(data)} bytes)', flush=True)
    print('netpeer done', flush=True)


def open_peer(a):
    """The connection to the game the options ask for: loopback, or ZeroTier through ztbridge.exe."""
    if a.args and a.mode in ('host', 'join'):
        # %XX in the player name is that character (test scripts split on spaces and lines): a name with a line feed,
        # "bob%0Azz"
        import re
        a.args[0] = re.sub(r'%([0-9A-Fa-f]{2})', lambda m: chr(int(m.group(1), 16)), a.args[0])
    if a.zt_join_dir:   # {root} = this repository (47-host-bye-match joins another netpeer's identity)
        a.zt_join_dir = a.zt_join_dir.replace('{root}', ROOT)
    if a.zt_join_dir and not a.zt_secret:   # the game hosts from the Multiplayer hub: its own stored secret
        try:
            a.zt_secret = open(os.path.join(a.zt_join_dir, 'battlelab.secret')).read().strip()
        except OSError:
            sys.exit('netpeer: no --zt-secret and no battlelab.secret in ' + a.zt_join_dir)
    zt = (['join-dir', a.zt_join_dir, a.zt_secret] if a.zt_join_dir else ['join', a.zt_code] if a.zt_code
          else ['host', a.zt_host] if a.zt_host else ['idle', '-'] if a.zt_idle else None)
    ident = None
    if zt:
        try:
            version = open(ROOT + 'mod/VERSION').read().strip()
        except OSError:
            version = 'dev'
        ident = {'gamedir': a.zt_game_dir or r'C:\Games\Battle Lab\Game', 'version': a.fake_version or version,
                 'name': a.name or (a.args[0] if a.args and a.mode != 'listen' else 'peer'), 'tamper': a.fake_files, 'pong_delay': a.ping_delay,
                 'presence': a.presence.replace('_', ' ') if a.presence else None, 'friend_dir': a.friend_dir,
                 'friend_token': '-' if a.no_token else a.friend_token,
                 'door': a.door, 'doorstall': a.door_stall, 'friendsonly': '1' if a.friends_only else None, 'status': '5000' if a.play else None,
                 'match': '1' if a.zt_match else None,
                 'open': '1' if a.zt_open else None,
                 'inject': a.zt_inject.replace('{root}', ROOT) if a.zt_inject else None}
    peer = Peer(a.port, a.game, zt, ident, a.zt_id.replace('{root}', ROOT) if a.zt_id else None, a.zt_port, a.bind)
    peer.lag = a.lag / 1000.0
    peer.jitter, peer.loss_out, peer.loss_in = a.jitter / 1000.0, a.loss_out / 100.0, a.loss_in / 100.0
    peer.net_rng = random.Random(a.net_seed)
    if a.dump:
        dumpf = open(a.dump, 'a')
        peer.dump = lambda p, data, addr: (dumpf.write(f"{time.time():.3f} code={p['code']} cmd={p.get('cmd')} "
                                                        f"{addr[0]}:{addr[1]} {data.hex()}" + chr(10)), dumpf.flush())
    return peer


def run_listen(a, peer):
    secs = float(a.args[0]) if a.args else 10
    end = time.time() + secs
    while running(end):
        peer.pump(min(end, time.time() + 0.5))


def run_host(a, peer):
    # host [NAME] [SECONDS]: announce ourselves and answer the lobby's "query game" with "answer game", so a game
    # named NAME shows in the player's Games list (answer: cmd 1, name, byte 68 = 1, as the game's own host sends)
    name = a.args[0] if a.args else 'netpeer'
    secs = float(a.args[1]) if len(a.args) > 1 else 10
    chat_id = random.randint(1, 0x7FFFFFFF)
    answer = bytearray(lobby_payload(1, name))
    answer[67 - HEADER_LEN] = 1   # IsOpen: bit 0 of packet byte 67 (gamemd 0x5E0221 copies it to the games list)
    answer[68 - HEADER_LEN] = 1   # as the game's own host sends

    # answer player (cmd 3) as the game's own host sends it (0x5DFF6E): name, byte 45 = 0x38, u32 at 75 = the room
    # id of our name. A joiner ignores an answer whose id isn't that of the game it asked about (0x5E0532), so the
    # host never gets into its player list and every room packet after it is dropped
    # (the old fixed 0x04AE is the id of "test" only).
    player = bytearray(lobby_payload(3, name))
    player[45 - HEADER_LEN] = 0x38
    struct.pack_into('<I', player, 75 - HEADER_LEN, room_id(name))

    room = {'joiner': None, 'at': None, 'name': ''}
    templates = {}
    if a.room:
        import json
        tf = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'room-templates.json')
        templates = {k: bytes.fromhex(v) for k, v in json.load(open(tf)).items() if not k.startswith('_')}

    # --serve-maps: the stages, each a map file of ours to offer (made in memory from a stock map)
    serve = {'stages': [], 'i': 0, 'tx': None}
    if a.serve_maps:
        import hashlib
        if a.from_map:   # --from: a map file of ours instead of a stock one (the website's clip 9w8)
            with open(a.from_map.replace('{repo}', ROOT.rstrip('/\\')), 'rb') as f:
                base = f.read()
        else:
            base = stock_map(a.zt_game_dir or r'C:\Games\Battle Lab\Game', a.serve_stock)
        for item in a.serve_maps.split(','):
            kind, _, fname = item.partition(':')
            fname, _, title = fname.partition('=')
            if kind not in ('good', 'rules', 'hash', 'oversize', 'check', 'terrain', 'expansion', 'mission', 'foreign', 'digest', 'nodigest', 'silent', 'taken', 'change', 'other', 'same', 'edit', 'newmode', 'cant', 'pack', 'nopack') or not fname:
                sys.exit(f'netpeer: --serve-maps: bad stage {item!r}')
            data = base.replace(b'[IsoMapPack5]', b'[IsoMapPackX]', 1) if kind == 'check' else base
            if kind == 'terrain':
                data = terrain_map(base)
            if kind in ('expansion', 'pack', 'nopack'):
                data = terrain_map(base, first_expansion_tile(base))
            if kind == 'mission':
                data = mission_map(base)
            if kind == 'foreign':
                data = foreign_map(base)
            if kind == 'rules':   # a good map that changes the game's rules (custom maps: the launcher and the game mark it)
                data = base + b'\r\n[General]\r\nRepairStep=1\r\n'
            if kind == 'nodigest':   # no [Digest] section, as 13 of 730 community maps
                data = client_map(base, True)
            if kind == 'change':   # other bytes than the next map's, so a mix of the two can't pass for either
                data = base + b'\r\n; changed\r\n'
            mine = data   # --map-files: the joiner's copy, the host's own bytes but for other / edit
            if kind in ('other', 'edit'):   # two files of one size and one [Digest] line, one byte apart
                data, mine = data + b'\r\n; copy A\r\n', data + b'\r\n; copy B\r\n'
            if a.map_files:
                os.makedirs(a.map_files, exist_ok=True)
                open(os.path.join(a.map_files, fname), 'wb').write(mine)
            digest = map_digest(data) or 'No Digest'   # a file with none: the game's own default, what a real host's options give
            serve['stages'].append({'kind': kind, 'name': fname, 'title': title, 'data': data, 'sha': hashlib.sha256(data).digest(),
                                    'digest': 'BLwrongBLwrongBLwrongBLwro0=' if kind == 'digest' else digest})
        print(f"map: serving {len(serve['stages'])} stage(s) made from {a.from_map or a.serve_stock} ({len(base)} bytes)", flush=True)

    def stage():
        return serve['stages'][serve['i']] if serve['stages'] else None

    # --pack-modes: the stages, each a custom mode number and the pack (.blmode) it stands for
    packs = {'stages': [], 'i': 0}
    if a.pack_modes:
        import hashlib
        for item in a.pack_modes.split(','):
            num, _, path = item.partition(':')
            if not num.isdigit() or not path:
                sys.exit(f'netpeer: --pack-modes: bad stage {item!r}')
            data = open(path, 'rb').read()
            pname, section = b'', b''
            for line in data.splitlines():
                line = line.strip()
                if line.startswith(b'['):
                    section = line.strip(b'[]').lower()
                elif section == b'mode' and line.lower().startswith(b'name='):
                    pname = line[5:].strip()
            packs['stages'].append({'num': int(num), 'sha': hashlib.sha256(data).hexdigest(), 'name': pname,
                                    'data': data})
        print(f"mode: {len(packs['stages'])} stage(s)", flush=True)

    def pstage():
        return packs['stages'][packs['i']] if packs['stages'] else None

    def blm_packet() -> bytes:
        """Our room text naming the pack behind the options' mode number (CustomModes.cpp)."""
        ps = pstage()
        body = room_packet('23')
        at = 67 - HEADER_LEN
        text = f"BLM1,{ps['num']},{ps['sha']},{ps['name'].hex()}".encode('latin-1')
        return body[:at] + text + b'\0' * (len(body) - at - len(text))

    def blf_packet() -> bytes:
        """Our room text naming the SHA-256 of the stage's map file (NetMapDownload.cpp)."""
        st = stage()
        body = room_packet('23')
        at = 67 - HEADER_LEN
        text = f"BLF1,{st['sha'].hex()},{len(st['data'])},{st['name']}".encode('latin-1')
        return body[:at] + text + b'\0' * (len(body) - at - len(text))

    def blt_packet() -> bytes:
        """Our room text naming the terrain pack the stage's map is played with (TerrainPack.cpp)."""
        st = stage()
        body = room_packet('23')
        at = 67 - HEADER_LEN
        pid, pname = (a.map_pack, 'Terrain Expansion TX2') if st['kind'] == 'pack' else ('0b' * 32, 'Other Pack')
        text = f"BLT1,{pid},{pname.encode().hex()},{st['name']}".encode('latin-1')
        return body[:at] + text + b'\0' * (len(body) - at - len(text))

    def send_options(to):
        if a.options_after and time.time() - room['at'] < a.options_after:
            return
        if a.options_after and not room.get('after_said'):
            room['after_said'] = True
            print('room: first options sent', flush=True)
        if pstage():
            peer.send(0, blm_packet(), to)
        st = stage()
        if st and st['kind'] == 'edit' and st.get('done_at') and not room.get('ready') and time.time() - st['done_at'] < 10:
            return   # edit: nothing from the host between the download and the joiner's Ready
        if st:
            peer.send(0, blf_packet(), to)
        if st and st['kind'] in ('pack', 'nopack'):
            peer.send(0, blt_packet(), to)
        if a.random_map:
            good = '0,0,2,60877,1,0,1,53,90,22,19,20,14,84,65,1'   # digest 00077EAF
            right = a.random_map == 'late' and room.get('at') and time.time() - room['at'] > 6
            numbers = good if right else good.replace('60877', '99999' if a.random_map == 'bad' else '60878')
            if right and not room.get('random_said'):
                room['random_said'] = True
                print('map: the right numbers sent', flush=True)
            body = room_packet('23')
            at = 67 - HEADER_LEN
            peer.send(0, body[:at] + f'BLR1,{numbers}'.encode().ljust(len(body) - at, b'\0'), to)
        if not a.options_long:
            peer.send(0, room_packet('23'), to)
            return
        if a.options_hostile and time.time() - room['at'] < 3:
            return   # the game takes no options in the moment it joins: the hostile ones must not get lost there
        # --options-long: 6 more players before the AI slots (':@:'), then the text in 360-byte pieces
        body = room_packet('23')
        at = 67 - HEADER_LEN
        text = body[at:].split(b'\0', 1)[0]
        extra = b''.join(f'Longnameplayer{k:05d},-2,{k + 2},-2,-2,0,0,0,'.encode() for k in range(6))
        head, sep, tail = text.partition(b':@:')
        if not sep:
            sys.exit('netpeer: the options template has changed')

        def send_pieces(whole):
            pieces = [whole[i:i + 360] for i in range(0, len(whole), 360)]
            room['options_id'] = (room.get('options_id', 0) + 1) % 1000
            for k, piece in enumerate(pieces):
                t = f"BLO1,{room['options_id']},{k},{len(pieces)},".encode() + piece
                peer.send(0, body[:at] + t + b'\0' * (len(body) - at - len(t)), to)
            return pieces

        if a.options_hostile and not room.get('hostile_said'):
            room['hostile_said'] = True
            for what, players in (('over 1024 bytes', extra * 4), ('a 420-byte name', b'N' * 420 + b',-2,2,-2,-2,0,0,0,')):
                bad = head + b',' + players[:-1] + sep + tail
                send_pieces(bad)
                print(f'room: hostile options sent, {what}, {len(bad)} bytes', flush=True)
        long_text = head + b',' + extra[:-1] + sep + tail
        pieces = send_pieces(long_text)
        if not room.get('options_said'):
            room['options_said'] = True
            print(f'room: options sent long, {len(long_text)} bytes in {len(pieces)} pieces', flush=True)

    def spoof_options():
        """--spoof-options: the options with mode 1 in them, from a member who isn't the host."""
        if 'spoofer' not in room:
            ip, _, port = a.spoof_options.partition('@')[0].partition(':')
            room['spoofer'] = Peer(int(port), a.game, bind=ip)
            who = bytearray(player)   # "I'm in this room too" (cmd 3): the game adds it to its player list
            who[4:13] = b'spoofer\0\0'
            room['spoofer'].send(0, bytes(who), room['joiner'])
            time.sleep(0.5)
        at = 67 - HEADER_LEN
        body = bytearray(room_packet('23'))
        body[4:at] = b'spoofer'.ljust(at - 4, b'\0')
        text = bytes(body[at:]).split(b'\0', 1)[0]
        parts = text.split(b',', 11)
        parts[10] = b'1'
        text = b','.join(parts)
        half = len(text) // 2
        for t in (text, b'BLO1,7,0,2,' + text[:half], b'BLO1,7,1,2,' + text[half:]):
            room['spoofer'].send(0, bytes(body[:at]) + t + b'\0' * (len(body) - at - len(t)), room['joiner'])
        print('room: options sent by another member', flush=True)

    def stage_done(why: str):
        st = stage()
        if st and not st.get('done_at'):
            st['done_at'] = time.time()
            print(f"map: {st['name']} {why}", flush=True)
            if why == 'all received' and st['kind'] in ('good', 'rules', 'nodigest') and a.map_dump:
                os.makedirs(a.map_dump, exist_ok=True)
                open(os.path.join(a.map_dump, st['name']), 'wb').write(st['data'])
        serve['tx'] = None

    def serve_chunks(tx, start):
        st = stage()
        top = tx['chunks'] // 2 if st['kind'] == 'change' else tx['chunks']
        for k in range(start, min(top, tx['next'] + MX_WINDOW)):
            piece = st['data'][k * MX_CHUNK:(k + 1) * MX_CHUNK]
            peer._out(mx_build(MX_DATA, struct.pack('<II', tx['id'], k) + piece), room['joiner'])
            tx['sent'] = k + 1

    pack = {'files': None, 'id': None, 'sent': 0}

    def pack_raw(kind, b, addr):
        """--pack-dir: the terrain pack of a pack stage, served as mod/engine/net/packxfer.c does (REQ, GET; OFFER, DATA)."""
        rid = struct.unpack_from('<I', b)[0]
        if kind == 1:
            if not a.pack_dir or b[4:36].hex() != a.map_pack:
                print('pack: asked, not answered', flush=True)
                return
            if pack['files'] is None:
                names = sorted((n for n in os.listdir(a.pack_dir) if n.lower().endswith('.mix')), key=str.lower, reverse=True)
                pack['files'] = [(n, open(os.path.join(a.pack_dir, n), 'rb').read()) for n in names]
                pack['at'] = []
                first = 0
                for n, d in pack['files']:
                    pack['at'].append(first)
                    first += (len(d) + MX_CHUNK - 1) // MX_CHUNK
                pack['offer'] = struct.pack('<HB', MX_CHUNK, len(names)) + b''.join(
                    struct.pack('<I', len(d)) + hashlib.sha256(d).digest() + bytes([len(n.encode())]) + n.encode() for n, d in pack['files'])
            if pack['id'] != rid:
                pack['id'], pack['sent'] = rid, 0
                peer.quiet, peer.heard_at = 0, time.time()
                print(f"pack: offered {len(pack['files'])} files", flush=True)
            peer._out(mx_build(0x22, b[:4] + pack['offer']), addr)
        elif rid != pack['id']:
            return
        elif kind == 8:
            start = struct.unpack_from('<I', b, 4)[0]
            for i in range(256):
                if b[8 + (i >> 3)] >> (i & 7) & 1:
                    k = start + i
                    f = max(j for j, first in enumerate(pack['at']) if first <= k)
                    off = (k - pack['at'][f]) * MX_CHUNK
                    peer._out(mx_build(0x23, struct.pack('<IIHB', rid, k, 0, 64) + pack['files'][f][1][off:off + MX_CHUNK]), addr)
                    pack['sent'] += 1
            if a.during_pack and not pack.get('changed') and pack['sent'] >= 20000:
                pack['changed'] = True
                if a.during_pack in ('map', 'both'):
                    serve['i'] += 1
                if a.during_pack in ('mode', 'both'):
                    packs['i'] += 1
                print(f"room: now map {stage()['name']}, mode {pstage()['num'] if pstage() else '-'}, with part of the pack sent", flush=True)
                send_options(room['joiner'])
        elif kind in (4, 6):
            quiet = max(peer.quiet, time.time() - peer.heard_at)
            print(f"pack: the joiner's game {'went on in the room' if quiet < 1.2 else 'WAS SILENT'} (longest silence {quiet:.1f} s)", flush=True)
            pack['id'] = None
            print(f"pack: {'all received' if kind == 4 else 'stopped by the joiner'} ({pack['sent']} chunks sent)", flush=True)

    def map_raw(data, addr):
        m = mx_parse(data)
        st = stage()
        if not m or not st or not room['joiner']:
            return
        kind, b = m
        if kind >> 4 == 2 and addr[0] == room['joiner'][0]:   # from the joiner's socket for packs, not the game's
            pack_raw(kind & 15, b, addr)
            return
        if addr != room['joiner']:
            return
        if kind == MX_REQ and len(b) == 8 + 64 + 34:
            rid, length = struct.unpack_from('<II', b)
            want = b[8:72].split(b'\0', 1)[0].decode('latin-1')
            if st['kind'] in ('taken', 'other', 'same', 'nopack') and 'asked' not in st:
                st['asked'] = time.time()
                print(f'map: request for taken {want}', flush=True)   # 38b, 38e: must never come
            if st['kind'] == 'silent' or st.get('done_at'):
                if 'asked' not in st:
                    st['asked'] = time.time()
                    print(f'map: request for {want} not answered', flush=True)
                return
            if st['kind'] == 'cant' and want == st['name']:
                st.setdefault('cant_at', time.time())
                peer._out(mx_build(MX_REFUSE, struct.pack('<IB', rid, 2)), addr)
                print(f'map: {want} refused (the host can not send it)', flush=True)
                return
            if want != st['name'] or length != len(st['data']):
                peer._out(mx_build(MX_REFUSE, struct.pack('<IB', rid, 1)), addr)
                print(f'map: request for {want} refused (not our map)', flush=True)
                return
            if serve['tx'] and serve['tx']['id'] == rid:
                pass   # the same request again: our offer is sent once more below
            else:
                serve['tx'] = {'id': rid, 'next': 0, 'sent': 0, 'chunks': (len(st['data']) + MX_CHUNK - 1) // MX_CHUNK,
                               'at': time.time()}
            if st['kind'] == 'good' and 'forged' not in st:
                # As another PC on the LAN could: the host's address, not its port. First a lobby packet (it must
                # not make the joiner take this port for the host's), then an offer that would end the download.
                import socket
                f = st['forged'] = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                f.bind((peer.sock.getsockname()[0], 0))
                f.sendto(packet(0, random.randint(1, 1 << 20), lobby_payload(2, 'forger')), addr)
                f.sendto(mx_build(MX_OFFER, struct.pack('<IIH', rid, len(st['data']) - 1, MX_CHUNK) + st['sha']), addr)
                f.sendto(mx_build(MX_REFUSE, struct.pack('<IB', rid, 1)), addr)
                print(f"map: forged offer for {st['name']} sent from another port", flush=True)
            size = 4 * 1024 * 1024 + 1 if st['kind'] == 'oversize' else len(st['data'])
            sha = bytes([st['sha'][0] ^ 1]) + st['sha'][1:] if st['kind'] == 'hash' else st['sha']
            peer._out(mx_build(MX_OFFER, struct.pack('<IIH', rid, size, MX_CHUNK) + sha), addr)
            print(f"map: offered {st['name']} ({size} bytes)", flush=True)
        elif kind == MX_ACK and len(b) == 9 and serve['tx'] and struct.unpack_from('<I', b)[0] == serve['tx']['id']:
            tx = serve['tx']
            nxt, state = struct.unpack_from('<IB', b, 4)
            if state == 2:
                stage_done('refused by the joiner')
            elif state == 1 or nxt >= tx['chunks']:
                stage_done('all received')
            elif st['kind'] == 'change' and nxt >= tx['chunks'] // 2:
                serve['old'] = tx['id']
                stage_done(f"half sent ({nxt} of {tx['chunks']} chunks), the host picks another map")
                st['done_at'] -= 2   # no wait before the next map
            else:
                if st['kind'] == 'newmode' and nxt >= tx['chunks'] // 2 and 'newmode' not in st and packs['i'] + 1 < len(packs['stages']):
                    st['newmode'] = True   # the same map goes on, the options name the next mode
                    packs['i'] += 1
                    print(f"room: next mode {pstage()['num']} with half of the map sent", flush=True)
                    send_options(room['joiner'])
                stalled = nxt == tx['next'] and time.time() - tx['at'] > 0.3
                if nxt > tx['next'] or stalled:
                    tx['at'] = time.time()
                tx['next'] = max(tx['next'], nxt)
                serve_chunks(tx, nxt if stalled else max(tx['sent'], nxt))
        elif kind == MX_CANCEL and serve.get('old') == struct.unpack_from('<I', b)[0]:
            serve['old'] = None
            print('map: old download cancelled by the joiner', flush=True)
        elif kind == MX_CANCEL:
            stage_done('cancelled by the joiner')

    # --pack-modes: the stage's pack, served to the joiner on request (mapxfer.c's mode pack transfer)
    mserve = {'tx': None, 'kinds': a.mode_serve.split(','), 'n': 0}

    def mode_chunks(tx, start):
        data = pstage()['data']
        for k in range(start, min(tx['chunks'], tx['next'] + MX_WINDOW)):
            piece = data[k * MX_CHUNK:(k + 1) * MX_CHUNK]
            peer._out(mx_build(MX_MODE | MX_DATA, struct.pack('<II', tx['id'], k) + piece), room['joiner'])
            tx['sent'] = k + 1

    def mode_raw(kind, b, addr):
        ps = pstage()
        if not ps:
            return
        tx = mserve['tx']
        base = kind & 0x0F
        if base == MX_REQ and len(b) == 36:
            rid = struct.unpack_from('<I', b)[0]
            if b[4:].hex() != ps['sha']:
                peer._out(mx_build(MX_MODE | MX_REFUSE, struct.pack('<IB', rid, 1)), addr)
                print('mode: request for another pack refused', flush=True)
                return
            if not tx or tx['id'] != rid:
                how = mserve['kinds'][min(mserve['n'], len(mserve['kinds']) - 1)]
                mserve['n'] += 1
                tx = mserve['tx'] = {'id': rid, 'next': 0, 'sent': 0, 'how': how, 'at': time.time(),
                                     'chunks': (len(ps['data']) + MX_CHUNK - 1) // MX_CHUNK, 'offered': False}
                print(f"mode: request for pack {ps['num']} ({how})", flush=True)
            if tx['how'] == 'silent':
                return
            sha = bytes.fromhex(ps['sha'])
            if tx['how'] == 'hash':
                sha = bytes([sha[0] ^ 1]) + sha[1:]
            peer._out(mx_build(MX_MODE | MX_OFFER, struct.pack('<IIH', rid, len(ps['data']), MX_CHUNK) + sha), addr)
            if not tx['offered']:
                tx['offered'] = True
                if tx['how'] in ('hold', 'pause'):
                    ps['held'] = time.time()
                print(f"mode: offered pack {ps['num']} ({len(ps['data'])} bytes)", flush=True)
        elif base == MX_ACK and len(b) == 9 and tx and struct.unpack_from('<I', b)[0] == tx['id']:
            nxt, state = struct.unpack_from('<IB', b, 4)
            if state == 2:
                mserve['tx'] = None
                print(f"mode: pack {ps['num']} refused by the joiner", flush=True)
            elif state == 1 or nxt >= tx['chunks']:
                mserve['tx'] = None
                print(f"mode: pack {ps['num']} all received", flush=True)
            else:
                stalled = nxt == tx['next'] and time.time() - tx['at'] > 0.3
                if nxt > tx['next'] or stalled:
                    tx['at'] = time.time()
                tx['next'] = max(tx['next'], nxt)
                if tx['how'] in ('hold', 'pause'):
                    return
                mode_chunks(tx, nxt if stalled else max(tx['sent'], nxt))
        elif base == MX_CANCEL and len(b) >= 4 and mserve.get('old') == struct.unpack_from('<I', b)[0]:
            mserve['old'] = None
            print('mode: old download cancelled by the joiner', flush=True)
        elif base == MX_CANCEL and tx:
            mserve['tx'] = None
            print(f"mode: pack {ps['num']} cancelled by the joiner", flush=True)

    def raw_in(data, addr):
        m = mx_parse(data)
        if m and m[0] & 0xF0 == MX_MODE:
            if addr == room['joiner']:
                mode_raw(m[0], m[1], addr)
        else:
            map_raw(data, addr)

    if serve['stages'] or packs['stages']:
        peer.raw = raw_in

    def room_packet(cmd: str) -> bytes:
        """A captured room packet (host 'test', joiner 'peer') with our name and the joiner's swapped in."""
        body = swap_names(templates[cmd][HEADER_LEN:], {'test': name, 'peer': room['name'] or 'peer'})
        if cmd == '23' and a.ai_row:   # difficulty, side, colour, start, team; side and colour -1 = no AI there
            at = 67 - HEADER_LEN
            head, sep, rows = body[at:].split(b'\0', 1)[0].partition(b':@:')
            f = rows.split(b',')
            if not sep or f[10:15] != [b'0', b'-1', b'-1', b'-2', b'-2']:
                sys.exit('netpeer: the options template has changed')
            f[10:15] = a.ai_row.encode('ascii').split(b',')   # the default's side and colour are set, as a real host's at Start
            new = head + sep + b','.join(f)
            body = body[:at] + new + b'\0' * (len(body) - at - len(new))
        if cmd == '23' and room.get('pick'):   # --echo-picks
            at = 67 - HEADER_LEN
            text = body[at:].split(b'\0', 1)[0]
            row = f",{room['name'] or 'peer'},".encode('latin-1')
            new = text.replace(row + b'0,-2,-2,-2,', row + room['pick'].encode('latin-1') + b',', 1)
            if new == text and room['pick'] != '0,-2,-2,-2':
                sys.exit('netpeer: the options template has changed')
            body = body[:at] + new + b'\0' * (len(body) - at - len(new))
        if cmd == '23' and stage():
            # --serve-maps: the options name this stage's map: max players 2, official or not, its length, file, digest
            st = stage()
            official = int(st['kind'] in ('pack', 'nopack'))   # as the Terrain Expansion's own maps: Official=yes
            at = 67 - HEADER_LEN
            text = body[at:].split(b'\0', 1)[0]
            new = text.replace(b',8,1,97641,NearOreF.MAP,C2h6TheqfHMLTJaV8cg+x/hXq9Q=:',
                               f",2,{official},{len(st['data'])},{st['name']},{st['digest']}:".encode('latin-1'), 1)
            if st['title']:   # the map's name: the field before those, the template's own is replaced
                front, sep, rest = new.partition(f",2,{official},{len(st['data'])},{st['name']},".encode('latin-1'))
                new = front.rsplit(b',', 1)[0] + b',' + options_name(st['title']) + sep + rest
            if new == text or at + len(new) >= len(body):
                sys.exit('netpeer: the options template has changed')
            body = body[:at] + new + b'\0' * (len(body) - at - len(new))
        if cmd == '23' and pstage() is not None:
            # --pack-modes: field 11 (the mode number) of the options names this stage's custom mode
            at = 67 - HEADER_LEN
            text = body[at:].split(b'\0', 1)[0]
            parts = text.split(b',', 11)
            if len(parts) < 12 or not parts[10].isdigit():
                sys.exit('netpeer: the options template has changed')
            parts[10] = str(pstage()['num']).encode()
            new = b','.join(parts)
            if at + len(new) >= len(body):
                sys.exit('netpeer: the options are too long')
            body = body[:at] + new + b'\0' * (len(body) - at - len(new))
        if cmd == '23' and a.random_map:
            size = len(body)
            body = body.replace(b'NearOreF.MAP', b'RandMap.Sed', 1).replace(b'C2h6TheqfHMLTJaV8cg+x/hXq9Q=', b'00077EAF', 1).ljust(size, b'\0')
        if cmd == '23' and a.fake_map is not None:
            # Point the options at a map the joiner does not have. Same-length edits keep the packet's size and
            # the comma layout: the template map is NearOreF.MAP (12 chars) + hash C2h6TheqfHMLTJaV8cg+x/hXq9Q=
            # (28 chars). The joiner's local map check (gamemd 0x6951F0, name + digest) then fails.
            name12 = (a.fake_map + ' ' * 12)[:12].replace(' ', '_').encode('latin-1')
            body = body.replace(b'NearOreF.MAP', name12, 1)
            body = body.replace(b'C2h6TheqfHMLTJaV8cg+x/hXq9Q=', b'BLnomapBLnomapBLnomapBLnom0=', 1)
        return body

    def room_say(text: str):
        # A line of the game's own in the room chat (RoomReady.cpp SayToRoom: U+2060 in front, no "[name] " shown)
        msg = bytearray(lobby_payload(12, name))
        line = ('\u2060' + text + '\r\n').encode('utf-16-le')
        msg[68 - HEADER_LEN:68 - HEADER_LEN + len(line)] = line
        msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
        struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(name))
        peer.send(0, bytes(msg), room['joiner'])
        print(f'room: said {text}', flush=True)

    def send_go():
        # Westwood NET_GO: the host pressed Start Game. The real host broadcasts cmd 11; we also send it to the
        # joiner so it is not missed on one PC.
        go = lobby_payload(11, name)
        peer.send(0, go, room['joiner'])
        peer.send(1, go)
        room['started'] = True
        print('room: started (go)', flush=True)
        if a.play:
            match.start(None, room['joiner'])

    def press_start():
        # --press-start, once per pass of the loop below
        first, _, after = a.press_start.partition(':')
        now = time.time()
        if room.get('count') is not None:
            if now >= room['count_at']:
                if room['count'] == 0:
                    room['count'] = None
                    send_go()
                else:
                    room_say(f"{room['count']}...")
                    room.update(count=room['count'] - 1, count_at=now + 1.0)
        elif not room.get('pressed') and now - room['at'] >= float(first) and not room.get('ready'):
            room['pressed'] = True
            peer.send(0, lobby_payload(0x28, name), room['joiner'])   # the game's own nudge (0x5E3630)
            print('room: start refused, asked for Ready', flush=True)
        elif room.get('press') and room.get('ready') and now - room['ready'] >= float(after or 2):
            room.update(press=False, count=5, count_at=now)
            print('room: start pressed, countdown', flush=True)

    # the match with --play: we are its host, house 0 (a joiner's game is house 1), and play it as the null player
    match = Match(peer, name, a.dump, 0, a.match_silent_after, a.match_silent_for, a.match_quit_after,
                  a.match_surrender_after)
    match.expect_fps = a.expect_fps

    def on_packet(p, data, addr):
        if a.play and room.get('started'):
            match.on_packet(p, data, addr)
            return
        if p['code'] == 2:
            return
        if room.get('silent'):   # --silent-after: only listen for the joiner's sign-off
            if p.get('cmd') == 10 and addr == room['joiner']:
                print(f"room: {room['name']} left", flush=True)
                room.update(joiner=None, at=None)
            return
        if a.room and p.get('cmd') == 6 and room['joiner'] is None:
            if a.learn:   # the joiner's version/rules fields, for a later 'join' (as without --room)
                open(a.learn, 'w').write(data[40:].hex())
                print(f'learned join fields -> {a.learn}', flush=True)
            room.update(joiner=addr, at=time.time(), name=p.get('name', ''))
            for cmd in ('7', '23', '22'):
                if cmd == '23':
                    send_options(addr)
                else:
                    peer.send(0, room_packet(cmd), addr)
            print(f"room: {room['name']} joined", flush=True)
            return
        if a.room and p.get('cmd') == 10 and addr == room['joiner']:
            print(f"room: {room['name']} left", flush=True)
            room.update(joiner=None, at=None)
            return
        if a.room and p.get('cmd') == 26 and addr == room['joiner'] and not room.get('preview_acked'):
            room['preview_acked'] = True
            print('room: preview acked', flush=True)   # the joiner would now download Preview.bin
            return
        if a.room and p.get('cmd') == 23 and addr == room['joiner']:
            # the joiner's answer to our options: 'K1' has the map, 'K0' / 'K2' not (gamemd 0x5E55E4 / 0x5E567E),
            # 'A1' / 'A0' ready or not. Before the room-id fix above none came
            text = data[67:].split(b'\0', 1)[0].decode('latin-1')
            print(f"room: {room['name']} sent {text[:40]!r}", flush=True)
            if (text[:2] == 'K1' and a.start_after_k1 is not None and stage() and serve['i'] == len(serve['stages']) - 1
                    and not room.get('k1_at')):
                room['k1_at'] = time.time()   # --start-after-k1: the joiner has the last stage's map
            if text[:2] == 'K1' and stage() and stage()['kind'] == 'same':
                stage_done('answered K1')
            ps = pstage()
            if ps and text[:1] == 'K' and ps.get('answer') != text[:2]:
                # --pack-modes: this stage is answered (K1 has it, KM not); a K1 after a KM: the joiner downloaded it
                ps['answered'] = ps.get('answered') or time.time()
                ps['answer'] = text[:2]
                print(f"mode: {ps['num']} answered {text[:2]}", flush=True)
                if (text[:2] == 'K1' and a.start_after_k1 is not None and packs['i'] == len(packs['stages']) - 1
                        and not room.get('k1_at')):
                    room['k1_at'] = time.time()   # --start-after-k1: the joiner has the last stage's mode
            if text[:2] in ('A0', 'A1') and (text[1] == '1') != bool(room.get('ready')):
                room['ready'] = time.time() if text[1] == '1' else None
                room['press'] = bool(room['ready'])   # --press-start: Start again once ready for a while
                if room.get('count') is not None and not room['ready']:
                    room['count'] = None
                    room_say(f"Countdown stopped: {room['name']} is not ready.")
            return
        if a.room and p.get('cmd') == 24 and addr == room['joiner']:
            # the joiner's own row as it picked it: 'R<side>,<colour>,<start>,<team>'
            text = data[67:].split(b'\0', 1)[0].decode('latin-1')
            print(f"room: {room['name']} picks {text[:40]!r}", flush=True)
            if a.echo_picks and text[:1] == 'R' and text.count(',') == 3:
                room['pick'] = text[1:]
                send_options(addr)
            return
        if p.get('cmd') == 0:
            peer.send(0, bytes(answer), addr)
        elif p.get('cmd') == 2 and p.get('name') == name:
            peer.send(0, bytes(player), addr)
        elif p.get('cmd') == 6 and not a.room:
            if a.no_answer:   # a listed game that never answers a join (a host still on its score screen)
                print('ignored a join', flush=True)
                return
            # the joiner's version/rules fields (packet bytes 40..LOBBY_LEN): saved so 'join' can send matching ones
            if a.learn:
                open(a.learn, 'w').write(data[40:].hex())
                print(f'learned join fields -> {a.learn}', flush=True)
            # we can't run a real room yet: turn the joiner away politely (reject join, reason --reject)
            reject = bytearray(lobby_payload(8, ''))
            reasons = [int(x) for x in a.reject.split(',')]
            if room.get('reject_id') != p['id']:   # a resend of the same request keeps its reason
                room['reject_id'] = p['id']
                room['rejects'] = room.get('rejects', -1) + 1
            why = reasons[min(room['rejects'], len(reasons) - 1)]
            struct.pack_into('<I', reject, 67 - HEADER_LEN, why)   # u32 at 67, as the game's own reject (0x5DB637)
            print(f'rejected a join, reason {why}', flush=True)
            peer.send(0, bytes(reject), addr)

    start = time.time()
    end = start + secs
    while running(end):
        if a.play and room.get('started'):
            match.tick()
            peer.pump(min(end, time.time() + 0.02), on_packet)
            continue
        if room.get('silent'):   # --silent-after: the joiner hears nothing from us any more; we still listen
            peer.pump(min(end, time.time() + 1.0), on_packet)
            continue
        if (a.room and a.silent_after is not None and room['joiner']
                and time.time() - room['at'] >= a.silent_after):
            room['silent'] = True
            peer.mute = True
            print('room: going silent (still listening)', flush=True)
            continue
        peer.send(1, lobby_payload(4, name, chat_id))
        if not a.room and a.vanish_after is not None and time.time() - start >= a.vanish_after:
            # lobby only: a host that crashes while listed: no sign off, no goodbye
            print('lobby: vanished (no sign off, no goodbye)', flush=True)
            for b in BRIDGES:
                b.kill()
            BRIDGES.clear()
            print('netpeer done', flush=True)
            os._exit(0)
        if room['joiner']:
            if a.options_at:
                # exactly once at each chosen second after the join, nothing else
                sent = room.setdefault('options_at_sent', set())
                for s in a.options_at.split(','):
                    if s not in sent and time.time() - room['at'] >= float(s):
                        sent.add(s)
                        send_options(room['joiner'])
                        print(f'room: options sent once at {time.time() - room["at"]:.1f} s', flush=True)
            elif not a.options_once or time.time() - room['at'] < 4:
                send_options(room['joiner'])   # the game's host repeats its options every ~2 s
            since = time.time() - room['at']
            if a.preview_after is not None and since >= a.preview_after and not room.get('previewed'):
                room['previewed'] = True
                peer.send(0, lobby_payload(25, name), room['joiner'])   # the host's preview offer (cmd 25)
                print('room: preview offered', flush=True)
            if a.spoof_options:
                at_s = float(a.spoof_options.partition('@')[2])
                if at_s <= since < at_s + 3 and time.time() - room.get('spoofed', 0) >= 1:
                    room['spoofed'] = time.time()
                    spoof_options()
            if a.start_after is not None and since >= a.start_after and not room.get('started'):
                send_go()
            st = stage()
            if st and st['kind'] == 'edit' and room.get('ready') and time.time() - room['ready'] >= 5 and 'edited' not in st:
                import hashlib
                st['edited'] = True   # the host changes its file, not its size: only the SHA-256 text tells
                st['data'] = st['data'].replace(b'; copy A', b'; copy C')
                st['sha'] = hashlib.sha256(st['data']).digest()
                print(f"map: {st['name']} edited by the host, same size", flush=True)
            both = a.map_and_mode and st and pstage()
            if both and both.get('answer') == 'K1' and serve['i'] + 1 < len(serve['stages']):
                both.setdefault('has_both', time.time())
                if time.time() - both['has_both'] >= 2:
                    serve['i'] += 1
                    packs['i'] += 1
                    print(f"room: next map {stage()['name']} and next mode {pstage()['num']}", flush=True)
                    send_options(room['joiner'])
            if a.map_and_mode and pstage() and mserve['tx'] and time.time() - pstage().get('held', time.time()) >= 2 and serve['i'] + 1 < len(serve['stages']):
                held = mserve['tx']   # the mode is asked for and not sent: the host picks another map meanwhile
                pstage().pop('held')
                serve['i'] += 1
                if held['how'] == 'hold':   # ... and another mode
                    packs['i'] += 1
                    mserve.update(old=held['id'], tx=None)
                print(f"room: next map {stage()['name']}, mode {pstage()['num']}, while the mode was awaited", flush=True)
                send_options(room['joiner'])
                if held['how'] == 'pause':   # ... and the mode goes on
                    held['how'] = 'good'
                    mode_chunks(held, 0)
            if st and time.time() - st.get('cant_at', time.time()) >= 2 and packs['i'] + 1 < len(packs['stages']):
                st['cant_at'] = time.time() + 9999
                packs['i'] += 1
                print(f"room: next mode {pstage()['num']} after the map that can't be sent", flush=True)
                send_options(room['joiner'])
            if st and not both and serve['i'] + 1 < len(serve['stages']):   # --serve-maps: on to the next map
                if st['kind'] == 'silent' and st.get('asked') and time.time() - st['asked'] >= 10:
                    stage_done('not sent (silent)')
                if st['kind'] in ('taken', 'other', 'nopack') and not st.get('done_at'):
                    st.setdefault('named', time.time())
                    if time.time() - st['named'] >= 8:
                        stage_done(f"not asked ({st['kind']})")
                if st.get('done_at') and time.time() - st['done_at'] >= 2:
                    serve['i'] += 1
                    print(f"map: next map {stage()['name']}", flush=True)
                    send_options(room['joiner'])
            ps = pstage()
            moved = ps and ps.get('held' if packs['i'] == 0 and mserve['kinds'][0] == 'hold' else 'answered')
            if ps and not both and packs['i'] + 1 < len(packs['stages']) and moved and time.time() - moved >= 2:
                packs['i'] += 1   # --pack-modes: on to the next mode
                if mserve['tx']:
                    mserve.update(old=mserve['tx']['id'], tx=None)
                print(f"mode: next mode {pstage()['num']}", flush=True)
                send_options(room['joiner'])
            if (room.get('k1_at') and a.start_after_k1 is not None and not room.get('started')
                    and time.time() - room['k1_at'] >= a.start_after_k1):
                send_go()
                if a.play:
                    continue
            if a.press_start and not room.get('started'):
                press_start()
                if room.get('started'):
                    continue
            if a.kick_after is not None and since >= a.kick_after and not room.get('kicked'):
                kick = bytearray(lobby_payload(8, ''))   # the game's own: 0x5DB600 (from 0x5EC9F0) sends cmd 8
                struct.pack_into('<I', kick, 67 - HEADER_LEN, 4)   # with reason 4
                peer.send(0, bytes(kick), room['joiner'])
                room['kicked'] = True
                print(f"room: kicked {room['name']}", flush=True)
                room.update(joiner=None, at=None)
                peer.pump(min(end, time.time() + 1.0), on_packet)
                continue
            if a.close_after is not None and since >= a.close_after:
                peer.send(0, room_packet('10'), room['joiner'])   # sign off, as the game's host does
                peer.send(1, room_packet('10'))
                print('room: closed (sign off)', flush=True)
                peer.pump(time.time() + 3.0, on_packet)
                return
            if a.vanish_after is not None and since >= a.vanish_after:
                print('room: vanished (no sign off, no goodbye)', flush=True)
                for b in BRIDGES:
                    b.kill()
                BRIDGES.clear()
                print('netpeer done', flush=True)
                os._exit(0)
        peer.pump(min(end, room['count_at'] if room.get('count') is not None else end, time.time() + 1.0), on_packet)


class Lacks:
    """join --lacks: a joiner that lacks some of what the host's room is played with (pack, map, mode) and gets each from the
    host as a real one does: packxfer.c's pull for the pack, mapxfer.c for the map and the mode, one after the other."""
    WINDOW = 512   # pack chunks asked for and not here yet

    def __init__(self, a, peer, state):
        self.a, self.peer, self.state = a, peer, state
        self.todo = [k for k in ('pack', 'map', 'mode') if k in a.lacks.split(',')]
        self.named, self.now, self.next_at = {}, None, 0.0
        peer.raw = self.raw
        try:
            peer.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
        except OSError:
            pass

    def tag(self):
        return None if not self.todo else 'KMD' if self.todo[0] == 'mode' else 'K0D'

    def heard(self, text):
        import re
        if text.startswith('BLT1,'):
            self.named['pack'] = bytes.fromhex(text[5:].split(',')[0])
        elif text.startswith('BLM1,'):
            self.named['mode'] = bytes.fromhex(text.split(',')[2])
        elif text.startswith('BLF1,'):
            self.named['sha'] = text.split(',', 3)[1]
        m = re.search(r',\d+,[01],(\d+),([^,:]+\.yrm),([^:,]+):', text, re.I) if text[:1].isdigit() else None
        if m:
            self.named['map'] = (int(m[1]), m[2], m[3])

    def tick(self):
        now = time.time()
        others = len(self.state.get('others', []))
        if not self.todo or not self.state['joined'] or (self.now is None and others < (self.a.fetch_map or 0)):
            return
        what = self.todo[0]
        if what not in self.named or (what == 'map' and 'sha' not in self.named) or now < self.next_at:
            return
        if self.now is None:
            self.now = {'what': what, 'id': random.randint(1, 1 << 30), 'asked': 0.0, 'chunks': None, 'parts': {}, 'out': {}, 'next': 0,
                        'acked': 0.0}
            self.peer.quiet, self.peer.heard_at = 0, now
            print(f'lacks: asks for the {what}', flush=True)
        d = self.now
        if d['chunks'] is None:
            if now - d['asked'] >= 0.5:
                d['asked'] = now
                rid = struct.pack('<I', d['id'])
                if what == 'pack':
                    kind, body = 0x21, rid + self.named['pack'] + b'\0'
                elif what == 'mode':
                    kind, body = MX_MODE | MX_REQ, rid + self.named['mode']
                else:
                    length, fname, digest = self.named['map']
                    kind, body = MX_REQ, rid + struct.pack('<I', length) + fname.encode('latin-1').ljust(64, b'\0') + digest.encode('latin-1').ljust(34, b'\0')
                self.peer._out(mx_build(kind, body), self.state['host'])
        elif what == 'pack':
            self.ask(now)
        elif now - d['acked'] >= 0.1:
            d['acked'] = now
            low = next((k for k in range(d['chunks']) if k not in d['parts']), d['chunks'])
            if low == d['chunks']:
                self.over(b''.join(d['parts'][k] for k in range(low)))
            else:
                self.peer._out(mx_build((MX_MODE if what == 'mode' else 0) | MX_ACK, struct.pack('<IIB', d['id'], low, 0)), self.state['host'])

    def ask(self, now):
        d = self.now
        want = [k for k, at in d['out'].items() if now - at > 1.0]
        while len(d['out']) < self.WINDOW and d['next'] < d['chunks']:
            d['out'][d['next']] = now
            want.append(d['next'])
            d['next'] += 1
        want.sort()
        while want:
            start, bits, rest = want[0], bytearray(32), []
            for k in want:
                if k - start < 256:
                    bits[(k - start) >> 3] |= 1 << ((k - start) & 7)
                    d['out'][k] = now
                else:
                    rest.append(k)
            self.peer._out(mx_build(0x28, struct.pack('<II', d['id'], start) + bits), self.state['host'])
            want = rest

    def raw(self, data, addr):
        m, d = mx_parse(data), self.now
        if not m or not d or addr != self.state['host'] or len(m[1]) < 4 or struct.unpack_from('<I', m[1])[0] != d['id']:
            return
        kind, b = m
        family, kind = kind >> 4, kind & 15
        if family != ('map', 'mode', 'pack').index(d['what']):
            return
        if family == 2:   # P_OFFER 2, P_DATA 3, P_REFUSE 5
            if kind == 2 and d['chunks'] is None:
                d['files'], at, first = [], 7, 0
                for _ in range(b[6]):
                    size, n = struct.unpack_from('<I', b, at)[0], b[at + 36]
                    d['files'].append((first, size, b[at + 4:at + 36]))
                    first += (size + MX_CHUNK - 1) // MX_CHUNK
                    at += 37 + n
                d['chunks'] = first
                print(f"lacks: the pack is offered, {len(d['files'])} files, {first} KB", flush=True)
                self.ask(time.time())
            elif kind == 3 and d['chunks'] is not None:
                k = struct.unpack_from('<I', b, 4)[0]
                if d['out'].pop(k, None) is not None:
                    d['parts'][k] = b[11:]   # after how long the host held it (PX_DATA_HDR)
                    if len(d['parts']) == d['chunks']:
                        self.over(None)
                    elif len(d['out']) <= self.WINDOW // 2:
                        self.ask(time.time())
        elif kind == MX_OFFER and d['chunks'] is None:
            size, chunk = struct.unpack_from('<IH', b, 4)
            d['chunks'] = (size + chunk - 1) // chunk
        elif kind == MX_DATA and d['chunks'] is not None:
            k = struct.unpack_from('<I', b, 4)[0]
            if k < d['chunks']:
                d['parts'].setdefault(k, b[8:])
        if kind == MX_REFUSE:
            print(f"lacks: the host refused the {d['what']}, reason {b[4]}", flush=True)
            self.now, self.next_at = None, time.time() + 1

    def over(self, whole):
        import hashlib
        d, what = self.now, self.now['what']
        quiet = max(self.peer.quiet, time.time() - self.peer.heard_at)
        rid = struct.pack('<I', d['id'])
        if what == 'pack':
            self.peer._out(mx_build(0x24, rid), self.state['host'])
            good = True
            for first, size, sha in d['files']:
                n = (size + MX_CHUNK - 1) // MX_CHUNK
                data = b''.join(d['parts'][k] for k in range(first, first + n))
                good = good and len(data) == size and hashlib.sha256(data).digest() == sha
        else:
            self.peer._out(mx_build((MX_MODE if what == 'mode' else 0) | MX_ACK, rid + struct.pack('<IB', d['chunks'], 1)), self.state['host'])
            good = hashlib.sha256(whole).hexdigest() == (self.named['mode'].hex() if what == 'mode' else self.named['sha'])
        print(f"lacks: the {what} is {'here, the SHA-256 is right' if good else 'BAD'}", flush=True)
        print(f"lacks: the host {'went on in the room' if quiet < 3 else 'WAS SILENT'} (longest silence {quiet:.1f} s)", flush=True)
        self.now = None
        if good:
            self.todo.pop(0)
            self.next_at = time.time() + (self.a.lacks_pause if len(self.todo) == 1 else 0)
            self.state['checkin'] = (0, self.state['host'])   # said at once, as a real joiner
            print(f"lacks: {'still ' + ','.join(self.todo) if self.todo else 'nothing'}", flush=True)


def run_join(a, peer):
    # join [NAME] [SECONDS]: find the player's game (query game -> answer game) and ask to join it (cmd 6,
    # Westwood NET_QUERY_JOIN); then keep answering whatever the host sends (acks) and print it.
    name = a.args[0] if a.args else 'netpeer'
    secs = float(a.args[1]) if len(a.args) > 1 else 10
    state = {'asked': False, 'host': None, 'joined': None}

    # --fetch-map: want (length, file, digest) of the host's options, sha and size of its BLF1 text, the download
    import hashlib
    fetch = {}

    def fetch_heard(text):
        import re
        if text.startswith('BLF1,'):
            f = text.split(',', 3)
            fetch['blf'] = (f[1], int(f[2]), f[3])
        m = re.search(r',\d+,[01],(\d+),([^,:]+\.yrm),([^:,]+):', text, re.I) if text[:1].isdigit() else None
        if m and (int(m[1]), m[2], m[3]) != fetch.get('want'):
            fetch.update(want=(int(m[1]), m[2], m[3]), id=random.randint(1, 1 << 30), parts={}, chunks=None,
                         asked=0.0, acked=0.0, said=0, ok=False, over=False)
            print(f'map: missing {m[2]}', flush=True)

    def fetch_tick():
        now = time.time()
        if (not fetch.get('want') or fetch['ok'] or fetch['over'] or not state['joined']
                or len(state.get('others', [])) < a.fetch_map):
            return
        length, fname, digest = fetch['want']
        if fetch['chunks'] is None:
            if now - fetch['asked'] >= 0.5:
                if not fetch['asked']:
                    print(f'map: asked for {fname}', flush=True)
                fetch['asked'] = now
                peer._out(mx_build(MX_REQ, struct.pack('<II', fetch['id'], length)
                                   + fname.encode('latin-1').ljust(64, b'\0')
                                   + digest.encode('latin-1').ljust(34, b'\0')), state['host'])
            return
        if now - fetch['acked'] < 0.25:
            return
        fetch['acked'] = now
        low = next((k for k in range(fetch['chunks']) if k not in fetch['parts']), fetch['chunks'])
        fetch['said'] = said = min(low, fetch['said'] + 8)   # slow on purpose, so several downloads overlap
        if said < fetch['chunks']:
            peer._out(mx_build(MX_ACK, struct.pack('<IIB', fetch['id'], said, 0)), state['host'])
            if said >= fetch['chunks'] // 2 and not fetch.get('half'):
                fetch['half'] = True
                print(f'map: half of {fname}', flush=True)
            return
        peer._out(mx_build(MX_ACK, struct.pack('<IIB', fetch['id'], said, 1)), state['host'])
        data = b''.join(fetch['parts'][k] for k in range(fetch['chunks']))
        blf = fetch.get('blf')
        good = len(data) == length and bool(blf) and blf[1:] == (length, fname) and hashlib.sha256(data).hexdigest() == blf[0]
        fetch.update(ok=good, over=True)
        print(f"map: {fname} {'complete, the SHA-256 is right' if good else 'BAD'} ({len(data)} bytes)", flush=True)
        if good:
            state['checkin'] = (0, state['host'])   # K1 and A1 at once

    def fetch_raw(data, addr):
        m = mx_parse(data)
        if not m or addr != state['host'] or not fetch.get('want') or len(m[1]) < 4:
            return
        kind, b = m
        if struct.unpack_from('<I', b)[0] != fetch['id'] or fetch['over']:
            return
        if kind == MX_OFFER and len(b) == 42 and fetch['chunks'] is None:
            size, chunk = struct.unpack_from('<IH', b, 4)
            fetch['chunks'] = (size + chunk - 1) // chunk
            print(f"map: offered {fetch['want'][1]} ({size} bytes)", flush=True)
        elif kind == MX_DATA and fetch['chunks'] is not None:
            k = struct.unpack_from('<I', b, 4)[0]
            if k < fetch['chunks']:
                fetch['parts'].setdefault(k, b[8:])
        elif kind == MX_REFUSE:
            fetch['over'] = True
            print(f'map: refused by the host, reason {b[4]}', flush=True)

    lacks = Lacks(a, peer, state) if a.lacks else None
    if a.fetch_map is not None and not lacks:
        peer.raw = fetch_raw

    def checkin_tags():
        # --accept-after: 'K1' (has the map) at once, 'A1' (ready) only this many seconds after joining, so the
        # host's Start Game meets a player who has the map but isn't ready
        k = a.answer_k   # --answer-k: 'K1' unless a test says otherwise (KM: a missing game mode)
        if fetch.get('want') and not fetch.get('ok'):   # --fetch-map: not there yet
            return ('K0',)
        if lacks and lacks.tag():
            return (lacks.tag(),)
        if random_map_lacks(state.get('options', ''), state.get('random')):
            return ('K0',)
        if a.accept_after and not (state['joined'] and time.time() - state['joined'] >= a.accept_after):
            return (k,)
        # --unaccept-on-chat / --reaccept-after: 'A0' (not ready, the game's own un-accept) from the chat line
        # on, so the host's Start countdown meets a player who takes Ready back
        ua = state.get('unaccepted_at')
        if ua and not (a.reaccept_after is not None and time.time() - ua >= a.reaccept_after):
            return (k, 'A0')
        return (k, 'A1')

    match = Match(peer, name, a.dump, a.house, a.match_silent_after, a.match_silent_for, a.match_quit_after,
                  a.match_surrender_after)
    match.process_time = a.process_time
    match.expect_fps = a.expect_fps
    match.vote_after, match.vote_bad = a.match_vote_after, a.match_vote_bad
    match.vote_house = a.match_vote_house
    if a.match_forge_drop:
        out, _, at = a.match_forge_drop.partition('@')
        match.forge_drop = (int(out), float(at), [a.house] + [h for h in range(4) if h not in (a.house, int(out))])
    if a.match_forge_targets is not None:
        # our house's lists end the table at list 64 - 8 * house
        nobody, past = struct.pack('<iB', 0x7FFFFFF0, 0), 64 - 8 * a.house

        def move(where, n, sent):
            return bytes([0x04, n]) + nobody + struct.pack('<BB', 2, where) + nobody * 3 + bytes(1) + nobody * sent
        # Twice past the table; more targets than the packet holds; a stored list past the table; an order of type 0.
        # Then ADDPLAYER (0x1F: a length, then that much data), in one packet: one
        # that holds its 3 bytes and one that claims 2 GB. Then numbers outside their tables,
        # too high and negative: ALLY's house, SPECIAL_PLACE's superweapon, ANIMATION's both.
        # Each counts as one order. Then orders of a type or with a value no game sends, three
        # packets: production with a number outside its list, a negative one for PRODUCE and an unknown kind of thing;
        # types the game never sends in a LAN or online match (SPECIAL, RESPONSE_TIME, ABOUTTOEXIT, FALLBACKHOST),
        # two SAVEGAMEs in a row (no bytes: the first runs, the second comes too soon) and 0x50, nobody's (no bytes,
        # last); speed, latency and TIMING values out of range (rate 0 and 11, delay 400, 0 frames a second), one
        # TIMING in range, which only the master's game sends (we never are: the host's house comes first), and
        # missions 40 and -128. Last, 14 bytes of an order of 65 (0x26) after a 0x19, which count as none (on_game sends another). First two honest ones, for three
        # units: list 7, then the same as it is stored.
        far = 0x10000000
        made_up = [struct.pack('<B3i2h', 0x0B, 7, far, 0, 0, 0)] + [
            struct.pack('<B3i', kind, rtti, n, 0)
            for kind, rtti, n in ((0x0E, 40, -1), (0x0E, 99, 0), (0x0E, 40, far), (0x0F, 7, far), (0x10, 16, far),
                                  (0x2E, 3, far))]
        never = [struct.pack('<Bi', 0x18, 0), bytes([0x1B, 1, 0x27]), struct.pack('<Bi', 0x28, 7), bytes([0x1D, 0x1D, 0x50])]
        # latency 1 is in range, but the game sends it only in internet mode (rooms run in LAN mode)
        values = [struct.pack('<Bi', 0x0D, 9), struct.pack('<Bi', 0x24, 9), struct.pack('<Bi', 0x24, 1)] + [
            struct.pack('<BHHB', 0x20, fps, ahead, rate) for fps, ahead, rate in ((30, 200, 0), (30, 20, 11),
                                                                               (30, 400, 2), (0, 20, 2), (30, 20, 2))] + [
            bytes([0x04, 1]) + nobody + bytes([40, 0]) + nobody * 3 + bytes(1),
            bytes([0x05]) + nobody + bytes([0x80]) + nobody * 2 + bytes(8)]
        match.forge_targets = (a.match_forge_targets, [
            (move(7, 3, 2), 3), (move(7, 0, 0), 3), (move(past, 60, 59), 1), (move(past, 60, 59), 1),
            (move(0, 200, 0), 1), (move(100, 0, 0), 1), (bytes(1), 1),
            (struct.pack('<BI3xBI', 0x1F, 3, 0x1F, 0x7FFFFFF0), 2),
            (b''.join(struct.pack('<BiBi4xB4i', 0x03, n, 0x12, n, 0x14, n, n, 0, 0) for n in (far, -1)), 6),
            # Ally with the host and the alliance off again: honest, they run. Between them our first superweapon, which isn't
            # charged: in range, but refused (the game itself would skip it).
            (struct.pack('<BiBi4xBi', 0x03, 0, 0x12, 0, 0x03, 0), 3),
            (b''.join(made_up), len(made_up)), (b''.join(never), 7), (b''.join(values), len(values)),
            # An alliance with our own house, and ChronoWarp (superweapon 4) with no charged Chronosphere.
            # Then a speed order in two packets of its own stamped
            # far past every PC's frame (0x7FFFFFF0, and 0x90000000, past the signed range): the game takes
            # them as late, so they neither hold its order list nor run.
            (struct.pack('<BiBi4x', 0x03, a.house, 0x12, 4), 2),
            (struct.pack('<Bi', 0x0D, 6), 1, (0x7FFFFFF0, 0x90000000)),
            (bytes([0x19, 0x26]) + bytes(13), 0)])
    if a.match_honest_orders is not None:
        # Honest orders of the kinds whose values the game checks, in one packet: build the
        # first unit type, hold it, cancel it, cancel all of a kind (number -1), place a building with number -1 (as the
        # game does), and two missions for nobody: -1 (none) and 31. Without a factory they do nothing.
        nobody = struct.pack('<iB', 0x7FFFFFF0, 0)
        honest = [struct.pack('<B3i', kind, rtti, n, 0) for kind, rtti, n in ((0x0E, 40, 0), (0x0F, 40, 0),
                                                                             (0x10, 40, 0), (0x2E, 40, -1))]
        honest += [struct.pack('<B3i2h', 0x0B, 6, -1, 0, 0, 0),
                   bytes([0x04, 1]) + nobody + bytes([0xFF, 0]) + nobody * 3 + bytes(1),
                   bytes([0x05]) + nobody + bytes([31]) + nobody * 2 + bytes(8)]
        match.honest_orders = (a.match_honest_orders, b''.join(honest), len(honest))
    match.forge_late = a.match_forge_late
    if a.match_forge_units:
        match.forge_units = []
    if a.match_forge_place:
        # cells far apart on any map: our base can't be next to all of them
        cells, burst = [(40, 120), (120, 40), (70, 70), (110, 110), (40, 40), (90, 140)], 1
        if a.match_forge_place_at:
            at, _, b = a.match_forge_place_at.partition('/')
            cells = [tuple(int(v) for v in c.split(',')) for c in at.split(':')]
            burst = int(b) if b else 1
        match.forge_place = dict(step='wait', numbers=[int(n) for n in a.match_forge_place.split(',')],
                                 cells=cells, burst=burst)
    if a.match_forge_leave:
        out, _, at = a.match_forge_leave.partition('@')
        match.forge_leave = (int(out), float(at))
    match.vote_agree_after = a.match_agree_after
    match.late_progress = a.late_progress
    if a.match_beacon:
        match.match_beacon = []
        for spec in a.match_beacon.split(','):
            at, h, n, s, kind = (spec.split(':') + ['', '', '', ''])[:5]
            if kind not in ('', 'place', 'delete', 'text'):
                sys.exit(f'netpeer: --match-beacon: unknown kind {kind!r}')
            match.match_beacon.append((float(at), int(h) if h else None, int(n) if n else 1, 0,
                                       int(s) if s else None, kind or 'place'))
        match.match_beacon.sort(key=lambda b: b[0])
    if a.match_say:
        text, _, at = a.match_say.rpartition('@')
        match.match_say = (text.replace('_', ' '), float(at))   # the test scripts split on spaces
    if a.wait_chat_say:
        text, _, at = a.wait_chat_say.rpartition('@')
        match.chat_say = (text.replace('_', ' '), float(at))   # the test scripts split on spaces
    match.save_rejoin, match.send_back, match.save_corrupt = a.save_rejoin, a.save_send_back, a.save_corrupt
    match.save_stall = a.save_stall
    if a.match_no_ack:
        match.no_ack = tuple(float(x) for x in a.match_no_ack.split(':'))
    match.back_note = 2 if a.send_back_note else 0   # how many times the save with its note is sent
    if a.offer_endless:
        match.offer_endless = tuple(float(x) for x in a.offer_endless.split(':'))
    match.serve, match.serve_surrender = a.save_serve, a.serve_surrender_after
    match.ready_after = None if a.rejoin_no_ready else a.rejoin_ready_after
    if a.rejoin_ready_script:
        match.ready_script = [(float(t), int(v)) for t, v in (x.split(':') for x in a.rejoin_ready_script.split(','))]
    match.match_file, match.ask_after, match.ask_after_surrender = a.match_file, a.ask_after_silent, a.ask_after_surrender
    match.serve_on_ask = a.serve_on_ask
    match.note_bad_mode, match.serve_again = a.note_bad_mode, a.serve_again
    match.note_bad_house = a.note_bad_house
    match.no_ready_from, match.silent_again = a.rejoin_no_ready_from, a.match_silent_again
    match.surrender_moving = a.surrender_after_moving
    match.ask_replies = a.ask_replies.split(',')

    def on_packet(p, data, addr):
        cmd = p.get('cmd')
        if a.play and state.get('started'):
            match.on_packet(p, data, addr)
            return
        if p['code'] == 2:
            return
        if cmd == 1 and not state['asked']:
            state['asked'] = True
            state['host'] = addr
            state['host_name'] = p.get('name') or ''
            match.host_name = state['host_name']
            req =bytearray(lobby_payload(6, name))
            if a.learn:
                fields = bytes.fromhex(open(a.learn).read().strip())
                req[40 - HEADER_LEN:40 - HEADER_LEN + len(fields)] = fields
            peer.send(0, bytes(req), addr)
            print(f"sent query_join to {p.get('name')}", flush=True)
        elif cmd in (0, 4) and state.get('started') and time.time() - state['started'] >= (a.rejoin_after or 0):
            state['back'] = True   # the host's game announces itself in the lobby again: the match is over
            return
        elif state.get('started'):
            return
        elif cmd == 7 and state['joined'] is None:
            state['joined'] = time.time()
            print('rejoined' if state.get('round') else 'joined', flush=True)
            if a.freeze_after_accept and not state.get('round'):
                # A game that builds its Join screen acks cmd 7
                # (done above, in pump) and then reads and sends nothing for a while; the host's packets wait in
                # the socket and are answered after
                try:   # the host resends its options all the while: room for 40 s of them
                    peer.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
                except OSError:
                    pass
                print(f'frozen for {a.freeze_after_accept:g} s', flush=True)
                time.sleep(a.freeze_after_accept)
                print('unfrozen', flush=True)
        elif cmd == 8:
            print(f'rejected, reason {struct.unpack_from("<I", data, 67)[0]}', flush=True)   # u32 at 67 (was read from 68)
            if a.signoff_on_reject and state.get('host'):   # a real game signs off at once when removed
                peer.send(0, lobby_payload(10, name), state['host'])
                print('signed off after the reject', flush=True)
            if a.say_after_reject and state.get('host'):   # as a modified client could: post in the room anyway
                msg = bytearray(lobby_payload(12, name))
                text = (a.say_after_reject.replace('_', ' ') + '\r\n').encode('utf-16-le')
                msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
                msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
                struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
                peer.send(0, bytes(msg), state['host'])
                print('said after the reject ' + a.say_after_reject, flush=True)
            if a.ask_again_after_reject is not None:
                state['again_at'] = time.time() + a.ask_again_after_reject
        elif cmd == 12:   # chat: wide text at packet offset 68
            print('chat ' + wide_text(data).strip(), flush=True)
            if a.unaccept_on_chat and not state.get('unaccepted_at') and                         a.unaccept_on_chat.replace('_', ' ') in wide_text(data):
                state['unaccepted_at'] = time.time()
                state['checkin'] = (0, addr)   # check in at once (the loop below), now with 'A0'
        elif cmd == 22:   # the room's player slots, wide text "test,peer,@Open@,..."
            print('slots ' + wide_text(data), flush=True)
            state['others'] = [n for n in wide_text(data).split(',') if n and n != name and not n.startswith('@')]
        elif cmd == 23 and a.ready and not state.get('started') and (
                not a.ready_after or (state['joined'] and time.time() - state['joined'] >= a.ready_after)):
            # cmd 23 = tagged room texts, ASCII at packet offset 67 (gamemd 0x5E3D10). The host's game options
            # start with a digit; a joiner checks in with 'K1' (has the map: player +0x7F, 0x5E39C0) and 'A1'
            # (accepted: player +0x77, 0x5DBE20). Options that change reset the host's accept marks, so we
            # check in again whenever they differ. The host's Start Game then sends cmd 11 (below).
            text = data[67:].split(b'\0', 1)[0].decode('latin-1')
            if a.fetch_map is not None and not lacks:
                fetch_heard(text)
            if a.lacks_pack and text.startswith('BLT1,') and state.get('pack') != text:
                state['pack'] = text
                pid, pname, pfile = text[5:].split(',', 2)
                print(f"map: {pfile} is played with the pack {pid[:8]} {bytes.fromhex(pname).decode('utf-8')}, which we lack", flush=True)
                state['lacks'] = True   # said once the options are here (below)
            if a.log_options and text[:1].isdigit() and state.get('joined'):
                print(f"room: options heard at {time.time() - state['joined']:.1f} s "
                      f"({'same' if text == state.get('options') else 'changed'})", flush=True)
            if text.startswith('BLR1,') and text[5:] != state.get('random'):
                state['random'] = text[5:]
                print(f'map: the numbers of the host\'s random map {text[5:]}', flush=True)
            if text.startswith('BLO1,'):
                # a Battle Lab host's options of 400+ bytes, in pieces (RoomOptions.cpp): put them back together
                f = text.split(',', 4)
                ok = len(f) == 5 and all(x.isdigit() for x in f[1:4]) and int(f[2]) < int(f[3]) <= 6
                if not ok:
                    print(f'room: options piece bad {text[:40]!r}', flush=True)
                else:
                    oid, k, n = int(f[1]), int(f[2]), int(f[3])
                    got = state.setdefault('pieces', {})
                    if got.get('id') != (oid, n):
                        got.clear()
                        got['id'] = (oid, n)
                    got[k] = f[4]
                    if all(i in got for i in range(n)):
                        text = ''.join(got[i] for i in range(n))
                        got.clear()
                        if text != state.get('joined_text'):
                            state['joined_text'] = text
                            print(f'room: options joined {len(text)} bytes from {n} pieces', flush=True)
            if lacks:   # long options are whole again here
                lacks.heard(text)
            if text[:1].isdigit():   # the options' game mode (field 11), said when it changes
                fields = text.split(',', 11)
                if len(fields) > 10 and fields[10] != state.get('mode'):
                    state['mode'] = fields[10]
                    print(f'room: options mode {fields[10]}', flush=True)
            if text[:1].isdigit() and text != state.get('options'):
                # A real joiner that is ready takes it back ("A0") when a row changes: a player's side, start or
                # team (not the colour), or anything of an AI row (gamemd 0x5E3D10 -> 0x5E3AB0). We stay ready
                # and only say so.
                old = option_rows(state.get('options', ''))
                if old and option_rows(text) != old:
                    print('room: a real joiner would not be ready any more (a row changed)', flush=True)
                state['options'] = text
                if random_map_lacks(text, state.get('random')):
                    print("map: the host's random map can't be made here, its numbers never came", flush=True)
                tags = checkin_tags()
                for tag in tags:
                    msg = bytearray(lobby_payload(23, name))
                    msg[67 - HEADER_LEN:67 - HEADER_LEN + len(tag)] = tag.encode()
                    peer.send(0, bytes(msg), addr)
                print(('rechecked' if state.get('round') else 'checked') + f" in ({' '.join(tags)})", flush=True)
                state['checkin'] = (time.time(), addr)
                if state.pop('lacks', False):
                    # LACKS, as a real joiner: it knows its map is missing only from the options, which follow BLT1. A
                    # host takes no LACKS before it has sent them (mapxfer.c on_lacks), so an answer to BLT1 itself
                    # was dropped whenever it was quicker than the host's next packet (13p, 2026-12-22)
                    peer._out(mx_build(7, b''), state['host'])
                    print('said we lack the pack', flush=True)
            elif text[:1].isdigit() and not state.get('checkin') and time.time() - state.get('checked_at', 0) > 2:
                # the host repeats its options every ~2 s: check in again each time, quietly. A check-in that
                # reaches the host right after the join can be lost on its side ("peer does not have the map",
                # seen in 2 of 7 runs of 20-network-nullpeer even with the re-check below)
                state['checkin'] = (0, addr)
            elif not text[:1].isdigit():
                print(f'room text {text[:60]!r}', flush=True)
        elif cmd == 11 and a.ready and not state.get('started'):
            # Westwood NET_GO: the host pressed Start Game (it then broadcasts cmd 15 while the map loads)
            state['started'] = time.time()
            if a.play:
                match.start(data, addr)
                return
            print('match starting: going silent', flush=True)

    end = time.time() + secs
    while running(end):
        if state.get('started') and a.rejoin_after is not None:
            if state.get('back'):   # second round: a fresh join into the host's re-made room
                peer.mute = False
                state.clear()
                state.update(asked=False, host=None, joined=None, round=1)
                print('host back in the lobby: rejoining', flush=True)
                continue
            peer.mute = True   # silent, but still listening for the host's lobby announce
            peer.pump(min(end, time.time() + 1.0), on_packet)
            continue
        if state.get('started') and a.play:   # a null player: keep the match going
            match.tick()
            peer.pump(min(end, time.time() + 0.02), on_packet)
            continue
        if state.get('started'):   # the match is loading: say nothing more, ack nothing (a vanished player)
            while running(end):
                time.sleep(max(0.0, min(0.5, end - time.time())))
            return
        if state.get('checkin') and time.time() - state['checkin'][0] > 1.5:
            # check in once more (1.5 s after the first, then on the host's repeated options, below)
            tags = checkin_tags()
            if tags[-1] not in ('K1', state.get('last_tag')) and a.unaccept_on_chat:   # K1 = not ready yet
                print('unaccepted (A0)' if tags[-1] == 'A0' else 'reaccepted (A1)'
                      if state.get('last_tag') == 'A0' else 'accepted (A1)', flush=True)
                state['accept_said'] = True
            state['last_tag'] = tags[-1]
            if tags[-1] == 'A1' and not state.get('accept_said') and a.accept_after:
                state['accept_said'] = True
                print('accepted (A1)', flush=True)
            for tag in tags:
                msg = bytearray(lobby_payload(23, name))
                msg[67 - HEADER_LEN:67 - HEADER_LEN + len(tag)] = tag.encode()
                peer.send(0, bytes(msg), state['checkin'][1])
            state['checkin'] = None
            state['checked_at'] = time.time()
        if state.get('again_at') and time.time() >= state['again_at']:   # --ask-again-after-reject
            state.update(asked=False, joined=None, again_at=None, others=[])
            print('asking to join again', flush=True)
        if a.ask_again_after_deny is not None and getattr(peer, 'refused', False) and not state.get('deny_round'):
            peer.refused = False   # turned away once: poll the room meanwhile, then ask again
            state.update(deny_round=1, deny_again_at=time.time() + a.ask_again_after_deny, poll_at=0)
            print('turned away: asking again later', flush=True)
        if state.get('deny_again_at'):
            if time.time() >= state['deny_again_at']:
                state.update(asked=False, joined=None, deny_again_at=None, others=[])
                print('asking to join again after the refusal', flush=True)
            elif time.time() - state['poll_at'] >= 2:
                state['poll_at'] = time.time()
                peer.send(1, lobby_payload(0, name))
        if a.ask_again_after_reject is not None and getattr(peer, 'refused', False) and not state['joined']:
            time.sleep(1.0)   # turned away at the door while asking again: nothing more can happen
            print('refused by the host: done', flush=True)
            break
        if not state['asked']:
            peer.send(1, lobby_payload(0, name))
        # --pick SECS:TEXT: a joiner's own Side / Colour / Start / Team change, as the
        # game's Join screen sends it (cmd 0x18, "R<country>,<colour>,<start>,<team>" at packet offset 67;
        # gamemd 0x5E21CD / 0x5E3850). Country -3 = Observer, -2 = Random.
        for k, pick in enumerate(a.pick or []):
            secs_s, _, text = pick.partition(':')
            if state['joined'] and k not in state.setdefault('picked', set()) and time.time() - state['joined'] >= float(secs_s):
                state['picked'].add(k)
                msg = bytearray(lobby_payload(0x18, name))
                msg[67 - HEADER_LEN:67 - HEADER_LEN + len(text)] = text.encode('latin-1')
                peer.send(0, bytes(msg), state['host'])
                print(f'picked {text}', flush=True)
        for k, pick in enumerate(a.pick_as or []):
            secs_s, other, text = pick.split(':', 2)
            if state['joined'] and k not in state.setdefault('picked_as', set()) and time.time() - state['joined'] >= float(secs_s):
                state['picked_as'].add(k)
                msg = bytearray(lobby_payload(0x18, other))
                msg[67 - HEADER_LEN:67 - HEADER_LEN + len(text)] = text.encode('latin-1')
                peer.send(0, bytes(msg), state['host'])
                print(f'picked as {other} {text}', flush=True)
        # --zt-poke SECS:PORT: SECS after joining, one datagram to every member
        # with IPX destination socket PORT, as a modified client could send it. The receiving game may hand it
        # only to a socket it bound itself, never to another program's UDP port on its PC.
        if a.zt_poke and state['joined'] and not state.get('poked'):
            secs_s, _, port_s = a.zt_poke.partition(':')
            if time.time() - state['joined'] >= float(secs_s):
                state['poked'] = True
                peer._out(b'BLTEST-POKE'.ljust(40, b'\0'), ('zt:ffffffff', int(port_s)))
                print(f'poked port {port_s}', flush=True)
        # A game in a room asks about the other players about once a second (cmd 2, query player: the name
        # in it is the player asked about, not the sender).
        if state['joined']:
            for other in state.get('others', []):
                peer.send(1, lobby_payload(2, other))
        # --chat-at: room chat lines on a clock from the join (the website's lobby loop, test 9i).
        if state['joined'] and a.chat_at:
            due = state.setdefault('chat_due', sorted((float(x.rpartition('@')[2]), x.rpartition('@')[0].replace('_', ' ')) for x in a.chat_at))
            while due and time.time() - state['joined'] >= due[0][0]:
                line = due.pop(0)[1]
                msg = bytearray(lobby_payload(12, name))
                text = (line + '\r\n').encode('utf-16-le')
                msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
                msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
                struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
                peer.send(0, bytes(msg), state['host'])
                print(f'said {line}', flush=True)
        if state['joined'] and a.say and not state.get('said'):
            state['said'] = True
            msg = bytearray(lobby_payload(12, name))
            text = (a.say + '\r\n').encode('utf-16-le')
            msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
            msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
            # the room id of the host's name (a joining game checks it)
            struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
            peer.send(0, bytes(msg), state['host'])
            print(f'said {a.say}', flush=True)
            for who, line in ((name, '\u2060spoofmark'), ('Battle Lab', 'spoofname')) if a.spoof_chat else ():
                msg = bytearray(lobby_payload(12, who))
                text = (line + '\r\n').encode('utf-16-le')
                msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
                msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
                struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
                peer.send(0, bytes(msg), state['host'])
            if a.spoof_chat:
                print('said the spoofed lines', flush=True)
            for line in a.say_more or ():   # _ = space
                line = line.replace('_', ' ')
                time.sleep(0.7)   # the game takes 3 chat lines per 2 s from one sender
                msg = bytearray(lobby_payload(12, name))
                text = (line + '\r\n').encode('utf-16-le')
                msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
                msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
                struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
                peer.send(0, bytes(msg), state['host'])
                print(f'said {line}', flush=True)
            if a.say_flood:   # One burst, no pause
                time.sleep(2.1)   # the lines above don't count against it
                for _ in range(a.say_flood):
                    msg = bytearray(lobby_payload(12, name))
                    text = (' '.join('q' * 55) + '\r\n').encode('utf-16-le')
                    msg[68 - HEADER_LEN:68 - HEADER_LEN + len(text)] = text
                    msg[292 - HEADER_LEN:294 - HEADER_LEN] = b'\xf0\xf0'
                    struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
                    peer.send(0, bytes(msg), state['host'])
                print(f'said {a.say_flood} flood lines', flush=True)
            if a.say_raw:
                msg = bytearray(lobby_payload(12, name))
                n = len(msg)
                msg[68 - HEADER_LEN:292 - HEADER_LEN] = ('A' * 112).encode('utf-16-le')
                msg[292 - HEADER_LEN:296 - HEADER_LEN] = b'\xf0\xf0\xf0\xf0'
                msg[296 - HEADER_LEN:] = b'\x41' * (n - (296 - HEADER_LEN))
                struct.pack_into('<I', msg, 296 - HEADER_LEN, room_id(state.get('host_name') or 'test'))
                assert len(msg) == n
                peer.send(0, bytes(msg), state['host'])
                print('said the unterminated line', flush=True)
        if (state['joined'] and a.leave_after is not None and (a.rejoin_after is None or state.get('round'))
                and time.time() - state['joined'] >= a.leave_after):
            peer.send(0, lobby_payload(10, name), state['host'])   # sign off (Westwood NET_SIGN_OFF)
            print('left (sign off)', flush=True)
            peer.pump(time.time() + 1.0, on_packet)
            return
        if state['joined'] and a.vanish_after is not None and time.time() - state['joined'] >= a.vanish_after:
            # The joiner's PC is gone (crash, pulled cable): no sign off,
            # and online no ZeroTier frames either, unlike --silent-after (its bridge keeps the PC heard)
            print('vanished (no sign off, no goodbye)', flush=True)
            for b in BRIDGES:
                b.kill()
            BRIDGES.clear()
            print('netpeer done', flush=True)
            os._exit(0)
        if state['joined'] and a.silent_after is not None and time.time() - state['joined'] >= a.silent_after:
            print('going silent (no acks, no replies)', flush=True)
            # still read, never answer: a Battle Lab host that drops us for silence says so with a 6-byte
            # YQDROP
            told = False
            asked = 0.0
            while running(end):
                # --silent-lobby: a game that left the room and sits on the lobby screen keeps asking for games
                # (cmd 0); the host must not take that for a room member
                if a.silent_lobby and time.time() - asked >= 1.0:
                    asked = time.time()
                    peer.send(0, lobby_payload(0, name), state['host'])
                try:
                    data, _ = peer.sock.recvfrom(2048)
                except (socket.timeout, OSError):
                    continue
                if data == b'YQDROP' and not told:
                    told = True
                    print('host dropped us (YQDROP)', flush=True)
            return
        if lacks and lacks.todo:
            until = time.time() + 1.0
            while lacks.todo and time.time() < min(end, until):
                lacks.tick()
                peer.pump(min(end, time.time() + 0.05), on_packet)
            continue
        if a.fetch_map is not None and not lacks and not fetch.get('over'):
            fetch_tick()
            until = time.time() + 1.0   # the lobby's own queries above stay at one a second
            while not fetch.get('over') and time.time() < min(end, until):
                peer.pump(min(end, time.time() + 0.1), on_packet)
                fetch_tick()
            continue
        peer.pump(min(end, time.time() + 1.0), on_packet)


def run_remove(a, peer):
    # remove [NAME] [SECONDS]: as a modified client in the same room could,
    # send the game a room removal (cmd 8, reason 4: what only the room's host sends) once a second. Run it with
    # --bind 127.0.0.2 so it comes from an address that is not the room's host; the game must stay in the room.
    name = a.args[0] if a.args else 'netpeer'
    secs = float(a.args[1]) if len(a.args) > 1 else 3
    end = time.time() + secs
    while time.time() < end:
        kick = bytearray(lobby_payload(8, name))
        struct.pack_into('<I', kick, 67 - HEADER_LEN, 4)
        peer.send(0, bytes(kick))
        print('sent removal', flush=True)
        peer.pump(min(end, time.time() + 1.0))
    print('netpeer done', flush=True)


def run_signoff(a, peer):
    # signoff NAME [SECONDS]: as a modified client in the same room could, send the game a sign-off (cmd 10) in
    # another player's name (the host's, say) once a second. Run it with --bind 127.0.0.2: a joining game must
    # only take such a packet from its room's host, or for the sender's own name, and stay in the room.
    name = a.args[0] if a.args else 'netpeer'
    secs = float(a.args[1]) if len(a.args) > 1 else 3
    end = time.time() + secs
    while time.time() < end:
        peer.send(0, lobby_payload(10, name))
        print('sent sign-off as ' + name, flush=True)
        peer.pump(min(end, time.time() + 1.0))
    print('netpeer done', flush=True)


def run_modetext(a, peer):
    # modetext NUMBER FILE [SECONDS]: as a modified client in the same room could, send the game the host's
    # game-mode room text (cmd 23 "BLM1,<NUMBER>,<SHA-256 of FILE>,<its name, hex>", CustomModes.cpp) once a second,
    # naming another pack for the host's mode number. Run it with --bind 127.0.0.2: a joining game takes that text
    # only from its room's host (yrqolnet.c room_mode_text_spoof), so the mode stays as the host said.
    import hashlib
    num = int(a.args[0])
    data = open(a.args[1], 'rb').read()
    secs = float(a.args[2]) if len(a.args) > 2 else 3
    pname, section = b'', b''
    for line in data.splitlines():
        line = line.strip()
        if line.startswith(b'['):
            section = line.strip(b'[]').lower()
        elif section == b'mode' and line.lower().startswith(b'name='):
            pname = line[5:].strip()
    body = lobby_payload(23, 'spoofer')
    at = 67 - HEADER_LEN
    text = f'BLM1,{num},{hashlib.sha256(data).hexdigest()},{pname.hex()}'.encode('latin-1')
    pkt = body[:at] + text + b'\0' * (len(body) - at - len(text))
    end = time.time() + secs
    while time.time() < end:
        peer.send(0, pkt)
        print(f'sent mode text {num}', flush=True)
        peer.pump(min(end, time.time() + 1.0))
    print('netpeer done', flush=True)


def run_query(a, peer):
    # query [NAME] [SECONDS]: ask for games every second, like the lobby does (the host answers with cmd 1)
    name = a.args[0] if a.args else 'netpeer'
    secs = float(a.args[1]) if len(a.args) > 1 else 10
    end = time.time() + secs
    while time.time() < end:
        peer.send(1, lobby_payload(0, name))
        peer.pump(min(end, time.time() + 1.0))


def run_announce(a, peer):
    # announce [NAME] [SECONDS]: be in the lobby, a chat announce every second
    name = a.args[0] if a.args else 'netpeer'
    secs = float(a.args[1]) if len(a.args) > 1 else 10
    chat_id = random.randint(1, 0x7FFFFFFF)
    end = time.time() + secs
    went = False
    while time.time() < end:
        peer.send(1, lobby_payload(4, name, chat_id))
        if a.go and not went:   # a stray go: we never had the game in a room of ours
            peer.send(1, lobby_payload(11, name))
            went = True
            print('go sent', flush=True)
        peer.pump(min(end, time.time() + 1.0))


# What each mode does; makemap only writes a file and needs no connection.
MODES = {'listen': run_listen, 'host': run_host, 'join': run_join, 'remove': run_remove, 'signoff': run_signoff,
          'modetext': run_modetext, 'query': run_query, 'announce': run_announce}


def main():
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')   # room texts are wide strings
    a = read_args()
    globals()['STOP_FILE'] = a.stop_file or ''
    if a.mode == 'makemap':
        make_map(a)
        return
    MODES[a.mode](a, open_peer(a))


if __name__ == '__main__':
    try:
        main()
    finally:
        for b in BRIDGES:   # the next netpeer reuses this identity and port: let the bridge go first
            try:
                b.stdin.close()
                b.wait(10)
            except Exception:
                b.kill()
        print('netpeer done', flush=True)   # tests wait for it before the next netpeer takes the ports
