"""Battle Lab versions (docs/VERSIONING.md): mod/VERSION and CHANGELOG.md's top section kept in step.

    python -I scripts/bump-version.py check                    # mod/VERSION = the top "## X.Y.Z" heading of CHANGELOG.md
    python -I scripts/bump-version.py release                  # date the top section: "## X.Y.Z (2026-12-01)"
    python -I scripts/bump-version.py next minor|patch|major   # open the next version after a release

`release` runs on `main` right after the milestone merge; it prints the tag command (the script never runs git).
`next` needs a released top section, writes the new number to mod/VERSION and adds "## X.Y.Z (not released yet)".
Exit 0 = done / in step, 1 = refused (the reason is printed).
"""
import datetime
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION_FILE = os.path.join(ROOT, 'mod', 'VERSION')
CHANGELOG = os.path.join(ROOT, 'CHANGELOG.md')
UNRELEASED = 'not released yet'
HEAD_RE = re.compile(r'^## (\d+)\.(\d+)\.(\d+) \((.+)\)\s*$', re.M)


def fail(msg):
    print('REFUSED ' + msg)
    sys.exit(1)


def read(path):
    with open(path, 'rb') as f:
        return f.read().decode('utf-8')


def write(path, text):
    with open(path, 'wb') as f:
        f.write(text.encode('utf-8'))


def state():
    version = read(VERSION_FILE).strip()
    if not re.fullmatch(r'\d+\.\d+\.\d+', version) or len(version) > 8:
        fail(f"mod/VERSION is '{version}': want MAJOR.MINOR.PATCH, 8 characters at most (the main menu line)")
    log = read(CHANGELOG)
    m = HEAD_RE.search(log)
    if not m:
        fail('CHANGELOG.md has no "## X.Y.Z (...)" heading')
    top = '.'.join(m.group(1, 2, 3))
    return version, log, m, top


def main(argv):
    if not argv or argv[0] not in ('check', 'release', 'next'):
        print(__doc__)
        return 1
    version, log, m, top = state()
    if top != version:
        fail(f'mod/VERSION says {version} but the top CHANGELOG section is {top}')
    released = m.group(4) != UNRELEASED
    if argv[0] == 'check':
        print(f"OK {version} ({'released ' + m.group(4) if released else 'not released yet'})")
        return 0
    if argv[0] == 'release':
        if released:
            fail(f'{version} is already released ({m.group(4)}); open the next one with: next minor|patch|major')
        today = datetime.date.today().isoformat()
        write(CHANGELOG, log[:m.start(4)] + today + log[m.end(4):])
        print(f'RELEASED {version} ({today}). Commit, then tag: git tag -a v{version} -m "Battle Lab {version}"')
        return 0
    if len(argv) < 2 or argv[1] not in ('major', 'minor', 'patch'):
        fail('next needs major, minor or patch')
    if not released:
        fail(f'{version} is not released yet: its section is still open, keep adding to it')
    major, minor, patch = (int(x) for x in version.split('.'))
    new = {'major': (major + 1, 0, 0), 'minor': (major, minor + 1, 0), 'patch': (major, minor, patch + 1)}[argv[1]]
    new = '.'.join(str(x) for x in new)
    if len(new) > 8:
        fail(f'{new} is longer than 8 characters')
    nl = '\r\n' if '\r\n' in log else '\n'
    write(CHANGELOG, log[:m.start()] + f'## {new} ({UNRELEASED}){nl}{nl}' + log[m.start():])
    write(VERSION_FILE, new + ('\r\n' if read(VERSION_FILE).endswith('\r\n') else '\n'))
    print(f'NEXT {new}: mod/VERSION and CHANGELOG.md updated; rebuild (build-phobos.ps1) before testing')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
