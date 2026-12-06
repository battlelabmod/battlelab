"""List Syringe hooks (.syhks00 records) of every DLL in a folder near given addresses.
usage: python scripts/syhooks.py GAME_DIR ADDR[:LEN] ...   (hex addresses; LEN default 8)"""
import struct, sys, glob, os

def hooks(path):
    d = open(path, "rb").read()
    if d[:2] != b"MZ": return []
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, pe + 6)[0]
    opt = struct.unpack_from("<H", d, pe + 20)[0]
    base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
    secs = [struct.unpack_from("<8sIIII", d, pe + 24 + opt + i * 40) for i in range(n)]
    def at(va):
        rva = va - base
        for _, vs, sva, rs, ro in secs:
            if sva <= rva < sva + max(vs, rs): return ro + rva - sva
    out = []
    for nm, vs, sva, rs, ro in secs:
        if nm.rstrip(b"\0") != b".syhks00": continue
        for o in range(ro, ro + min(vs, rs) - 15, 16):
            a, sz, np, _ = struct.unpack_from("<IIII", d, o)
            if not a: continue
            no = at(np); name = d[no:d.index(b"\0", no)].decode("latin1") if no else "?"
            out.append((a, sz, name))
    return out

game = sys.argv[1]
qs = []
for q in sys.argv[2:]:
    a, _, l = q.partition(":"); qs.append((int(a, 16), int(l or "8", 16)))
for p in sorted(glob.glob(os.path.join(game, "*.dll"))):
    for a, sz, name in hooks(p):
        for qa, ql in qs:
            if a < qa + ql and qa < a + max(sz, 5):
                print(f"{os.path.basename(p)}: {a:#x} size {sz} {name}  (overlaps {qa:#x})")
