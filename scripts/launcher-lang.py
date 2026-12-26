"""The launcher's and the setup's texts in the game's languages (mod/launcher/lang.h says how the code uses them).

mod/lang/launcher/<code>.json: {"csf": <language number in ra2md.csf>, "name": ..., "strings": {"English": "translation"}}
The setup also shows what the install step says (install_apply.py's STEP and ERROR lines, written in English): those
texts are in the same files, with %s where the line has a name or a reason. So are the launcher's "What's new" lines
(CHANGELOG.md, the top section's Highlights): a new release's need their translations, and once the next section is
opened (no Highlights yet) the released ones' translations are left over and go (VERSIONING.md, "When it changes" step 3).

python -I -X utf8 scripts/launcher-lang.py header OUT    write launcher_lang.h (called by skin-gen.ps1)
python -I -X utf8 scripts/launcher-lang.py list          the English texts, as JSON
python -I -X utf8 scripts/launcher-lang.py check         every text is translated in every language, its %s / %d are the
                                                         same and in the same order, no translation is left over
                                                         (what fits where: --render's lint.txt, scripts/test-launcher.py)
"""
import ast
import importlib.util
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location('menu_lang', ROOT / 'scripts' / 'menu-lang.py')
menu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(menu)
menu.LANG = ROOT / 'mod' / 'lang' / 'launcher'   # menu-lang's languages() reads our files

PATTERNS = [
    re.compile(rf'\b(?:Tr|TRN)\(\s*{menu.WIDE}'),
    re.compile(rf'\bTrF(?:it)?\((?:[^,;]+),(?:[^,;]+),\s*{menu.WIDE}'),
    re.compile(rf'\bAdd\((?:L"\w+"|PROGRESS_CLASSW),\s*{menu.WIDE}'),
    re.compile(rf'\bPostLine\(L"STEP ({menu.BODY})"'),
]


def spoken(node) -> str:
    """The text of a Python expression, %s for every part that isn't fixed."""
    if isinstance(node, ast.Constant):
        return str(node.value)
    if isinstance(node, ast.JoinedStr):
        return ''.join(spoken(v) for v in node.values)
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return spoken(node.left) + spoken(node.right)
    return '%s'


def install_step() -> tuple[list[str], list[str]]:
    """What install_apply.py says to the player: its steps (say('STEP', ...)), and its reasons (fail(...), check_game)
    and warnings (say('WARN', ...), which Setup lists on its Done page)."""
    tree = ast.parse((ROOT / 'scripts' / 'install_apply.py').read_text(encoding='utf-8'))
    steps, reasons = [], []
    for n in ast.walk(tree):
        if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.args:
            if n.func.id == 'say' and spoken(n.args[0]) == 'STEP':
                steps += [n.args[1].body, n.args[1].orelse] if isinstance(n.args[1], ast.IfExp) else [n.args[1]]
            elif n.func.id == 'say' and spoken(n.args[0]) == 'WARN':   # a paragraph on the Done page, not a status bar line
                reasons.append(n.args[1])
            elif n.func.id == 'fail':
                reasons.append(n.args[0])
        elif isinstance(n, ast.FunctionDef) and n.name == 'check_game':
            reasons += [r.value for r in ast.walk(n) if isinstance(r, ast.Return)]
        elif isinstance(n, ast.FunctionDef) and n.name == 'game_notes':   # the game page's warnings (check's WARN lines)
            reasons += [c.args[0] for c in ast.walk(n) if isinstance(c, ast.Call) and isinstance(c.func, ast.Attribute)
                        and c.func.attr == 'append' and c.args]
    return tuple([re.sub(r'(%s)+', '%s', spoken(n)) for n in said] for said in (steps, reasons))


def news() -> list[str]:
    """The launcher's "What's new" lines: the top section's Highlights in CHANGELOG.md (as skin-gen.ps1 takes them)."""
    top = (ROOT / 'CHANGELOG.md').read_text(encoding='utf-8').split('\n## ')[1]
    high = re.search(r'(?ms)^### Highlights$(.*?)(?=^### |\Z)', top)
    return [t.strip() for t in re.findall(r'(?m)^- (.*)$', high[1])][:6] if high else []


def source(*files: str) -> str:
    return re.sub(r'(?m)^\s*//.*$', '', '\n'.join((ROOT / f).read_text(encoding='utf-8') for f in files))


def find(code: str) -> list[str]:
    return [menu.unescape(''.join(re.findall(rf'L"({menu.BODY})"', m[1]) or [m[1]])) for p in PATTERNS for m in p.finditer(code)]


def texts() -> list[str]:
    steps, reasons = install_step()
    out = find(source('mod/launcher/lang.h', 'mod/launcher/skin.h', 'mod/launcher/skinbox.h', 'mod/launcher/launcher.c', 'mod/installer/installer.c')) + steps + reasons + news()
    return [t for t in dict.fromkeys(out) if re.search('[A-Za-z]{2}', re.sub('%[sd]', '', t))]


def status_texts() -> list[str]:
    """What the status bar can show: the launcher's hints and notes (everything Import, Delete and the download
    say too), and the steps of an install or uninstall."""
    launcher, setup = source('mod/launcher/launcher.c'), source('mod/installer/installer.c')
    places = [launcher.split('wchar_t* HintFor(')[1].split('\n}')[0], setup.split('case WM_APP_ASK:')[1].split('RedrawWindow')[0],
              *re.findall(r'Note(?:No)?\((Tr\(.*)', launcher), *re.findall(r'\bTrF(?:it)?\((?:t, 200|dl, 120|out, size),.*', launcher), *re.findall(r'\bSay\(t, (Tr\(.*)', launcher),
              *(launcher.split(f'{f}(')[1].split('\n}')[0] for f in ('const wchar_t* MapRefusal', 'const wchar_t* ModeRefusal', 'const wchar_t* ZipRefusal', 'import_result AddFile')), *re.findall(r'PostLine\(L"STEP .*', setup)]
    return list(dict.fromkeys(find('\n'.join(places)) + install_step()[0]))


def parts(text: str) -> list[str]:
    return re.findall(r'%[sd%]', text)


def header(dst: pathlib.Path) -> None:
    out = ['// Generated by scripts/launcher-lang.py from mod/lang/launcher; do not edit.',
           'typedef struct { const wchar_t* English; const wchar_t* Text; } LangLine;',
           'typedef struct { const char* Code; int Csf; const LangLine* Lines; unsigned Count; } LangTable;']
    for code, lang in menu.languages().items():
        out += [f'static const LangLine Lang_{code}[] = {{', *(f'\t{{ {menu.cpp(en)}, {menu.cpp(tr)} }},' for en, tr in lang['strings'].items()), '};']
    out += ['static const LangTable LangTables[] = {',
            *(f'\t{{ "{code}", {lang["csf"]}, Lang_{code}, {len(lang["strings"])} }},' for code, lang in menu.languages().items()), '};',
            'static const wchar_t* const k_statusTexts[] = { ' + ', '.join(menu.cpp(t) for t in status_texts()) + ' };', '']
    dst.write_text('\n'.join(out), encoding='ascii', newline='\n')


def check() -> int:
    wanted, bad = texts(), 0
    for code, lang in menu.languages().items():
        have = lang['strings']
        problems = [f'missing: {t!r}' for t in wanted if t not in have]
        problems += [f'not in the code any more: {t!r}' for t in have if t not in wanted]
        problems += [f'%s / %d parts differ: {en!r}' for en, tr in have.items() if parts(en) != parts(tr)]
        problems += [f'empty: {en!r}' for en, tr in have.items() if not tr.strip()]
        for p in problems:
            print(f'FAIL {code} {p}')
        bad += len(problems)
    print(f'{"FAIL" if bad else "PASS"} {len(wanted)} texts, {len(menu.languages())} languages, {bad} problems')
    return 1 if bad else 0


def main() -> int:
    cmd, rest = (sys.argv[1] if len(sys.argv) > 1 else ''), sys.argv[2:]
    if cmd == 'header' and len(rest) == 1:
        header(pathlib.Path(rest[0]))
    elif cmd == 'list':
        print(json.dumps(texts(), ensure_ascii=False, indent=1))
    elif cmd == 'check':
        return check()
    else:
        raise SystemExit(__doc__)
    return 0


if __name__ == '__main__':
    sys.exit(main())
