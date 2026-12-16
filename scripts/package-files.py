"""The player package's files against the last release's: nothing missing, added or changed by accident.

    python -I scripts/package-files.py list SRC [--out FILE]
        One line per payload file, "<sha256>  <path>", sorted; the first line names the payload's VERSION.
        SRC is a staged payload folder (dist/stage/payload) or a built setup (dist/BattleLab-Setup.exe: the payload
        zip appended to it, read in place).
    python -I scripts/package-files.py compare SRC [--baseline FILE] [--expected FILE]
        SRC's files against the stored list of the last release (default tests/package/last-release.txt).
        Exit 1 when a file is missing, added or changed and the expected-changes list
        (default tests/package/expected-changes.txt) doesn't name that change with its ticket.
        Built binaries (.dll .exe .pdb .edb) and VERSION are expected to change and need no line; a missing or
        added one does.
    python -I scripts/package-files.py check
        The offline check (test-offline.py release): the selftest below, the lists' own form, and a compare of
        dist/stage/payload when one is there and is a newer version than the stored list.
    python -I scripts/package-files.py selftest
        Fake payloads in a temporary folder: a missing ddraw.ini or shader fails, a changed text file fails unless
        listed, a changed DLL passes, an expected removal passes, a stale expected line is reported.

The expected-changes list: one change per line, "<removed|added|changed> <path or glob> <ticket> [why]", '#' comments.
At a release (docs/VERSIONING.md step 2) package-release.ps1 runs the compare before it writes the zip; after the
release the stored list is rewritten from the new setup and the expected list emptied (step 3).
"""
import argparse, fnmatch, hashlib, io, os, re, shutil, struct, sys, tempfile, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(ROOT, 'tests', 'package', 'last-release.txt')
EXPECTED = os.path.join(ROOT, 'tests', 'package', 'expected-changes.txt')
STAGED = os.path.join(ROOT, 'dist', 'stage', 'payload')
BINARY = ('.dll', '.exe', '.pdb', '.edb')
MAGIC = b'BLPAYLD1'
KINDS = ('removed', 'added', 'changed')


def _files_from_dir(d):
    out = {}
    for base, _dirs, names in os.walk(d):
        for n in names:
            p = os.path.join(base, n)
            rel = os.path.relpath(p, d).replace(os.sep, '/')
            with open(p, 'rb') as f:
                out[rel] = hashlib.sha256(f.read()).hexdigest()
    return out


def _files_from_setup(exe):
    with open(exe, 'rb') as f:
        data = f.read()
    if len(data) < 16 or data[-16:-8] != MAGIC:
        raise SystemExit(f'STOP {exe}: no payload at its end (not a Battle Lab setup?)')
    n = struct.unpack('<Q', data[-8:])[0]
    z = zipfile.ZipFile(io.BytesIO(data[-16 - n:-16]))
    out = {}
    for info in z.infolist():
        if info.is_dir():
            continue
        name = info.filename.replace('\\', '/')
        if not name.startswith('payload/'):
            raise SystemExit(f'STOP {exe}: payload entry outside payload/: {name}')
        out[name[len('payload/'):]] = hashlib.sha256(z.read(info)).hexdigest()
    return out


def read_payload(src):
    files = _files_from_dir(src) if os.path.isdir(src) else _files_from_setup(src)
    if not files:
        raise SystemExit(f'STOP {src}: no files')
    return files


def payload_version(src):
    if os.path.isdir(src):
        p = os.path.join(src, 'VERSION')
        return open(p, encoding='utf-8').read().strip() if os.path.exists(p) else '?'
    with open(src, 'rb') as f:
        data = f.read()
    n = struct.unpack('<Q', data[-8:])[0]
    z = zipfile.ZipFile(io.BytesIO(data[-16 - n:-16]))
    try:
        return z.read('payload/VERSION').decode('utf-8').strip()
    except KeyError:
        return '?'


def write_list(files, version, out):
    lines = [f'# payload of Battle Lab {version}: sha256, two spaces, path (scripts/package-files.py list)']
    lines += [f'{files[p]}  {p}' for p in sorted(files, key=str.lower)]
    text = '\n'.join(lines) + '\n'
    if out:
        with open(out, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    else:
        sys.stdout.buffer.write(text.encode('utf-8'))


def read_list(path):
    files, version = {}, None
    for i, line in enumerate(open(path, encoding='utf-8'), 1):
        line = line.rstrip('\n')
        m = re.match(r'# payload of Battle Lab (\S+):', line)
        if m:
            version = m.group(1)
            continue
        if not line or line.startswith('#'):
            continue
        m = re.match(r'([0-9a-f]{64})  (\S.*)$', line)
        if not m:
            raise SystemExit(f'STOP {path}:{i}: not "<sha256>  <path>": {line!r}')
        files[m.group(2)] = m.group(1)
    if version is None:
        raise SystemExit(f'STOP {path}: no "# payload of Battle Lab <version>:" line')
    return files, version


def read_expected(path):
    rules = []
    if not os.path.exists(path):
        return rules
    for i, line in enumerate(open(path, encoding='utf-8'), 1):
        s = line.split('#', 1)[0].strip()
        if not s:
            continue
        parts = s.split(None, 3)
        if len(parts) < 3 or parts[0] not in KINDS:
            raise SystemExit(f'STOP {path}:{i}: not "<removed|added|changed> <path or glob> <ticket> [why]": {line.rstrip()!r}')
        rules.append({'kind': parts[0], 'glob': parts[1], 'ticket': parts[2], 'line': i, 'used': False})
    return rules


def _expected(rules, kind, path):
    for r in rules:
        if r['kind'] == kind and fnmatch.fnmatchcase(path, r['glob']):
            r['used'] = True
            return r
    return None


def compare(new, old, rules):
    """Returns (bad, ok, stale): lines for unexpected changes, expected ones, and expected lines nothing matched."""
    bad, ok = [], []
    for p in sorted(set(old) | set(new), key=str.lower):
        if p in old and p not in new:
            kind = 'removed'
        elif p in new and p not in old:
            kind = 'added'
        elif old[p] != new[p]:
            kind = 'changed'
        else:
            continue
        if kind == 'changed' and p.lower().endswith(BINARY):
            ok.append(f'{kind:8} {p} (built binary)')
            continue
        if kind == 'changed' and p == 'VERSION':
            ok.append(f'{kind:8} {p} (the version number)')
            continue
        r = _expected(rules, kind, p)
        if r:
            ok.append(f'{kind:8} {p} (ticket {r["ticket"]})')
        else:
            bad.append(f'{kind:8} {p}')
    stale = [f'line {r["line"]}: {r["kind"]} {r["glob"]} (ticket {r["ticket"]})' for r in rules if not r['used']]
    return bad, ok, stale


def run_compare(src, baseline, expected, quiet=False):
    old, old_version = read_list(baseline)
    new = read_payload(src)
    bad, ok, stale = compare(new, old, read_expected(expected))
    say = (lambda *_: None) if quiet else print
    for l in ok:
        say(f'  expected  {l}')
    for l in stale:
        say(f'  note: expected change not seen ({l}); drop the line if it no longer applies')
    for l in bad:
        print(f'  UNEXPECTED {l}')
    if bad:
        print(f'FAIL {len(bad)} file(s) differ from Battle Lab {old_version}\'s package without a line in '
              f'{os.path.relpath(expected, ROOT)}: a file lost by mistake, or a change to list with its ticket')
        return 1
    print(f'PASS {len(new)} files against Battle Lab {old_version}\'s {len(old)}: {len(ok)} expected change(s), nothing else')
    return 0


def selftest():
    tmp = tempfile.mkdtemp(prefix='pkgfiles-')
    try:
        def mk(root, files):
            for rel, body in files.items():
                p = os.path.join(root, *rel.split('/'))
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, 'wb') as f:
                    f.write(body)
        base = {'VERSION': b'1.0.0\n', 'bin/ddraw.dll': b'dll1', 'bin/ddraw.ini': b'[ddraw]\n',
                'bin/Shaders/a.glsl': b'shader', 'mod/overlays/RA2MD.ini': b'[Options]\n'}
        old_dir = os.path.join(tmp, 'old')
        mk(old_dir, base)
        lst = os.path.join(tmp, 'last.txt')
        write_list(read_payload(old_dir), '1.0.0', lst)
        exp = os.path.join(tmp, 'expected.txt')
        fails = []

        def case(name, files, expected_lines, want, want_stale=0):
            d = os.path.join(tmp, name)
            mk(d, files)
            with open(exp, 'w', encoding='utf-8') as f:
                f.write('\n'.join(expected_lines) + '\n')
            bad, _ok, stale = compare(read_payload(d), read_list(lst)[0], read_expected(exp))
            got = 1 if bad else 0
            if got != want or len(stale) != want_stale:
                fails.append(f'{name}: exit {got} (want {want}), stale {len(stale)} (want {want_stale}), {bad}')
            else:
                print(f'  ok  {name}')

        same = dict(base)
        case('unchanged', same, [], 0)
        case('ddraw.ini missing', {k: v for k, v in base.items() if k != 'bin/ddraw.ini'}, [], 1)
        case('shader missing', {k: v for k, v in base.items() if k != 'bin/Shaders/a.glsl'}, [], 1)
        case('text changed, not listed', dict(base, **{'mod/overlays/RA2MD.ini': b'[Options]\nx=1\n'}), [], 1)
        case('text changed, listed', dict(base, **{'mod/overlays/RA2MD.ini': b'[Options]\nx=1\n'}),
             ['changed mod/overlays/RA2MD.ini some-ticket why'], 0)
        case('dll rebuilt', dict(base, **{'bin/ddraw.dll': b'dll2'}), [], 0)
        case('version bumped', dict(base, **{'VERSION': b'1.1.0\n'}), [], 0)
        case('VERSION missing', {k: v for k, v in base.items() if k != 'VERSION'}, [], 1)
        case('dll missing', {k: v for k, v in base.items() if k != 'bin/ddraw.dll'}, [], 1)
        case('file added, not listed', dict(base, **{'bin/new.txt': b'x'}), [], 1)
        case('shaders removed, listed by glob', {k: v for k, v in base.items() if not k.startswith('bin/Shaders/')},
             ['removed bin/Shaders/* some-ticket'], 0)
        case('stale expected line', same, ['removed bin/gone.txt some-ticket'], 0, want_stale=1)
        case('wrong kind does not cover', {k: v for k, v in base.items() if k != 'bin/ddraw.ini'},
             ['changed bin/ddraw.ini some-ticket'], 1, want_stale=1)
        # a setup exe: stub + zip + magic + length reads the same files
        zbuf = io.BytesIO()
        with zipfile.ZipFile(zbuf, 'w') as z:
            for rel, body in base.items():
                z.writestr('payload/' + rel, body)
        zb = zbuf.getvalue()
        exe = os.path.join(tmp, 'setup.exe')
        with open(exe, 'wb') as f:
            f.write(b'MZstub' + zb + MAGIC + struct.pack('<Q', len(zb)))
        if read_payload(exe) != read_payload(old_dir) or payload_version(exe) != '1.0.0':
            fails.append('setup exe: files or version differ from the folder')
        else:
            print('  ok  setup exe read in place')
        for f in fails:
            print(f'  FAIL {f}')
        print(('FAIL' if fails else 'PASS') + f' package file check selftest ({len(fails)} failing)')
        return 1 if fails else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def _vkey(v):
    return [int(x) if x.isdigit() else x for x in re.split(r'[.-]', v)]


def check():
    rc = selftest()
    _files, version = read_list(BASELINE)
    read_expected(EXPECTED)
    print(f'PASS stored list {os.path.relpath(BASELINE, ROOT)} (Battle Lab {version}) and '
          f'{os.path.relpath(EXPECTED, ROOT)} read')
    if os.path.isdir(STAGED):
        staged = payload_version(STAGED)
        try:
            newer = _vkey(staged) > _vkey(version)
        except TypeError:
            newer = staged != version
        if newer:
            print(f'==> compare dist/stage/payload ({staged}) with {version}')
            rc |= run_compare(STAGED, BASELINE, EXPECTED)
        else:
            print(f'  (dist/stage/payload is {staged}, not newer than {version}: nothing to compare)')
    else:
        print('  (no dist/stage/payload: nothing to compare)')
    return rc


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    a = sub.add_parser('list'); a.add_argument('src'); a.add_argument('--out')
    a = sub.add_parser('compare'); a.add_argument('src'); a.add_argument('--baseline', default=BASELINE)
    a.add_argument('--expected', default=EXPECTED)
    sub.add_parser('check'); sub.add_parser('selftest')
    args = ap.parse_args()
    if args.cmd == 'list':
        write_list(read_payload(args.src), payload_version(args.src), args.out)
        return 0
    if args.cmd == 'compare':
        return run_compare(args.src, args.baseline, args.expected)
    if args.cmd == 'check':
        return check()
    return selftest()


if __name__ == '__main__':
    sys.exit(main())
