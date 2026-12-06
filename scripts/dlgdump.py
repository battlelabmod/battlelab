"""dlgdump.py EXE [CTRLID | dDIALOGID]: list dialog templates in EXE (classic DLGTEMPLATE or DLGTEMPLATEEX).
With CTRLID, only dialogs holding that control, with all their controls; with dDIALOGID (e.g. d187) that one dialog,
with each control's style."""
import ctypes, struct, sys
from ctypes import wintypes as W

k = ctypes.WinDLL('kernel32', use_last_error=True)
k.LoadLibraryExW.restype = W.HMODULE
k.LoadLibraryExW.argtypes = [W.LPCWSTR, W.HANDLE, W.DWORD]
k.FindResourceW.restype = W.HANDLE
k.FindResourceW.argtypes = [W.HMODULE, ctypes.c_void_p, ctypes.c_void_p]
k.LoadResource.restype = W.HANDLE
k.LoadResource.argtypes = [W.HMODULE, W.HANDLE]
k.LockResource.restype = ctypes.c_void_p
k.LockResource.argtypes = [W.HANDLE]
k.SizeofResource.restype = W.DWORD
k.SizeofResource.argtypes = [W.HMODULE, W.HANDLE]
ENUMPROC = ctypes.WINFUNCTYPE(W.BOOL, W.HMODULE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)
k.EnumResourceNamesW.argtypes = [W.HMODULE, ctypes.c_void_p, ENUMPROC, ctypes.c_void_p]

h = k.LoadLibraryExW(sys.argv[1], None, 0x2)  # LOAD_LIBRARY_AS_DATAFILE
arg = sys.argv[2] if len(sys.argv) > 2 else None
wantDlg = int(arg[1:]) if arg and arg[0] == 'd' else None
want = int(arg) if arg and wantDlg is None else None
ids = []
k.EnumResourceNamesW(h, 5, ENUMPROC(lambda m, t, n, p: ids.append(n) or True), None)

def sz(b, o):
    """sz_Or_Ord at o -> (value, new offset)."""
    w = struct.unpack_from('<H', b, o)[0]
    if w == 0xFFFF:
        return struct.unpack_from('<H', b, o + 2)[0], o + 4
    if w == 0:
        return '', o + 2
    e = o
    while struct.unpack_from('<H', b, e)[0]:
        e += 2
    return b[o:e].decode('utf-16le'), e + 2

CLS = {0x80: 'Button', 0x81: 'Edit', 0x82: 'Static', 0x83: 'ListBox', 0x84: 'ScrollBar', 0x85: 'ComboBox'}
for n in ids:
    if n is None or n > 0xFFFF:
        continue
    r = k.FindResourceW(h, n, 5)
    b = ctypes.string_at(k.LockResource(k.LoadResource(h, r)), k.SizeofResource(h, r))
    ex = struct.unpack_from('<HH', b, 0) == (1, 0xFFFF)
    if ex:
        style = struct.unpack_from('<I', b, 12)[0]; cnt, x, y, cx, cy = struct.unpack_from('<Hhhhh', b, 16); o = 26
    else:
        style = struct.unpack_from('<I', b, 0)[0]; cnt, x, y, cx, cy = struct.unpack_from('<Hhhhh', b, 8); o = 18
    _, o = sz(b, o); _, o = sz(b, o); title, o = sz(b, o)
    if style & 0x40:
        o += 2 if not ex else 6
        _, o = sz(b, o)
    ctrls = []
    for _ in range(cnt):
        o = (o + 3) & ~3
        if ex:
            _, _, st = struct.unpack_from('<III', b, o); cx_, cy_, w_, h_ = struct.unpack_from('<hhhh', b, o + 12); cid = struct.unpack_from('<I', b, o + 20)[0]; o += 24
        else:
            st, _ = struct.unpack_from('<II', b, o); cx_, cy_, w_, h_, cid = struct.unpack_from('<hhhhH', b, o + 8); o += 18
        cls, o = sz(b, o); txt, o = sz(b, o)
        extra = struct.unpack_from('<H', b, o)[0]; o += 2 + extra
        ctrls.append((cid, CLS.get(cls, cls), txt, cx_, cy_, w_, h_) + ((hex(st),) if wantDlg is not None else ()))
    if want is not None and not any(c[0] == want for c in ctrls):
        continue
    if wantDlg is not None and n != wantDlg:
        continue
    print(f'== dialog {n} {cx}x{cy} "{title}" ({cnt} controls)')
    if want is not None or wantDlg is not None:
        for c in ctrls:
            print('  ', c)
