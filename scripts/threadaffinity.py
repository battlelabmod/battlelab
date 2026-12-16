"""threadaffinity.py: which cores may each thread of the running game use, and how busy is it?

  python -I scripts/threadaffinity.py [NAME] [--seconds 10] [--check-pin] [--out FILE]

For every thread of NAME (default
gamemd.exe): its start module (+offset), its affinity mask, and its share of one core over --seconds. Reads only;
nothing in the process changes.

--check-pin: the pin_game_threads check. Exit 0 and a line "PIN ok ..." when every thread that starts in the game or
anywhere else stays on core 0 (mask 0x1) and at least one thread that starts in ddraw.dll left it (mask without
bit 0); otherwise "PIN FAIL ..." with the threads that break it, exit 1. A driver thread (nvd3dum.dll and the other
pin_free_modules DLLs) may be either: it is listed, not judged, because which driver a PC has differs.
"""
import ctypes
import ctypes.wintypes as wt
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import threaddump as td   # noqa: E402

k32, ntdll = td.k32, td.ntdll
THREAD_QUERY_INFORMATION = 0x0040
DRIVER_MODULES = {
    'nvd3dum.dll', 'nvoglv32.dll', 'nvwgf2um.dll', 'aticfx32.dll', 'atiumdag.dll', 'atidxx32.dll', 'amdxx32.dll',
    'amdxc32.dll', 'atioglxx.dll', 'igdumd32.dll', 'igdumdim32.dll', 'igd12umd32.dll', 'ig9icd32.dll',
    'ig75icd32.dll', 'igxelpicd32.dll', 'wined3d.dll'}


class THREAD_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [('ExitStatus', ctypes.c_long), ('TebBaseAddress', ctypes.c_void_p),
                ('UniqueProcess', ctypes.c_void_p), ('UniqueThread', ctypes.c_void_p),
                ('AffinityMask', ctypes.c_size_t), ('Priority', ctypes.c_long), ('BasePriority', ctypes.c_long)]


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


def ft(t):
    return (t.dwHighDateTime << 32) | t.dwLowDateTime


def cpu_100ns(th):
    c, e, kt, ut = wt.FILETIME(), wt.FILETIME(), wt.FILETIME(), wt.FILETIME()
    if not k32.GetThreadTimes(th, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut)):
        return 0
    return ft(kt) + ft(ut)


def created_100ns(handle, thread=True):
    c, e, kt, ut = wt.FILETIME(), wt.FILETIME(), wt.FILETIME(), wt.FILETIME()
    f = k32.GetThreadTimes if thread else k32.GetProcessTimes
    if not f(handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut)):
        return 0
    return ft(c)


def census(pid, seconds):
    h = k32.OpenProcess(td.PROCESS_QUERY_INFORMATION | td.PROCESS_VM_READ, False, pid)
    if not h:
        raise SystemExit(f'pid {pid}: cannot open ({ctypes.get_last_error()})')
    mods = td.modules_of(h, {})
    born = created_100ns(h, thread=False)
    rows = {}
    for tid in thread_ids(pid):
        th = k32.OpenThread(THREAD_QUERY_INFORMATION, False, tid)
        if not th:
            continue
        start = ctypes.c_void_p()
        ntdll.NtQueryInformationThread(th, 9, ctypes.byref(start), ctypes.sizeof(start), None)
        tbi = THREAD_BASIC_INFORMATION()
        ntdll.NtQueryInformationThread(th, 0, ctypes.byref(tbi), ctypes.sizeof(tbi), None)
        addr = start.value or 0
        m = td.where(mods, addr)
        name = f'{m.name}+0x{addr - m.base:X}' if m else f'0x{addr:X}'
        rows[tid] = {'th': th, 'start': name, 'module': (m.name.lower() if m else ''), 'mask': tbi.AffinityMask,
                     'cpu0': cpu_100ns(th),
                     'age': (created_100ns(th) - born) / 1e7 if born else 0.0}
    t0 = time.perf_counter()
    time.sleep(seconds)
    wall = time.perf_counter() - t0
    for r in rows.values():
        r['share'] = (cpu_100ns(r['th']) - r['cpu0']) / 1e7 / wall * 100
        k32.CloseHandle(r['th'])
    k32.CloseHandle(h)
    return rows


def pin_verdict(rows):
    """(ok, line) of the pin_game_threads check on a census."""
    bad, freed, drivers = [], [], []
    for tid, r in rows.items():
        if r['module'] == 'ddraw.dll':
            (freed if not r['mask'] & 1 else bad).append(f'{tid} {r["start"]} 0x{r["mask"]:X}')
        elif r['module'] in DRIVER_MODULES:
            drivers.append(f'{r["start"]} 0x{r["mask"]:X}')
        elif r['mask'] != 1:
            bad.append(f'{tid} {r["start"]} 0x{r["mask"]:X}')
    if bad or not freed:
        return False, f'PIN FAIL off core 0 or not freed: {"; ".join(bad) or "-"}; ddraw threads freed: {len(freed)}'
    game_on0 = sum(1 for r in rows.values() if r['mask'] == 1)
    return True, (f'PIN ok {game_on0} threads on core 0 only; ddraw freed: {"; ".join(freed)}; '
                  f'driver: {"; ".join(drivers) or "none found"}')


def main():
    args = sys.argv[1:]
    name, seconds, check, out = 'gamemd.exe', 10.0, False, None
    i = 0
    while i < len(args):
        a = args[i]
        if a == '--seconds':
            seconds = float(args[i + 1]); i += 1
        elif a == '--check-pin':
            check = True
        elif a == '--out':
            out = args[i + 1]; i += 1
        else:
            name = a
        i += 1
    pids = td.pids_of(name)
    if not pids:
        print(f'NONE no {name} running')
        return 2
    rows = census(pids[0], seconds)
    lines = [f'{name} pid {pids[0]}: {len(rows)} threads, {seconds:g} s window',
             f'{"tid":>7}  {"cpu %":>6}  {"mask":>10}  {"born s":>7}  start']
    for tid, r in sorted(rows.items(), key=lambda kv: -kv[1]['share']):
        lines.append(f'{tid:>7}  {r["share"]:6.1f}  0x{r["mask"]:08X}  {r["age"]:7.1f}  {r["start"]}')
    rc = 0
    if check:
        good, line = pin_verdict(rows)
        lines.append(line)
        rc = 0 if good else 1
    text = '\n'.join(lines) + '\n'
    sys.stdout.write(text)
    if out:
        with open(out, 'w', encoding='utf-8') as f:
            f.write(text)
    return rc


if __name__ == '__main__':
    sys.exit(main())
