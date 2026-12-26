"""Is a game open on this PC? The one place the Python tools ask (queue-runner.py and game-guard.ps1 have the same rule).

The launcher check (test-launcher.py) runs copies of the launcher named gamemd.exe for a few seconds, in a temp folder
yrqol-launcher-<random>. Those are no game: one left open by a check kept the dev launcher from playing (2026-12-21).

  sys.path.insert(0, <scripts>); import game_open
  game_open.pids()                    the games' process ids (gamemd.exe and Syringe.exe), stand-ins left out
  game_open.stand_ins(folder)         the stand-ins whose exe lies under folder
  game_open.orphans()                 the stand-ins whose check is gone: its folder's run.pid names no running Python
"""
import csv, ctypes, os, re, subprocess
from ctypes import wintypes

_k = ctypes.WinDLL('kernel32', use_last_error=True) if os.name == 'nt' else None
if _k:
    _k.OpenProcess.restype = wintypes.HANDLE
    _k.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _k.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
    _k.CloseHandle.argtypes = [wintypes.HANDLE]


def image_path(pid):
    """The exe a process runs, or '' when it can't be read."""
    h = _k.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return ''
    try:
        buf, n = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
        return buf.value if _k.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)) else ''
    finally:
        _k.CloseHandle(h)


def is_stand_in(path):
    return re.search(r'\\yrqol-launcher-[^\\]+\\', path, re.I) is not None


def _named(name):
    try:
        r = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {name}', '/FO', 'CSV', '/NH'], capture_output=True, text=True, errors='replace')
    except OSError:
        return []
    return [int(row[1]) for row in csv.reader(r.stdout.splitlines()) if len(row) > 1 and row[0].lower() == name.lower()]


def pids(names=('gamemd.exe', 'Syringe.exe')):
    """A process whose exe can't be read counts as a game."""
    return [p for n in names for p in _named(n) if not is_stand_in(image_path(p))]


def orphans():
    """A stand-in with no run.pid beside it (an older check's, or another one's still starting) is left out."""
    gone = []
    for p in _named('gamemd.exe'):
        m = re.match(r'(.*\\yrqol-launcher-[^\\]+)\\', image_path(p), re.I)
        try:
            run = int(open(os.path.join(m.group(1), 'run.pid'), encoding='ascii').read()) if m else 0
        except (OSError, ValueError):
            continue
        if m and 'python' not in os.path.basename(image_path(run)).lower():
            gone.append(p)
    return gone


def stand_ins(folder):
    under = os.path.normcase(os.path.realpath(folder)) + os.sep
    return [p for p in _named('gamemd.exe') if os.path.normcase(os.path.realpath(image_path(p) or 'x')).startswith(under)]
