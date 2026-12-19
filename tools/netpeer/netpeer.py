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
def main():
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')   # room texts are wide strings
    ap = argparse.ArgumentParser()
    ap.add_argument('mode', choices=['announce', 'listen', 'query', 'host', 'join', 'remove', 'signoff'])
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
    ap.add_argument('--options-long', action='store_true',
                    help='host --room: 6 more players with 19-character names in the options (about 520 bytes, more '
                         'than the packet\'s 400-byte field), sent in pieces "BLO1,<id>,<piece>,<pieces>,<bytes>" as a '
                         'Battle Lab host sends long options (RoomOptions.cpp)')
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
    a = ap.parse_args()
    globals()['STOP_FILE'] = a.stop_file or ''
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

    if a.mode == 'listen':
        secs = float(a.args[0]) if a.args else 10
        end = time.time() + secs
        while running(end):
            peer.pump(min(end, time.time() + 0.5))
        return
    if a.mode == 'host':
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

        def room_packet(cmd: str) -> bytes:
            """A captured room packet (host 'test', joiner 'peer') with our name and the joiner's swapped in."""
            body = swap_names(templates[cmd][HEADER_LEN:], {'test': name, 'peer': room['name'] or 'peer'})
            if cmd == '23' and a.fake_map is not None:
                # Point the options at a map the joiner does not have. Same-length edits keep the packet's size and
                # the comma layout: the template map is NearOreF.MAP (12 chars) + hash C2h6TheqfHMLTJaV8cg+x/hXq9Q=
                # (28 chars). The joiner's local map check (gamemd 0x6951F0, name + digest) then fails.
                name12 = (a.fake_map + ' ' * 12)[:12].replace(' ', '_').encode('latin-1')
                body = body.replace(b'NearOreF.MAP', name12, 1)
                body = body.replace(b'C2h6TheqfHMLTJaV8cg+x/hXq9Q=', b'BLnomapBLnomapBLnomapBLnom0=', 1)
            return body

        def send_options(to):
            if a.options_after and time.time() - room['at'] < a.options_after:
                return
            if a.options_after and not room.get('after_said'):
                room['after_said'] = True
                print('room: first options sent', flush=True)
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
                    if cmd != '23' or not a.options_after:
                        peer.send(0, room_packet(cmd), addr)
                print(f"room: {room['name']} joined", flush=True)
                return
            if a.room and p.get('cmd') == 10 and addr == room['joiner']:
                print(f"room: {room['name']} left", flush=True)
                room.update(joiner=None, at=None)
                return
            if a.room and p.get('cmd') == 23 and addr == room['joiner']:
                # the joiner's answer to our options: 'K1' has the map, 'K0' / 'K2' not (gamemd 0x5E55E4 / 0x5E567E),
                # 'A1' / 'A0' ready or not. Before the room-id fix above none came
                text = data[67:].split(b'\0', 1)[0].decode('latin-1')
                print(f"room: {room['name']} sent {text[:40]!r}", flush=True)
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
                send_options(room['joiner'])   # the game's host repeats its options every ~2 s
                since = time.time() - room['at']
                if a.start_after is not None and since >= a.start_after and not room.get('started'):
                    send_go()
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
        return
    if a.mode == 'join':
        # join [NAME] [SECONDS]: find the player's game (query game -> answer game) and ask to join it (cmd 6,
        # Westwood NET_QUERY_JOIN); then keep answering whatever the host sends (acks) and print it.
        name = a.args[0] if a.args else 'netpeer'
        secs = float(a.args[1]) if len(a.args) > 1 else 10
        state = {'asked': False, 'host': None, 'joined': None}

        def checkin_tags():
            # --accept-after: 'K1' (has the map) at once, 'A1' (ready) only this many seconds after joining, so the
            # host's Start Game meets a player who has the map but isn't ready
            if a.accept_after and not (state['joined'] and time.time() - state['joined'] >= a.accept_after):
                return ('K1',)
            # --unaccept-on-chat / --reaccept-after: 'A0' (not ready, the game's own un-accept) from the chat line
            # on, so the host's Start countdown meets a player who takes Ready back
            ua = state.get('unaccepted_at')
            if ua and not (a.reaccept_after is not None and time.time() - ua >= a.reaccept_after):
                return ('K1', 'A0')
            return ('K1', 'A1')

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
                if text[:1].isdigit() and text != state.get('options'):
                    # A real joiner that is ready takes it back ("A0") when a row changes: a player's side, start or
                    # team (not the colour), or anything of an AI row (gamemd 0x5E3D10 -> 0x5E3AB0). We stay ready
                    # and only say so.
                    old = option_rows(state.get('options', ''))
                    if old and option_rows(text) != old:
                        print('room: a real joiner would not be ready any more (a row changed)', flush=True)
                    state['options'] = text
                    tags = checkin_tags()
                    for tag in tags:
                        msg = bytearray(lobby_payload(23, name))
                        msg[67 - HEADER_LEN:67 - HEADER_LEN + len(tag)] = tag.encode()
                        peer.send(0, bytes(msg), addr)
                    print(('rechecked' if state.get('round') else 'checked') + f" in ({' '.join(tags)})", flush=True)
                    state['checkin'] = (time.time(), addr)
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
            peer.pump(min(end, time.time() + 1.0), on_packet)
        return
    if a.mode == 'remove':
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
        return
    if a.mode == 'signoff':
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
        return
    if a.mode == 'query':
        # query [NAME] [SECONDS]: ask for games every second, like the lobby does (the host answers with cmd 1)
        name = a.args[0] if a.args else 'netpeer'
        secs = float(a.args[1]) if len(a.args) > 1 else 10
        end = time.time() + secs
        while time.time() < end:
            peer.send(1, lobby_payload(0, name))
            peer.pump(min(end, time.time() + 1.0))
        return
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
