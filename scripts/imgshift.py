"""imgshift.py BEFORE.png AFTER.png [--centroid] - how far the camera moved between two yrbot screenshots of the
battlefield. Prints dx, dy in game pixels (+dx = scene moved right = camera moved left).

Default: tracks the patch at the centre of the battlefield in BEFORE (H centres the Construction Yard there) and
finds it in AFTER (coarse search at 1/8 scale, then refined at full scale). --centroid: the old method, the centre of
the bright (revealed) pixels; it is fooled when part of the revealed area leaves the screen. Stdlib only."""
import struct, sys, zlib

def load(p):
    d = open(p, 'rb').read(); pos = 8; idat = b''
    while pos < len(d):
        n, t = struct.unpack('>I4s', d[pos:pos + 8]); b = d[pos + 8:pos + 8 + n]; pos += 12 + n
        if t == b'IHDR': W, H = struct.unpack('>II', b[:8])
        elif t == b'IDAT': idat += b
    raw = zlib.decompress(idat); s = W * 3 + 1
    rows = []
    for y in range(H):
        r = raw[y * s + 1:(y + 1) * s]            # yrbot writes filter type 0 rows
        rows.append(bytes((r[x] + r[x + 1] + r[x + 2]) // 3 for x in range(0, W * 3, 3)))
    return W, H, rows

def centroid(img, x1=0, x2=1750, y1=60, y2=1040, thr=110):
    W, H, rows = img; sx = sy = n = 0
    for y in range(y1, y2, 2):                 # sidebar, top messages and bottom bar excluded
        r = rows[y]
        for x in range(x1, x2, 2):
            if r[x] > thr: sx += x; sy += y; n += 1
    return sx / n, sy / n, n

def sad(a, b, ax, ay, bx, by, w, h, step):
    t = 0
    for y in range(0, h, step):
        ra = a[ay + y]; rb = b[by + y]
        for x in range(0, w, step):
            t += abs(ra[ax + x] - rb[bx + x])
    return t

def track(A, B, cx=875, cy=480, w=240, h=160, x1=0, x2=1750, y1=60, y2=1040):
    a, b = A[2], B[2]; ax, ay = cx - w // 2, cy - h // 2
    best = None
    for dy in range(-48, 49, 8):                # coarse: every 8th pixel, 8 px steps
        for dx in range(-1400, 401, 8):
            bx, by = ax + dx, ay + dy
            if bx < x1 or by < y1 or bx + w > x2 or by + h > y2: continue
            v = sad(a, b, ax, ay, bx, by, w, h, 8)
            if best is None or v < best[0]: best = (v, dx, dy)
    _, cdx, cdy = best; best = None
    for dy in range(cdy - 8, cdy + 9):          # fine: every 2nd pixel, 1 px steps
        for dx in range(cdx - 8, cdx + 9):
            bx, by = ax + dx, ay + dy
            if bx < x1 or by < y1 or bx + w > x2 or by + h > y2: continue
            v = sad(a, b, ax, ay, bx, by, w, h, 2)
            if best is None or v < best[0]: best = (v, dx, dy)
    return best[1], best[2], best[0] / ((w // 2) * (h // 2))

A, B = load(sys.argv[1]), load(sys.argv[2])
if '--centroid' in sys.argv:
    ax, ay, an = centroid(A); bx, by, bn = centroid(B)
    print(f'dx={bx - ax:+.0f} dy={by - ay:+.0f}  (bright px {an} -> {bn}; differ a lot = part of the base left the screen)')
else:
    dx, dy, err = track(A, B)
    print(f'dx={dx:+d} dy={dy:+d}  (tracked the battlefield centre patch; mean abs diff {err:.1f}, low = good match)')
