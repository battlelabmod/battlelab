"""Refuses a ztbridge.exe that is older than its sources: the network checks run that
program, so after a change to mod/engine/net without scripts/build-net.ps1 they would pass on the old code.

  from bridge_fresh import require_bridge     # test-versiongate, test-room-swap, test-host-restart, test-zt-relay
  python -I scripts/bridge_fresh.py           the check on this checkout
  python -I scripts/bridge_fresh.py --selftest    on a scratch copy: a touched source is noticed and named
"""
import os, shutil, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = 'tools/bin/net-qol/ztbridge.exe'
SOURCES = ('mod/engine/net', 'tools/netpeer/ztbridge.c', 'mod/engine/libzt-qol.patch')   # what build-net.ps1 builds it from


def why_not(root=ROOT):
    """'' when the program is there and no source is newer, else one line that names the source and the build script."""
    exe = os.path.join(root, *EXE.split('/'))
    if not os.path.exists(exe):
        return 'no ztbridge.exe: run scripts/build-net.ps1 first'
    files = []
    for s in SOURCES:
        p = os.path.join(root, *s.split('/'))
        files += [os.path.join(p, f) for f in os.listdir(p)] if os.path.isdir(p) else [p]
    newest = max(files, key=os.path.getmtime)
    if os.path.getmtime(newest) <= os.path.getmtime(exe):
        return ''
    return (f'ztbridge.exe is older than {os.path.relpath(newest, root).replace(os.sep, "/")}, so this would check the old '
            'code: run scripts/build-net.ps1 first')


def require_bridge():
    why = why_not()
    if why:
        raise SystemExit('FAIL ' + why)


def selftest():
    bad = 0

    def ok(cond, name, said):
        nonlocal bad
        bad += not cond
        print(f'{"ok  " if cond else "FAIL"} {name}: {said!r}')

    with tempfile.TemporaryDirectory(prefix='bridge-fresh-') as t:
        for s in SOURCES:
            src, out = os.path.join(ROOT, *s.split('/')), os.path.join(t, *s.split('/'))
            os.makedirs(os.path.dirname(out), exist_ok=True)
            (shutil.copytree if os.path.isdir(src) else shutil.copy2)(src, out)
        said = why_not(t)
        ok(said.startswith('no ztbridge.exe') and 'build-net.ps1' in said, 'no program', said)
        exe = os.path.join(t, *EXE.split('/'))
        os.makedirs(os.path.dirname(exe))
        open(exe, 'w').close()
        files = [os.path.join(d, f) for d, _, fs in os.walk(t) for f in fs if f != 'ztbridge.exe']
        for f in files:
            os.utime(f, (1000, 1000))
        os.utime(exe, (2000, 2000))
        said = why_not(t)
        ok(len(files) > 5 and said == '', f'newer than all {len(files)} sources', said)
        for f in files:
            os.utime(f, (3000, 3000))
            said, name = why_not(t), os.path.relpath(f, t).replace(os.sep, '/')
            ok(name in said and 'build-net.ps1' in said, f'{name} touched', said)
            os.utime(f, (1000, 1000))
    return 1 if bad else 0


if __name__ == '__main__':
    if sys.argv[1:] == ['--selftest']:
        sys.exit(selftest())
    require_bridge()
    print('ok   ztbridge.exe is newer than its sources')
