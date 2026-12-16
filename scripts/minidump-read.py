"""Read a Windows minidump of gamemd.exe without a debugger.

    python -I scripts/minidump-read.py <file.dmp> [...]      (set V=1 to list every module)

Prints the exception (code, address as module+offset with the nearest export,
the address written or read), the x86 registers, return-address candidates on
the crashing thread's stack, and each thread with where it stands plus the
module addresses on its stack. Exports are read from the DLLs on disk (ntdll
from SysWOW64), so names are only the nearest export, not real symbols.
Where the dumps are: %LOCALAPPDATA%/CrashDumps (Windows Error Reporting).
"""
import struct, sys, os

def u32(b, o): return struct.unpack_from('<I', b, o)[0]
def u64(b, o): return struct.unpack_from('<Q', b, o)[0]

def pe_exports(path):
    try:
        d = open(path, 'rb').read()
    except OSError:
        return []
    pe = u32(d, 0x3c)
    magic = struct.unpack_from('<H', d, pe + 24)[0]
    ddir = pe + 24 + (96 if magic == 0x10b else 112)
    erva, esz = u32(d, ddir), u32(d, ddir + 4)
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    soh = struct.unpack_from('<H', d, pe + 20)[0]
    secs = []
    so = pe + 24 + soh
    for i in range(nsec):
        va, vs, raw = u32(d, so + 12), u32(d, so + 8), u32(d, so + 20)
        secs.append((va, max(vs, u32(d, so + 16)), raw))
        so += 40
    def off(rva):
        for va, vs, raw in secs:
            if va <= rva < va + vs:
                return rva - va + raw
        return None
    if not erva:
        return []
    e = off(erva)
    nfun, nnames = u32(d, e + 20), u32(d, e + 24)
    af, an, ao = off(u32(d, e + 28)), off(u32(d, e + 32)), off(u32(d, e + 36))
    out = []
    for i in range(nnames):
        no = off(u32(d, an + 4 * i))
        name = d[no:d.index(b'\0', no)].decode('latin1')
        ordi = struct.unpack_from('<H', d, ao + 2 * i)[0]
        out.append((u32(d, af + 4 * ordi), name))
    out.sort()
    return out

def main(path, verbose=True):
    b = open(path, 'rb').read()
    assert b[:4] == b'MDMP'
    n, drva = u32(b, 8), u32(b, 12)
    streams = {}
    for i in range(n):
        t, sz, rva = struct.unpack_from('<III', b, drva + 12 * i)
        streams.setdefault(t, (sz, rva))
    mods = []
    if 4 in streams:
        _, rva = streams[4]
        cnt = u32(b, rva)
        for i in range(cnt):
            m = rva + 4 + 108 * i
            base, size, ts, nrva = u64(b, m), u32(b, m + 8), u32(b, m + 16), u32(b, m + 20)
            ln = u32(b, nrva)
            name = b[nrva + 4:nrva + 4 + ln].decode('utf-16le')
            mods.append((base, size, name, ts))
    # memory
    mem = []
    if 5 in streams:
        _, rva = streams[5]
        cnt = u32(b, rva)
        for i in range(cnt):
            s, sz, r = struct.unpack_from('<QII', b, rva + 4 + 16 * i)
            mem.append((s, sz, r))
    if 9 in streams:
        _, rva = streams[9]
        cnt, base = u64(b, rva), u64(b, rva + 8)
        for i in range(cnt):
            s, sz = struct.unpack_from('<QQ', b, rva + 16 + 16 * i)
            mem.append((s, sz, base)); base += sz
    def rd(addr, n):
        for s, sz, r in mem:
            if s <= addr and addr + n <= s + sz:
                return b[r + addr - s:r + addr - s + n]
        return None
    expcache = {}
    def sym(a):
        for base, size, name, ts in mods:
            if base <= a < base + size:
                rva = a - base
                short = os.path.basename(name)
                if name not in expcache:
                    p = name
                    if short.lower() == 'ntdll.dll' and 'system32' in name.lower():
                        p = name.lower().replace('system32', 'syswow64')
                    expcache[name] = pe_exports(p)
                best = None
                for erva, en in expcache[name]:
                    if erva <= rva: best = (erva, en)
                    else: break
                s = '%s+0x%x' % (short, rva)
                if best and rva - best[0] < 0x4000:
                    s += ' (%s+0x%x)' % (best[1], rva - best[0])
                return s
        return None
    print('streams', sorted(streams))
    if verbose:
        for base, size, name, ts in mods:
            print('  mod %08x %08x %s' % (base, size, name))
    if 6 in streams:
        _, rva = streams[6]
        tid = u32(b, rva)
        code, flags = u32(b, rva + 8), u32(b, rva + 12)
        addr = u64(b, rva + 24)
        np_ = u32(b, rva + 32)
        params = [u64(b, rva + 40 + 8 * i) for i in range(np_)]
        csz, crva = u32(b, rva + 160), u32(b, rva + 164)
        print('exception tid=%d code=%08x addr=%x %s params=%s ctxsize=%d' % (tid, code, addr, sym(addr), [hex(p) for p in params], csz))
        if csz == 0x2cc:  # x86 CONTEXT
            c = crva
            regs = dict(zip('edi esi ebx edx ecx eax ebp eip cs efl esp'.split(), struct.unpack_from('<11I', b, c + 0x9c)))
            print('  ' + ' '.join('%s=%08x' % kv for kv in regs.items()))
            stk = rd(regs['esp'], 0x800) or b''
            print('  stack candidates:')
            k = 0
            for i in range(0, len(stk) - 3, 4):
                v = u32(stk, i)
                s = sym(v)
                if s:
                    print('    esp+%03x %08x %s' % (i, v, s)); k += 1
                    if k > 40: break
        else:
            print('  context size not x86: %d' % csz)
    if 3 in streams:
        _, rva = streams[3]
        cnt = u32(b, rva)
        print('threads', cnt)
        for i in range(cnt):
            t = rva + 4 + 48 * i
            tid = u32(b, t)
            csz, crva = u32(b, t + 40), u32(b, t + 44)
            if csz == 0x2cc:
                eip, esp = u32(b, crva + 0xb8), u32(b, crva + 0xc4)
                print('  tid %d eip=%08x %s' % (tid, eip, sym(eip)))
                stk = rd(esp, 0x1000) or b''
                k = 0
                for j in range(0, len(stk) - 3, 4):
                    v = u32(stk, j); sm = sym(v)
                    if sm and not sm.startswith('gamemd'):
                        print('      +%03x %s' % (j, sm)); k += 1
                        if k > 12: break
            else:
                print('  tid %d ctx %d' % (tid, csz))

if __name__ == '__main__':
    for p in sys.argv[1:]:
        print('=====', os.path.basename(p))
        main(p, verbose=os.environ.get('V') == '1')
