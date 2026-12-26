"""Our menu texts in the game's languages (src/phobos/src/QoL/Lang.cpp).

mod/lang/<code>.json: {"csf": <language number in ra2md.csf>, "name": ..., "strings": {"English": "translation"}}

python -I -X utf8 scripts/menu-lang.py header OUT         write Lang.g.h, and next to it CrashDialog.g.rc: the crash
                                                          window in each language (called by build-phobos.ps1)
python -I -X utf8 scripts/menu-lang.py list [FILE ...]    the English texts in the code (of these source files), as JSON
python -I -X utf8 scripts/menu-lang.py check [FILE ...]   every text of these source files is translated in every
                                                          language, {0} parts match, no translation is left over;
                                                          with the dev game's font: it exists and fits its place
"""
import json
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
LANG = ROOT / 'mod' / 'lang'
SRC = ROOT / 'src' / 'phobos' / 'src'

BODY = r'(?:[^"\\\n]|\\.)*'
WIDE = rf'((?:L"{BODY}"\s*)+)'
CALL = rf'\b(?:Tr|Fill)\(\s*L"({BODY})"'
PATTERNS = [
    re.compile(rf'"NOSTR:({BODY})"'),
    re.compile(rf'\b(?:Tr|TRN|Fill|CrashTr)\(\s*{WIDE}'),
    re.compile(rf'LoadStringUnlessMissing\([^,;]*,\s*{WIDE}'),
]
# Shown from a file, not from the code: mod/files/QoLPresets.ini's names, mod/files/uimd.ini's labels.
EXTRA = {'SettingsMenu.cpp': ['Classic', 'Hybrid', 'Modern'], 'Phobos.INI.cpp': ['Miners:', 'Pwr:', 'OFF:', 'T:']}
# The crash window's layout and English texts. The buttons only developers see stay English.
CRASH_RC = SRC / 'Misc' / 'ExceptionHandler.rc'
CRASH_TEXT = re.compile(r'(?m)^(?!.*_(?:FULLDUMP|DEBUG|DUMPTEXT),)'
                        r'( *(?:CAPTION|[CL]TEXT|GROUPBOX|(?:DEF)?PUSHBUTTON) +)"((?:[^"]|"")*)"')
# Its font and charset: one that has the letters, on any Windows.
CRASH_FONTS = {'ko': ('Malgun Gothic', 129), 'zh': ('Microsoft JhengHei UI', 136)}
CRASH_FONT = ('Segoe UI', 1)
ESCAPES = {'n': '\n', 't': '\t', '"': '"', '\\': '\\'}


def unescape(s: str) -> str:
    return re.sub(r'\\(.)', lambda m: ESCAPES[m[1]], s)


def crash_text(m: re.Match) -> str:
    return unescape(m[2].replace('""', '"'))


def texts(only: list[str]) -> dict[str, list[str]]:
    """source file name -> its English texts, in order."""
    out = {}
    for f in sorted(SRC.rglob('*')):
        if f == CRASH_RC and (not only or f.name in only):
            out[f.name] = [crash_text(m) for m in CRASH_TEXT.finditer(f.read_text(encoding='ascii'))]
        if f.suffix not in ('.cpp', '.h') or f.name.endswith('.g.h') or (only and f.name not in only):
            continue
        code = f.read_text(encoding='utf-8', errors='replace')
        code = re.sub(r'(?m)^\s*//.*$', '', code)
        found = []
        for p in PATTERNS:
            for m in p.finditer(code):
                parts = [m[1]] if p is PATTERNS[0] else re.findall(rf'L"({BODY})"', m[1])
                found.append((m.start(), unescape(''.join(parts))))
        lines = [t for _, t in sorted(found) if re.search('[A-Za-z]{2}', t)]
        lines = list(dict.fromkeys(lines + EXTRA.get(f.name, [])))
        if lines:
            out[f.name] = lines
    for name in only:
        if name not in out:
            raise SystemExit(f'menu-lang: no texts found in {name}')
    return out


# How many pixels a text has (the game's font), by how the code places it: dialog units are 1.5 px wide.
HELP_LINE, TICK_BOX = 453, 225
# Beside the credits, with a number behind the first two. The bar cuts the two lowest rows of Chinese letters: not U+96FB
# (electricity) there, it reads as U+96F7 (thunder).
SIDEBAR = {'Miners:': 38, 'Pwr:': 25, 'OFF:': 55}
# The control group bar's Construction Yard slot (GroupBar.cpp DrawYardSlot): 60 px wide, a pixel of frame each side;
# the faction's band starts right of the group number.
YARD_SLOT = {'ALLIED': 48, 'SOVIET': 48, 'YURI': 48, 'CONST.\nYARD': 58}
MESSAGE_BOX = 1350   # the whole text of the longest message: the game's box shows five lines and drops the rest
PLACES = [
    (re.compile(rf'"NOSTR:({BODY})",\s+Store::'), lambda m: TICK_BOX),
    (re.compile(rf'\{{ \w+, "NOSTR:({BODY})" \}}'), lambda m: HELP_LINE),
    # A help line built in code (the Keyboard page's Build keys line): the same 453 px static.
    (re.compile(rf'return QoL::WideLabel\((?:QoL::BuildKeyText\()?QoL::Tr\(L"({BODY})"'), lambda m: HELP_LINE),
    (re.compile(rf'AddItem\(\(?(\w+)[^,"\n]*, [^,]+, [^,]+, (\d+), [^"\n]*"NOSTR:({BODY})"'),
     lambda m: int(m[2]) * 3 // 2 - MARGIN.get(m[1], 0)),
    # The Keyboard page's list: up to its key column; under it two lines of description (a little less: they wrap).
    (re.compile(rf'return GeneralUtils::LoadStringUnlessMissing\("\w+(?<!_DESC)", L"({BODY})"'), lambda m: 354),
    (re.compile(rf'return GeneralUtils::LoadStringUnlessMissing\("\w+_DESC", L"({BODY})"'), lambda m: 960),
]
MARGIN = {'CheckboxStyle': 24, 'SidebarButtonStyle': 16, 'SmallButton': 6}
# Texts put into a control later: SetText(dialog, ID, ...), with the width of that file's AddItem(style, x, y, w, h, ID, ...).
# 20 units high = two lines, a little less as they wrap.
ITEM = re.compile(r'AddItem\(\(?(\w+)[^"\n]*, (\d+), (\d+), (\w+)(?: \+ \w+)?, 0x8\d')
SET_TEXT = re.compile(r'\bSetText\((?:\w+, )?(\w+)(?: \+ \w+)?, (.*?)\);', re.S)
# The waiting box's list (417 px, 397 with its scroll bar, 5 of them unused). A longer line wraps, and the
# texts are already split in lines by hand. A player's name is about 75 px wider than its "{0}".
BOX_LIST, NAME = 392, 75
BOX_LINE = re.compile(r'(?:AddLine\(list, |\bline = )(.*?)\);', re.S)


def limits() -> dict[str, int]:
    out = dict(SIDEBAR) | YARD_SLOT

    def add(text: str, width: int) -> None:
        text = unescape(text)
        out[text] = min(out.get(text, 9999), width)

    for f in [*SRC.glob('QoL/*.cpp'), *SRC.glob('Commands/*.cpp')]:
        code = f.read_text(encoding='utf-8', errors='replace')
        for p, width in PLACES:
            for m in p.finditer(code):
                add(m[m.re.groups], width(m))
        items = {}
        for m in ITEM.finditer(code):
            width = int(m[2]) * 3 // 2 - MARGIN.get(m[1], 0)
            items[m[4]] = min(items.get(m[4], 9999), width * 19 // 10 if int(m[3]) >= 20 and 'Button' not in m[1] else width)
        for m in SET_TEXT.finditer(code):
            for text in re.findall(CALL, m[2]) if m[1] in items else ():
                add(text, items[m[1]])
        if f.name == 'Reconnect.cpp':
            for m in BOX_LINE.finditer(code):
                for text in re.findall(CALL, m[1]):
                    add(text, BOX_LIST - NAME * text.count('{'))
    return out


def font():
    """text -> its width in the game's font, or the letters it lacks; None without the dev copy of the game."""
    game = ROOT.parent / 'Game'
    if not (game / 'ra2.mix').exists():
        return None
    with tempfile.TemporaryDirectory() as tmp:
        dst = pathlib.Path(tmp) / 'game.fnt'
        subprocess.run([sys.executable, '-I', str(ROOT / 'scripts/mix.py'), 'extract',
                        str(game / 'ra2.mix/local.mix/game.fnt'), str(dst)], check=True, capture_output=True)
        data = dst.read_bytes()
    size = struct.unpack_from('<6i', data, 4)[5]
    table = struct.unpack_from('<65536H', data, 28)

    def measure(s):
        lacks = ''.join(c for c in s if c != '\n' and not table[ord(c)])
        return lacks or max(sum(data[28 + 131072 + (table[ord(c)] - 1) * size] + 1 for c in line) for line in s.split('\n'))
    return measure


def languages() -> dict[str, dict]:
    return {f.stem: json.loads(f.read_text(encoding='utf-8')) for f in sorted(LANG.glob('*.json'))}


def cpp(s: str) -> str:
    out = ''
    for c in s:
        if c in '"\\':
            out += '\\' + c
        elif c == '\n':
            out += '\\n'
        elif ' ' <= c <= '~':
            out += c
        else:
            out += f'\\u{ord(c):04X}'
    return f'L"{out}"'


def write(dst: pathlib.Path, lines: list[str]) -> None:
    data = '\r\n'.join(lines).encode('ascii')
    if not dst.exists() or dst.read_bytes() != data:
        dst.write_bytes(data)


def crash_dialogs() -> list[str]:
    """The English crash window's dialog once per language, as IDD_EXCEPTION + 1, 2... in LangTables' order."""
    english = re.search(r'(?ms)^IDD_EXCEPTION DIALOGEX.*?^END$', CRASH_RC.read_text(encoding='ascii'))[0]
    # A number: rc.exe takes "IDD_EXCEPTION+1" for a name.
    first = int(re.search(r'IDD_EXCEPTION +(\d+)', CRASH_RC.with_name('ExceptionHandler.Resource.h').read_text())[1])
    out = ['// Generated by scripts/menu-lang.py from ExceptionHandler.rc and mod/lang; do not edit.']
    for n, (code, lang) in enumerate(languages().items(), 1):
        def text(m: re.Match) -> str:
            tr = lang['strings'].get(crash_text(m))
            return m[0] if tr is None else m[1] + 'L"' + ''.join(f'\\x{ord(c):04X}' for c in tr) + '"'

        face, charset = CRASH_FONTS.get(code, CRASH_FONT)
        dialog = CRASH_TEXT.sub(text, english).replace('IDD_EXCEPTION ', f'{first + n} ', 1)
        dialog, fonts = re.subn(r'(?m)^FONT 9, "Segoe UI", 400, 0, 0x1$', f'FONT 9, "{face}", 400, 0, {charset}', dialog)
        if not fonts:
            raise SystemExit('menu-lang: the FONT line of ExceptionHandler.rc has changed')
        out += ['', f'// {code}', *dialog.split('\n')]
    return out + ['']


def header(dst: pathlib.Path) -> None:
    out = ['#pragma once', '// Generated by scripts/menu-lang.py from mod/lang; do not edit.',
           'struct LangLine { const wchar_t* English; const wchar_t* Text; };',
           'struct LangTable { const char* Code; int Csf; const LangLine* Lines; unsigned Count; '
           'const wchar_t* CrashFont; int CrashCharset; };']
    tables = []
    for code, lang in languages().items():
        rows = lang['strings']
        out.append(f'static const LangLine Lang_{code}[] = {{')
        out += [f'\t{{ {cpp(en)}, {cpp(tr)} }},' for en, tr in rows.items()]
        out.append('};')
        face, charset = CRASH_FONTS.get(code, CRASH_FONT)
        tables.append(f'\t{{ "{code}", {lang["csf"]}, Lang_{code}, {len(rows)}, L"{face}", {charset} }},')
    out += ['static const LangTable LangTables[] = {', *tables, '};', '']
    write(dst, out)
    write(dst.with_name('CrashDialog.g.rc'), crash_dialogs())
    print(f'menu languages: {", ".join(languages())}')


# Lang.cpp's GameTextFixes: the game's own texts we shorten where they run past the observer cards.
# A card line has 107 px (x 31 to the frame at 138).
OBSERVER_CARD = 107
FIX_LINE = re.compile(r'\{\s*(\d+),\s*"(GUI:[^"]+)",\s*L"((?:[^"\\]|\\.)*)"\s*\}')


def game_text_fixes() -> list[tuple[int, str, str]]:
    code = (SRC / 'QoL' / 'Lang.cpp').read_text(encoding='utf-8')
    table = re.search(r'GameTextFixes\[\] = \{(.*?)\n\t\};', code, re.S)
    if not table:
        raise SystemExit('menu-lang: GameTextFixes not found in Lang.cpp')
    return [(int(m[1]), m[2], m[3].encode('ascii').decode('unicode_escape')) for m in FIX_LINE.finditer(table[1])]


# GameSpeedLabel.cpp's SpeedWords: short words for the Game Speed slider's value box where the game's own word
# is too wide. The box holds about 43 px of text.
SPEED_BOX = 43
SPEED_LINE = re.compile(r'\{\s*(\d+),\s*(\d),\s*L"((?:[^"\\]|\\.)*)"\s*\}')
SPEED_NAMES = ['TXT_SLOWEST', 'TXT_SLOWER', 'TXT_SLOW', 'TXT_MEDIUM', 'TXT_FAST', 'TXT_FASTER', 'TXT_FASTEST']
# The other languages' game files (docs/testing/running.md "Game languages"): csf number -> folder. Not there: only ours are measured.
GAME_LANGS = {2: 'german', 3: 'french', 8: 'koreana', 9: 'tchinese'}
LANG_GAMES = pathlib.Path('C:/BattleLab-lang')


def speed_words() -> dict[tuple[int, int], str]:
    code = (SRC / 'QoL' / 'GameSpeedLabel.cpp').read_text(encoding='utf-8')
    table = re.search(r'SpeedWords\[\] = \{(.*?)\n\t\};', code, re.S)
    if not table:
        raise SystemExit('menu-lang: SpeedWords not found in GameSpeedLabel.cpp')
    return {(int(m[1]), int(m[2])): m[3].encode('ascii').decode('unicode_escape') for m in SPEED_LINE.finditer(table[1])}


def csf_strings(path: pathlib.Path, labels: list[str]) -> dict[str, str]:
    """These labels' texts from a ra2md.csf inside a game folder's langmd.mix."""
    with tempfile.TemporaryDirectory() as tmp:
        dst = pathlib.Path(tmp) / 'ra2md.csf'
        subprocess.run([sys.executable, '-I', str(ROOT / 'scripts/mix.py'), 'extract', str(path), str(dst)],
                       check=True, capture_output=True)
        data = dst.read_bytes()
    count = struct.unpack_from('<I', data, 8)[0]
    pos, out = 24, {}
    for _ in range(count):
        strings, size = struct.unpack_from('<2I', data, pos + 4)
        name = data[pos + 12:pos + 12 + size].decode('latin-1').upper()
        pos += 12 + size
        for n in range(strings):
            extra = data[pos:pos + 4] == b'WRTS'
            size = struct.unpack_from('<I', data, pos + 4)[0]
            if n == 0 and name in labels:
                out[name] = bytes(b ^ 0xFF for b in data[pos + 8:pos + 8 + size * 2]).decode('utf-16-le')
            pos += 8 + size * 2
            if extra:
                pos += 4 + struct.unpack_from('<I', data, pos)[0]
    return out


def check_speed_words(measure) -> int:
    """Every word the Game Speed slider can show fits its box: ours, and the game's own where we have none."""
    words, bad, games = speed_words(), 0, 0
    for (csf, value), text in words.items():
        size = measure(text)
        if isinstance(size, str) or size > SPEED_BOX:
            print(f'FAIL speed word {csf} {value}: {size} px, has {SPEED_BOX}: {text!r}')
            bad += 1
    for csf, folder in GAME_LANGS.items():
        src = LANG_GAMES / folder / 'langmd.mix'
        if not src.exists():
            continue
        games += 1
        own = csf_strings(src / 'ra2md.csf', SPEED_NAMES)
        for value, label in enumerate(SPEED_NAMES):
            size = measure(own[label])
            if (csf, value) not in words and (isinstance(size, str) or size > SPEED_BOX):
                print(f'FAIL speed word {csf} {value}: the game\'s {own[label]!r} has {size} px, box {SPEED_BOX}: '
                      'needs a short word in GameSpeedLabel.cpp')
                bad += 1
    print(f'speed words: {len(words)} short words measured, the game\'s own in {games} language(s)')
    return bad


def check(only: list[str]) -> int:
    found = texts(only)
    wanted = {t for lines in found.values() for t in lines}
    everything = wanted if not only else {t for lines in texts([]).values() for t in lines}
    bad = 0
    measure, room = font(), limits()
    print('SKIP font: not checked (no dev copy of the game)' if not measure
          else f'font: {len(wanted & set(room))} of {len(wanted)} texts with a known width')
    # English, where the place's width is known (the other texts go in message boxes that wrap).
    for en in sorted(wanted & set(room)) if measure else ():
        size = measure(en)
        if isinstance(size, int) and size > room[en]:
            print(f'FAIL en {size} px, has {room[en]}: {en!r}')
            bad += 1
    for code, lang in languages().items():
        have = lang['strings']
        problems = [f'missing: {t!r}' for t in sorted(wanted - set(have))]
        problems += [f'not in the code any more: {t!r}' for t in sorted(set(have) - everything)]
        problems += [f'{{0}} parts differ: {en!r}' for en, tr in have.items()
                     if sorted(re.findall(r'\{\d\}', en)) != sorted(re.findall(r'\{\d\}', tr))]
        problems += [f'empty: {en!r}' for en, tr in have.items() if not tr.strip()]
        for en, tr in have.items() if measure else ():
            size = measure(tr)
            if isinstance(size, str):
                problems.append(f'letters the game font lacks: {size!r} in {tr!r}')
            elif size > room.get(en, MESSAGE_BOX):
                problems.append(f'{size} px, has {room.get(en, MESSAGE_BOX)}: {tr!r}')
        for p in problems:
            print(f'FAIL {code} {p}')
        bad += len(problems)
    fixes = game_text_fixes()
    for csf, label, text in fixes if measure else ():
        size = measure(text.replace('%s', '999'))
        if isinstance(size, str) or size > OBSERVER_CARD:
            print(f'FAIL game text {csf} {label}: {size} px with 999, has {OBSERVER_CARD}: {text!r}')
            bad += 1
    if measure:
        print(f'game texts: {len(fixes)} replacements measured')
        bad += check_speed_words(measure)
    print(f'{"FAIL" if bad else "PASS"} {len(wanted)} texts, {len(languages())} languages, {bad} problems')
    return 1 if bad else 0


def main() -> int:
    cmd, rest = (sys.argv[1] if len(sys.argv) > 1 else ''), sys.argv[2:]
    if cmd == 'header' and len(rest) == 1:
        header(pathlib.Path(rest[0]))
    elif cmd == 'list':
        print(json.dumps(texts(rest), ensure_ascii=False, indent=1))
    elif cmd == 'check':
        return check(rest)
    else:
        raise SystemExit(__doc__)
    return 0


if __name__ == '__main__':
    sys.exit(main())
