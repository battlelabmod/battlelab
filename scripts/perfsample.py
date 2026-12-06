"""perfsample.py: where does the game's busiest thread spend its time? (board research-late-game-perf)

  python -I scripts/perfsample.py [--seconds 30] [--interval-ms 4] [--yrpp DIR] [--out FILE] [--top 40]

A sampling profiler for the running gamemd.exe (32-bit), built on threaddump.py. It picks the thread that used the
most CPU over one second (the game loop), then every --interval-ms suspends it for an instant, reads EIP and the
stack, and resumes it. Nothing in the process is changed. Afterwards it prints:
  - the share of samples per phase of the main loop (logic update / screen render / the SyncDelay wait / other),
    told from the main loop's own return addresses on the stack;
  - "self" time: the function EIP was in (functions = every call target found in the exe's code);
  - "inclusive" time: every game function with a return address on the stack (a heuristic scan, so a stale address
    from an earlier call can show up; read it next to the self list).
gamemd.exe has no symbols: names come from the YRpp headers' address macros (--yrpp, default src/phobos/YRpp) as
Header::Function; anything else is a bare address. DLL addresses are named module!export+offset.
"""
import bisect
import collections
import ctypes
import ctypes.wintypes as wt
import os
import re
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import threaddump as td   # noqa: E402

k32 = td.k32

# Return addresses inside MainLoop 0x55D360 (see src/QoL/PerfDiag.cpp) and the SyncDelay function.
RET_LOGIC, RET_RENDER = 0x55DCA3, 0x55D8F7
SYNC_LO, SYNC_HI = 0x55E160, 0x55E420


def thread_cpu(th):
    c, e, kt, ut = wt.FILETIME(), wt.FILETIME(), wt.FILETIME(), wt.FILETIME()
    if not k32.GetThreadTimes(th, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut)):
        return 0.0
    f = lambda t: ((t.dwHighDateTime << 32) | t.dwLowDateTime) / 1e7
    return f(kt) + f(ut)


def thread_ids(pid):
    snap = k32.CreateToolhelp32Snapshot(td.TH32CS_SNAPTHREAD, 0)
    te = td.THREADENTRY32()
    te.dwSize = ctypes.sizeof(te)
    tids = []
    ok = k32.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            tids.append(te.th32ThreadID)
        ok = k32.Thread32Next(snap, ctypes.byref(te))
    k32.CloseHandle(snap)
    return tids


def exe_code(h, base):
    """(start address, bytes) of the exe's first code section, read from the running process."""
    hdr = td.read(h, base, 0x1000)
    pe = struct.unpack_from('<I', hdr, 0x3C)[0]
    nsec = struct.unpack_from('<H', hdr, pe + 6)[0]
    optsz = struct.unpack_from('<H', hdr, pe + 20)[0]
    sec = pe + 24 + optsz
    for i in range(nsec):
        vsize, vaddr = struct.unpack_from('<II', hdr, sec + 40 * i + 8)
        chars = struct.unpack_from('<I', hdr, sec + 40 * i + 36)[0]
        if chars & 0x20:   # code
            data = b''.join(td.read(h, base + vaddr + off, min(0x10000, vsize - off)).ljust(min(0x10000, vsize - off), b'\0')
                            for off in range(0, vsize, 0x10000))
            return base + vaddr, data
    return base, b''


def call_targets(start, code):
    """Every E8 rel32 target that lands inside the code: a good list of function starts."""
    end = start + len(code)
    found = set()
    i = code.find(b'\xE8')
    while i != -1 and i + 5 <= len(code):
        t = (start + i + 5 + struct.unpack_from('<i', code, i + 1)[0]) & 0xFFFFFFFF
        if start <= t < end:
            found.add(t)
        i = code.find(b'\xE8', i + 1)
    return sorted(found)


def yrpp_names(root):
    """address -> 'Header::Function' from YRpp's JMP_THIS / JMP_STD / ... (0xADDR) and DEFINE_REFERENCE-free lines."""
    names = {}
    pat = re.compile(r'([~\w]+)\s*\([^;{}]*\)\s*(?:const\s*)?(?:override\s*)?(?:noexcept\s*)?\{?\s*'
                     r'(?:JMP_THIS|JMP_STD|JMP_FAST|JMP|EPILOG_THISCALL|THISCALL|R0|RX|R1)?\s*\(\s*0x([0-9A-Fa-f]{6,8})\s*\)')
    for dp, _, files in os.walk(root):
        for fn in files:
            if not fn.endswith(('.h', '.hpp')):
                continue
            try:
                text = open(os.path.join(dp, fn), encoding='latin-1').read()
            except OSError:
                continue
            for m in pat.finditer(text):
                a = int(m.group(2), 16)
                if 0x401000 <= a < 0x7E1000:
                    names.setdefault(a, f'{fn.rsplit(".", 1)[0]}::{m.group(1)}')
    return names


def main():
    a = sys.argv[1:]
    opt = {'--seconds': '30', '--interval-ms': '4', '--yrpp': os.path.join(os.path.dirname(os.path.abspath(__file__)),
           '..', 'src', 'phobos', 'YRpp'), '--out': '', '--top': '40'}
    i = 0
    while i < len(a):
        if a[i] in opt and i + 1 < len(a):
            opt[a[i]] = a[i + 1]; i += 2
        else:
            sys.exit(__doc__)
    pids = td.pids_of('gamemd.exe')
    if not pids:
        sys.exit('gamemd.exe is not running')
    pid = pids[0]
    h = k32.OpenProcess(td.PROCESS_QUERY_INFORMATION | td.PROCESS_VM_READ, False, pid)
    if not h:
        sys.exit('cannot open the game process')
    mods = td.modules_of(h, {})
    exe = next(m for m in mods if m.name.lower() == 'gamemd.exe')
    cstart, code = exe_code(h, exe.base)
    funcs = call_targets(cstart, code)
    names = yrpp_names(opt['--yrpp'])

    # The busiest thread over one second.
    ths = {}
    for tid in thread_ids(pid):
        th = k32.OpenThread(td.THREAD_ALL_NEEDED, False, tid)
        if th:
            ths[tid] = (th, thread_cpu(th))
    time.sleep(1.0)
    best, bestd = None, -1.0
    for tid, (th, c0) in ths.items():
        d = thread_cpu(th) - c0
        if d > bestd:
            best, bestd = tid, d
    th = ths[best][0]

    def func_of(addr):
        m = td.where(mods, addr)
        if m is None:
            return f'?{addr:#x}'
        if m is exe:
            j = bisect.bisect_right(funcs, addr) - 1
            f = funcs[j] if j >= 0 else addr
            return names.get(f) and f'{names[f]} ({f:#x})' or f'{f:#x}'
        return m.name_of(addr).split('+')[0]

    def is_ret(addr):
        m = td.where(mods, addr)
        if m is None:
            return False
        if m is exe:
            o = addr - cstart
            if o < 7 or o > len(code):
                return False
            b = code[o - 7:o]
        else:
            b = td.read(h, addr - 7, 7)
            if len(b) < 7:
                return False
        if b[2] == 0xE8:
            return True
        return any(b[7 - k] == 0xFF and (b[8 - k] >> 3) & 7 == 2 for k in (2, 3, 6, 7))

    ret_cache = {}
    samples = []
    ctx = td.WOW64_CONTEXT()
    ctx.ContextFlags = td.WOW64_CONTEXT_FULL
    seconds, gap = float(opt['--seconds']), float(opt['--interval-ms']) / 1000.0
    cpu0, t0 = thread_cpu(th), time.perf_counter()
    while time.perf_counter() - t0 < seconds:
        k32.Wow64SuspendThread(th)
        ok = k32.Wow64GetThreadContext(th, ctypes.byref(ctx))
        stack = td.read(h, ctx.Esp, min(0x3000, td.region_left(h, ctx.Esp) or 0x3000)) if ok else b''
        k32.ResumeThread(th)
        if ok:
            samples.append((ctx.Eip, stack))
        time.sleep(gap)
    wall = time.perf_counter() - t0
    cpu = thread_cpu(th) - cpu0

    phase = collections.Counter()
    self_t = collections.Counter()
    incl = collections.Counter()
    by_phase_self = {'logic': collections.Counter(), 'render': collections.Counter()}
    for eip, stack in samples:
        rets = []
        for off in range(0, len(stack) - 3, 4):
            v = struct.unpack_from('<I', stack, off)[0]
            r = ret_cache.get(v)
            if r is None:
                r = ret_cache[v] = is_ret(v)
            if r:
                rets.append(v)
        if any(SYNC_LO <= v < SYNC_HI for v in rets[:12]) or SYNC_LO <= eip < SYNC_HI:
            ph = 'wait (SyncDelay)'
        else:
            # The nearest main-loop marker on the stack tells the phase.
            ph = 'other'
            for v in rets:
                if v == RET_LOGIC:
                    ph = 'logic'; break
                if v == RET_RENDER:
                    ph = 'render'; break
        phase[ph] += 1
        if ph.startswith('wait'):
            continue
        f = func_of(eip)
        self_t[f] += 1
        if ph in by_phase_self:
            by_phase_self[ph][f] += 1
        for g in {func_of(v) for v in rets if td.where(mods, v) is exe}:
            incl[g] += 1

    n = len(samples)
    busy = n - phase['wait (SyncDelay)']
    top = int(opt['--top'])
    out = open(opt['--out'], 'w', encoding='utf-8') if opt['--out'] else sys.stdout
    w = out.write
    w(f'gamemd.exe pid {pid}, thread {best}: {n} samples in {wall:.1f} s; the thread used {cpu:.1f} s of CPU '
      f'({100 * cpu / wall:.0f}% of one core)\n\nPhase (share of all samples):\n')
    for ph, c in phase.most_common():
        w(f'  {100 * c / n:5.1f}%  {ph}\n')
    for title, table in (('Self time, share of the busy samples', self_t),
                         ('Self time inside the logic update', by_phase_self['logic']),
                         ('Self time inside the screen render', by_phase_self['render']),
                         ('Inclusive (on the stack), share of the busy samples', incl)):
        w(f'\n{title}:\n')
        for f, c in table.most_common(top):
            w(f'  {100 * c / max(busy, 1):5.1f}%  {f}\n')
    if out is not sys.stdout:
        out.close()
    for t, _ in ths.values():
        k32.CloseHandle(t)
    k32.CloseHandle(h)


if __name__ == '__main__':
    main()
