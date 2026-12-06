"""threaddump.py: where is each thread of a running 32-bit process (gamemd.exe, ztbridge.exe) right now?

  python -I scripts/threaddump.py NAME [NAME...] [--out FILE] [--map DLL=MAPFILE ...] [--windows]

For each thread: its start address and, after a brief suspend, EIP plus the return addresses found on its stack
(a heuristic scan: dwords that point just after a call instruction inside a loaded module), named as module!export+off,
or module!function+off from a linker map file (--map, e.g. our wsock32.dll / ztbridge.exe, built with /MAP).
Reads only the process's memory and thread contexts; nothing is changed (threads are resumed at once). Works while
Syringe is attached as the game's debugger (no debugger needed). Board bug-late-online-match-stall: run-tests calls it
for a network test that stopped early, so a stalled match leaves evidence of who waits where.
"""
import ctypes
import ctypes.wintypes as wt
import os
import re
import struct
import sys

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
psapi = ctypes.WinDLL('psapi', use_last_error=True)
ntdll = ctypes.WinDLL('ntdll')

PROCESS_QUERY_INFORMATION, PROCESS_VM_READ = 0x400, 0x10
THREAD_ALL_NEEDED = 0x0002 | 0x0008 | 0x0040   # suspend/resume, get context, query information
TH32CS_SNAPTHREAD = 4
WOW64_CONTEXT_FULL = 0x10000 | 0x1 | 0x2 | 0x4   # control, integer, segments


class THREADENTRY32(ctypes.Structure):
    _fields_ = [('dwSize', wt.DWORD), ('cntUsage', wt.DWORD), ('th32ThreadID', wt.DWORD),
                ('th32OwnerProcessID', wt.DWORD), ('tpBasePri', ctypes.c_long), ('tpDeltaPri', ctypes.c_long),
                ('dwFlags', wt.DWORD)]


class WOW64_CONTEXT(ctypes.Structure):
    _fields_ = [('ContextFlags', wt.DWORD), ('Dr', wt.DWORD * 6), ('FloatSave', ctypes.c_byte * 112),
                ('SegGs', wt.DWORD), ('SegFs', wt.DWORD), ('SegEs', wt.DWORD), ('SegDs', wt.DWORD),
                ('Edi', wt.DWORD), ('Esi', wt.DWORD), ('Ebx', wt.DWORD), ('Edx', wt.DWORD), ('Ecx', wt.DWORD),
                ('Eax', wt.DWORD), ('Ebp', wt.DWORD), ('Eip', wt.DWORD), ('SegCs', wt.DWORD),
                ('EFlags', wt.DWORD), ('Esp', wt.DWORD), ('SegSs', wt.DWORD), ('ExtendedRegisters', ctypes.c_byte * 512)]


class MODULEINFO(ctypes.Structure):
    _fields_ = [('lpBaseOfDll', ctypes.c_void_p), ('SizeOfImage', wt.DWORD), ('EntryPoint', ctypes.c_void_p)]


def pids_of(name):
    import subprocess
    out = subprocess.run(['tasklist', '/fo', 'csv', '/nh', '/fi', f'imagename eq {name}'], capture_output=True,
                         text=True).stdout
    return [int(m.group(1)) for m in re.finditer(r'^"[^"]+","(\d+)"', out, re.M)]


def read(h, addr, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)):
        return b''
    return buf.raw[:got.value]


class Module:
    def __init__(self, name, base, size):
        self.name, self.base, self.size = name, base, size
        self.syms = []   # sorted (address, name)

    def load_exports(self, h):
        hdr = read(h, self.base, 0x1000)
        if len(hdr) < 0x200 or hdr[:2] != b'MZ':
            return
        pe = struct.unpack_from('<I', hdr, 0x3C)[0]
        if pe + 0x80 > len(hdr) or hdr[pe:pe + 4] != b'PE\0\0':
            return
        opt = pe + 24
        if struct.unpack_from('<H', hdr, opt)[0] != 0x10B:   # PE32 only
            return
        rva, size = struct.unpack_from('<II', hdr, opt + 96)
        if not rva or size > 0x200000:
            return
        ex = read(h, self.base + rva, size)
        if len(ex) < 40:
            return
        nfuncs, nnames, afuncs, anames, aords = struct.unpack_from('<IIIII', ex, 20)
        def at(r, n):
            return read(h, self.base + r, n)
        funcs = at(afuncs, 4 * nfuncs)
        names = at(anames, 4 * nnames)
        ords = at(aords, 2 * nnames)
        if len(funcs) < 4 * nfuncs or len(names) < 4 * nnames or len(ords) < 2 * nnames:
            return
        for i in range(nnames):
            nr = struct.unpack_from('<I', names, 4 * i)[0]
            o = struct.unpack_from('<H', ords, 2 * i)[0]
            fr = struct.unpack_from('<I', funcs, 4 * o)[0]
            if rva <= fr < rva + size:
                continue   # a forwarder
            s = at(nr, 80).split(b'\0')[0].decode('ascii', 'replace')
            self.syms.append((self.base + fr, s))
        self.syms.sort()

    def load_map(self, path):
        """A linker /MAP file: '  0001:00000010  _name  10001010 f   obj' lines (Rva+Base column, preferred base)."""
        pref = None
        syms = []
        for line in open(path, encoding='latin-1'):
            m = re.match(r'\s*Preferred load address is ([0-9a-fA-F]+)', line)
            if m:
                pref = int(m.group(1), 16)
            m = re.match(r'\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{8})\s', line)
            if m and pref is not None:
                syms.append((int(m.group(2), 16) - pref + self.base, m.group(1)))
        if syms:
            self.syms = sorted(syms + self.syms)

    def name_of(self, addr):
        lo, hi = 0, len(self.syms)
        while lo < hi:
            mid = (lo + hi) // 2
            if self.syms[mid][0] <= addr:
                lo = mid + 1
            else:
                hi = mid
        if lo and addr - self.syms[lo - 1][0] < 0x10000:
            a, s = self.syms[lo - 1]
            return f'{self.name}!{s}+{addr - a:#x}'
        return f'{self.name}+{addr - self.base:#x}'


def modules_of(h, maps):
    arr = (ctypes.c_void_p * 1024)()
    need = wt.DWORD()
    psapi.EnumProcessModulesEx(h, arr, ctypes.sizeof(arr), ctypes.byref(need), 1)   # LIST_MODULES_32BIT
    mods = []
    for i in range(min(need.value // ctypes.sizeof(ctypes.c_void_p), 1024)):
        if not arr[i]:
            continue
        nm = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(h, ctypes.c_void_p(arr[i]), nm, 260)
        mi = MODULEINFO()
        psapi.GetModuleInformation(h, ctypes.c_void_p(arr[i]), ctypes.byref(mi), ctypes.sizeof(mi))
        m = Module(nm.value, mi.lpBaseOfDll or 0, mi.SizeOfImage)
        m.load_exports(h)
        if nm.value.lower() in maps:
            m.load_map(maps[nm.value.lower()])
        mods.append(m)
    mods.sort(key=lambda m: m.base)
    return mods


def where(mods, addr):
    for m in mods:
        if m.base <= addr < m.base + m.size:
            return m
    return None


class MEMORY_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [('BaseAddress', ctypes.c_void_p), ('AllocationBase', ctypes.c_void_p), ('AllocationProtect', wt.DWORD),
                ('PartitionId', wt.WORD), ('RegionSize', ctypes.c_size_t), ('State', wt.DWORD), ('Protect', wt.DWORD),
                ('Type', wt.DWORD)]


def region_left(h, addr):
    """Bytes from addr to the end of its memory region (0 = unknown)."""
    mbi = MEMORY_BASIC_INFORMATION()
    if not k32.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
        return 0
    return (mbi.BaseAddress or 0) + mbi.RegionSize - addr


def looks_like_return(h, addr):
    """True if the bytes before addr end in a call instruction (E8 rel32, FF /2 forms)."""
    b = read(h, addr - 7, 7)
    if len(b) < 7:
        return False
    if b[2] == 0xE8:
        return True
    for back in (2, 3, 6, 7):   # FF 15 [abs] (6), FF D0+r (2), FF 50 xx (3), FF 90 xxxxxxxx (6), FF 14 24 (3)...
        i = 7 - back
        if b[i] == 0xFF and (b[i + 1] >> 3) & 7 == 2:
            return True
    return False


def dump(pid, maps, out, frames=40):
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        out.write(f'pid {pid}: cannot open ({ctypes.get_last_error()})\n')
        return
    mods = modules_of(h, maps)
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    te = THREADENTRY32()
    te.dwSize = ctypes.sizeof(te)
    tids = []
    ok = k32.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            tids.append(te.th32ThreadID)
        ok = k32.Thread32Next(snap, ctypes.byref(te))
    k32.CloseHandle(snap)
    out.write(f'pid {pid}: {len(tids)} threads (the first is usually the main thread)\n')
    for tid in tids:
        th = k32.OpenThread(THREAD_ALL_NEEDED, False, tid)
        if not th:
            out.write(f'  thread {tid}: cannot open\n')
            continue
        start = ctypes.c_void_p()
        ntdll.NtQueryInformationThread(th, 9, ctypes.byref(start), ctypes.sizeof(start), None)
        ctx = WOW64_CONTEXT()
        ctx.ContextFlags = WOW64_CONTEXT_FULL
        if hasattr(k32, 'Wow64SuspendThread'):
            k32.Wow64SuspendThread(th)
            got = k32.Wow64GetThreadContext(th, ctypes.byref(ctx))
        else:   # a 32-bit Python (the laptop's, under Wine): WOW64_CONTEXT is the x86 CONTEXT, flag 0x10000 the same
            k32.SuspendThread(th)
            got = k32.GetThreadContext(th, ctypes.byref(ctx))
        k32.ResumeThread(th)
        k32.CloseHandle(th)
        sa = start.value or 0
        sm = where(mods, sa)
        out.write(f'  thread {tid} start {sm.name_of(sa) if sm else hex(sa)}\n')
        if not got:
            out.write('    (no context)\n')
            continue
        em = where(mods, ctx.Eip)
        out.write(f'    eip {em.name_of(ctx.Eip) if em else hex(ctx.Eip)}  esp {ctx.Esp:#x}\n')
        # Read up to the end of the stack's committed region: a thread close to its stack top (a shallow call chain,
        # e.g. zt.c's run() waiting) has less than 0x1000 bytes left, and a read past the end fails as a whole.
        stack = read(h, ctx.Esp, min(0x8000, region_left(h, ctx.Esp) or 0x8000))
        n = 0
        for off in range(0, len(stack) - 3, 4):
            v = struct.unpack_from('<I', stack, off)[0]
            m = where(mods, v)
            if not m or not looks_like_return(h, v):
                continue
            out.write(f'    [esp+{off:#06x}] {m.name_of(v)}\n')
            n += 1
            if n >= frames:
                break
    k32.CloseHandle(h)


u32 = ctypes.WinDLL('user32', use_last_error=True)


def windows(pid, out):
    """The process's windows: each top-level window and its children in window order (class, visible, rect).
    A sibling chain that comes back to a window already listed is reported as a CYCLE."""
    tops = []
    proc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(hwnd, _):
        p = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid:
            tops.append(hwnd)
        return True
    u32.EnumWindows(proc(cb), 0)
    u32.GetWindow.restype = wt.HWND
    seen = set()

    def line(h, depth):
        cls = ctypes.create_unicode_buffer(64)
        u32.GetClassNameW(h, cls, 64)
        r = wt.RECT()
        u32.GetWindowRect(h, ctypes.byref(r))
        out.write(f'  {"  " * depth}{h:#x} {cls.value} vis={u32.IsWindowVisible(h)} id={u32.GetDlgCtrlID(h)} '
                  f'({r.left},{r.top})-({r.right},{r.bottom})\n')

    def walk(h, depth):
        line(h, depth)
        if depth > 6:
            return
        c = u32.GetWindow(h, 5)   # GW_CHILD
        n = 0
        while c:
            if c in seen:
                out.write(f'  {"  " * (depth + 1)}CYCLE back to {c:#x}\n')
                return
            seen.add(c)
            walk(c, depth + 1)
            n += 1
            if n > 500:
                out.write(f'  {"  " * (depth + 1)}... more than 500 children\n')
                return
            c = u32.GetWindow(c, 2)   # GW_HWNDNEXT
    out.write(f'windows of pid {pid}:\n')
    for h in tops:
        if h not in seen:
            seen.add(h)
            walk(h, 0)


def main():
    names, maps, outp, wins = [], {}, None, False
    a = sys.argv[1:]
    i = 0
    while i < len(a):
        if a[i] == '--windows':
            wins = True; i += 1
        elif a[i] == '--out':
            outp = a[i + 1]; i += 2
        elif a[i] == '--map':
            dll, path = a[i + 1].split('=', 1)
            if os.path.exists(path):
                maps[dll.lower()] = path
            i += 2
        else:
            names.append(a[i]); i += 1
    out = open(outp, 'a', encoding='utf-8') if outp else sys.stdout
    for name in names:
        pids = pids_of(name)
        if not pids:
            out.write(f'{name}: not running\n')
        for pid in pids:
            out.write(f'=== {name}\n')
            dump(pid, maps, out)
            if wins:
                windows(pid, out)
    if outp:
        out.close()


if __name__ == '__main__':
    main()
