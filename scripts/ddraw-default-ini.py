"""The display layer's default ddraw.ini, written from our own source (since 0.3.0).

  python -I scripts/ddraw-default-ini.py --out tools/bin/cnc-ddraw-qol/ddraw.ini   # build-cnc-ddraw.ps1 runs this
  python -I scripts/ddraw-default-ini.py --check                                    # offline check (test-offline ddraw)

Until 0.3.0 the cnc-ddraw release zip supplied ddraw.ini (and the shaders and the config tool). The same text is in
src/ddraw/src/config.c, cfg_create_ini(): ddraw.dll writes it itself when a game folder has no ddraw.ini. This script
takes it from there (the string literals of that function's fputs call, joined), so the file setup.ps1 and the
installer start from is always the one our build documents, our own keys' comments included. setup.ps1 and the
install step then merge mod/overlays/ddraw.ini into it. Written with CRLF line ends, as ddraw.dll's own text-mode
fopen writes it.
"""
import argparse
import ast
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONFIG_C = os.path.join(ROOT, 'src', 'ddraw', 'src', 'config.c')


def default_ini(config_c=CONFIG_C):
    """The text cfg_create_ini() writes, with '\\n' line ends. Raises ValueError when the function's shape changed."""
    src = open(config_c, encoding='utf-8', errors='strict').read()
    start = src.find('static void cfg_create_ini()\n{')
    if start < 0:
        raise ValueError('no "static void cfg_create_ini()" definition in ' + config_c)
    end = src.find('\n}\n', start)
    body = src[start:end]
    i = body.find('fputs(')
    j = body.find(', fh);', i)
    if i < 0 or j < 0:
        raise ValueError('cfg_create_ini() has no single fputs(..., fh) call any more: update ' + __file__)
    seg = body[i + len('fputs('):j]
    # Everything between the literals must be whitespace (or a // comment): a macro or a variable in the call would
    # make the joined literals a different text from what the DLL writes.
    rest = re.sub(r'"(?:[^"\\\n]|\\.)*"', '', seg)
    rest = re.sub(r'//[^\n]*', '', rest)
    if rest.strip():
        raise ValueError('cfg_create_ini() fputs argument is not only string literals: ' + rest.strip()[:80])
    lits = re.findall(r'"((?:[^"\\\n]|\\.)*)"', seg)
    return ''.join(ast.literal_eval('"' + lit + '"') for lit in lits)


def problems(text):
    """What makes this not a usable base ddraw.ini (empty list = fine)."""
    out = []
    if not text.startswith('; cnc-ddraw'):
        out.append('does not start with "; cnc-ddraw"')
    for sec in ('[ddraw]', '[gamemd]'):
        if ('\n' + sec + '\n') not in text:
            out.append('no ' + sec + ' section')
    for key in ('fullscreen=', 'windowed=', 'renderer=', 'fixchilds=', 'd3d9_filter='):
        if ('\n' + key) not in text:
            out.append('no ' + key + ' key')
    if not text.isascii():
        out.append('not plain ASCII')
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--out', help='write the default ddraw.ini here')
    g.add_argument('--check', action='store_true', help='check that the text can be taken from config.c')
    a = ap.parse_args()
    try:
        text = default_ini()
    except (OSError, ValueError) as e:
        print('FAIL', e)
        return 1
    bad = problems(text)
    if bad:
        print('FAIL default ddraw.ini from config.c:', '; '.join(bad))
        return 1
    if a.check:
        print(f'PASS default ddraw.ini from src/ddraw/src/config.c ({len(text.splitlines())} lines, [ddraw] and [gamemd])')
        return 0
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, 'wb') as f:
        f.write(text.replace('\n', '\r\n').encode('ascii'))
    print(f'wrote {a.out} ({len(text.splitlines())} lines)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
