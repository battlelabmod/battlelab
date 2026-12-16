#!/usr/bin/env python3
"""What the engine files in tools/bin were built from, so a release can't ship one that isn't the release's.

    python -I scripts/built-from.py before COMPONENT        (a build script, before it compiles: prints a hash)
    python -I scripts/built-from.py note COMPONENT HASH     (the same script, after it: writes built-from-COMPONENT.json)
    python -I scripts/built-from.py check [--copied DIR]    (package-release.ps1: exit 1 and the build script to run)

COMPONENT: phobos, ddraw, libzt (the library inside wsock32.dll) or net. The note sits next to the DLL and holds a hash
of its sources and of each built file. Phobos and libzt are built from a checkout outside this repository plus a patch
file: their sources count as the patch only while the checkout holds exactly the patch. A build from anything else is
noted as "edited" and works as always on this PC; `check` refuses it. --copied DIR also compares the copies in DIR.
"""
import hashlib
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# sources: tracked files and folders ('dir/*.json': that folder's own files with that ending).
COMPONENTS = {
    'phobos': dict(script='build-phobos.ps1', out='tools/bin/phobos-qol', built=('Phobos.dll', 'Phobos.pdb', 'gamemd.edb'),
                   checkout='src/phobos', patch='mod/engine/phobos-qol.patch', pin=('tools', 'phobos'),
                   sources=('mod/VERSION', 'mod/engine/chatfilter-words.txt', 'mod/lang/*.json', 'scripts/build-phobos.ps1',
                            'scripts/chatfilter-words.py', 'scripts/menu-lang.py')),
    'ddraw': dict(script='build-cnc-ddraw.ps1', out='tools/bin/cnc-ddraw-qol', built=('ddraw.dll', 'ddraw.ini'),
                  sources=('src/ddraw', 'scripts/build-cnc-ddraw.ps1', 'scripts/ddraw-default-ini.py')),
    'libzt': dict(script='build-net.ps1 -Libzt', out='tools/bin/ztproto-x86', built=('libzt.lib',),
                  checkout='src/libzt', patch='mod/engine/libzt-qol.patch', pin=('sources', 'libzt'),
                  sources=('tools/ztproto/build.cmd',)),
    'net': dict(script='build-net.ps1', out='tools/bin/net-qol', built=('wsock32.dll',), inside='libzt',
                sources=('mod/engine/net', 'scripts/build-net.ps1')),
}
SHIPPED = ('phobos', 'ddraw', 'net')


def git(folder, *args):
    r = subprocess.run(['git', '-c', 'safe.directory=*', '-c', 'core.quotepath=off', '-C', folder, *args],
                       capture_output=True, timeout=300)
    if r.returncode:
        raise SystemExit(f'built-from: git {args[0]} failed in {folder}: {r.stderr.decode("utf-8", "replace")[-300:]}')
    return r.stdout


def at(*parts):
    return os.path.join(ROOT, *[p.replace('/', os.sep) for p in parts])


def content(path):
    with open(path, 'rb') as f:
        return f.read().replace(b'\r', b'')   # git may give the same file either line ending


def file_hash(path):
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def patch_text(raw):
    """A diff without its line endings and its index lines (how git shortens the ids differs)."""
    return b'\n'.join(line for line in raw.replace(b'\r', b'').split(b'\n') if not line.startswith(b'index ')).strip(b'\n')


def pin(c):
    with open(at('tools/manifest.json'), encoding='utf-8') as f:
        return next(t for t in json.load(f)[c['pin'][0]] if t['id'] == c['pin'][1])['sourceCommit']


def checkout_problem(c):
    """Why the checkout is not the pinned commit plus exactly the patch, or ''."""
    folder = at(c['checkout'])
    if git(folder, 'rev-parse', 'HEAD').decode().strip() != pin(c):
        return f'{c["checkout"]} is not at the pinned commit'
    subs = [line.split(b'\t', 1)[1].decode() for line in git(folder, 'ls-files', '-s').splitlines() if line.startswith(b'160000')]
    if subs and (git(folder, 'status', '--porcelain', '--ignore-submodules=none', '--', *subs).strip()):
        return f'{c["checkout"]}: a submodule is changed'
    if git(folder, 'ls-files', '--others', '--exclude-standard').strip():
        return f'{c["checkout"]} has new files that are not in {c["patch"]}'
    diff = git(folder, 'diff', '--binary', 'HEAD', '--', '.', *[f':(exclude){s}' for s in subs])
    if patch_text(diff) != patch_text(content(at(c['patch']))):
        return f'{c["checkout"]} has edits that are not in {c["patch"]}'
    return ''


def source_files(c, with_new):
    """with_new: also files git doesn't track yet, so a build that used one never matches the commit."""
    files = []
    for s in c['sources']:
        if '*' in s:
            folder, ending = s.split('*')
            files += [p for p in source_files({'sources': (folder.rstrip('/'),)}, with_new)
                      if p.endswith(ending) and '/' not in p[len(folder):]]
        else:
            # -z: a name never comes back quoted
            listed = git(ROOT, 'ls-files', '-z', *(['-co', '--exclude-standard'] if with_new else []), '--', s)
            files += [p.decode() for p in listed.split(b'\0') if p]
    return sorted(set(files))


def sources_hash(name, with_new=False):
    c = COMPONENTS[name]
    h = hashlib.sha256()
    for p in source_files(c, with_new):
        if os.path.isfile(at(p)):
            h.update(p.encode() + b'\0' + hashlib.sha256(content(at(p))).digest())
    if 'patch' in c:
        h.update(pin(c).encode() + hashlib.sha256(patch_text(content(at(c['patch'])))).digest())
    if 'inside' in c:
        h.update(sources_hash(c['inside'], with_new).encode())
    return h.hexdigest()


def state(name):
    """The sources' hash for a build that starts or ends now, or 'edited: <why>'."""
    c = COMPONENTS[name]
    why = checkout_problem(c) if 'checkout' in c else ''
    if not why and 'inside' in c:
        why = problem(c['inside'])
    return f'edited: {why}' if why else sources_hash(name, with_new=True)


def note_path(name):
    return at(COMPONENTS[name]['out'], f'built-from-{name}.json')


def problem(name, copied=None):
    """Why the built files are not a build of the sources as they are now, or ''."""
    c = COMPONENTS[name]
    try:
        with open(note_path(name), encoding='utf-8') as f:
            note = json.load(f)
        sources, built = note['sources'], note['built']
    except (OSError, ValueError, KeyError, TypeError):
        return f'{c["out"]} has no note of what it was built from'
    for f in c['built']:
        for folder in (at(c['out']), *([copied] if copied else [])):
            p = os.path.join(folder, f)
            if not os.path.isfile(p):
                return f'{p} is missing'
            if file_hash(p) != built.get(f):
                return f'{p} is not the file that build made'
    if sources.startswith('edited: '):
        return f'{c["built"][0]} was built while {sources[8:]}'
    if sources != sources_hash(name):
        return f'{c["built"][0]} was built from other sources than the ones here'
    return problem(c['inside']) if 'inside' in c else ''


def main(args):
    if len(args) == 2 and args[0] == 'before' and args[1] in COMPONENTS:
        if os.path.exists(note_path(args[1])):
            os.remove(note_path(args[1]))   # a build that stops half way leaves no note
        print(state(args[1]))
        return 0
    if len(args) == 3 and args[0] == 'note' and args[1] in COMPONENTS:
        c, sources = COMPONENTS[args[1]], args[2]
        if state(args[1]) != sources and not sources.startswith('edited: '):
            sources = 'edited: its sources changed during the build'
        with open(note_path(args[1]), 'w', encoding='utf-8', newline='\n') as f:
            json.dump({'sources': sources, 'built': {b: file_hash(at(c['out'], b)) for b in c['built']}}, f, indent=1)
        if sources.startswith('edited: '):
            print(f'==> {c["built"][0]}: fine for this PC, not for a release ({sources[8:]})')
        return 0
    if args[:1] == ['check'] and (len(args) == 1 or (len(args) == 3 and args[1] == '--copied')):
        bad = [(n, p) for n in SHIPPED if (p := problem(n, args[2] if len(args) == 3 else None))]
        for n, p in bad:
            inside = COMPONENTS[n].get('inside')
            script = COMPONENTS[inside if inside and problem(inside) else n]['script']
            print(f'ENGINE {n}: {p}. Run scripts/{script}, then package again.')
        if not bad:
            print('ENGINE ok: Phobos.dll, ddraw.dll and wsock32.dll are builds of these sources')
        return 1 if bad else 0
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
