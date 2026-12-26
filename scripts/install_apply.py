#!/usr/bin/env python3
"""Battle Lab installer: the install step. Stdlib only.

Run by "Battle Lab Setup.exe" (mod/installer/installer.c) with the Python it carries, from the unpacked payload
(scripts/package-release.ps1 builds it):

  python -I install_apply.py --game "<the player's Yuri's Revenge folder>" --dest "<new Battle Lab folder>"
                             --payload "<unpacked payload>" [--preset classic|hybrid|modern] [--screen WxH]
  python -I install_apply.py check --game "<folder>"     # is this a usable Yuri's Revenge folder? (exit 0 = yes)
  ... --repair   (Setup's Repair / update) copies only game files that are missing or
                 changed, puts every Battle Lab file back, and keeps the player's controls choices (no --preset).

What it does, in order (the same result as scripts/setup.ps1 -Install -Apply, without the dev-only parts):
  1. checks the game folder (gamemd.exe of the 1.001 code layout, the YR MIX files),
  2. copies the game into --dest\\Game (the player's own install is only read, never changed); an earlier Battle Lab
     with everything at the top of --dest moves into Game first. The top of --dest keeps only Battle Lab.exe,
     "Repair or Uninstall.exe" (the setup writes it), BattleLabLauncher.ini, Licenses and Game,
  3. copies our engine files (payload/bin) and loose files (payload/mod/files) into Game, the launcher to the top
     and the licences to Licenses, writes Play.cmd; steps 4 to 7 all work in Game,
  4. builds our art from the player's own game files (makeart.py) and the game INIs from the player's MIX files
     (mix.py) merged with our overlays: no game file is in the installer,
  5. RA2MD.INI: our defaults on a first install (resolution from --screen), then the controls preset,
  6. hotkeys: our default keys where the player has none; KeyboardQoLDefaults.ini for Restore Defaults,
  7. cnc-ddraw settings (ddraw.ini).
Progress goes to stdout as lines the installer shows: "STEP <text>", "PROGRESS <done> <total>", "WARN <text>",
"ERROR <text>" (then exit 1), "DONE".
"""
import argparse, filecmp, importlib.util, os, shutil, stat, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
GAME_SWITCHES = '-HideVersionWarning=0.5.0.0-alpha2'   # same as scripts/setup.ps1 $GameSwitches
# The engine DLLs in a fixed order, as setup.ps1 writes it: the folder's own order
# differs between file systems, and it decides the hook order and so the layout of a save.
# setup.ps1's dev copy also loads CnCNet-Spawner.dll between them (tests start skirmishes from SPAWN.INI); the
# player package doesn't ship the spawner (players start from the main menu, where it does nothing they need), so
# it is left out here. test-installer.py checks every DLL named here
# is in the payload.
DLL_ORDER = '-i=Phobos.dll'   # no Ares.dll since 0.3.0
# Play.cmd starts gamemd.exe itself and our ddraw.dll places the hooks of the DLLs named
# in BATTLELAB_HOOK_DLLS (the same DLLs in the same order). The player package has no Syringe.exe since 0.3.0 (the
# dev copy keeps setup.ps1's Play-classic.cmd for the hook parity check).
HOOK_DLLS = ','.join(a[3:] for a in DLL_ORDER.split())
# Play.cmd's Wine line: the same DLLs mod/linux/play.sh overrides; setup.ps1
# writes the same line into the dev copy's Play.cmd.
PLAY_WINE = 'set "WINEDLLOVERRIDES=ddraw,wsock32=n,b;%WINEDLLOVERRIDES%"'
PRESETS_DIR = 'Keyboard Presets'   # KeyboardMenu.cpp PresetDir, launcher.c PresetDir
MAPS_DIR = 'Custom Maps'     # maps the player added or downloaded, and saved random maps (launcher.c MapsDir, CustomMaps.cpp)
MODES_DIR = 'Custom Modes'   # mode packs (*.blmode) the player added in the launcher's Modes page (launcher.c ModesDir)
# Keyboard Presets: the player's own presets in Battle Lab; a source game folder with one of its own (another modded
# copy) must not overwrite them on every repair or update.
SKIP_DIRS = {'savesdir', 'rmcache', 'debug', 'screenshots', 'saved games', 'zerotier', PRESETS_DIR.lower(), MAPS_DIR.lower(), MODES_DIR.lower()}
SKIP_FILES = {'steam_autocloud.vdf'}
# The player's own settings: never overwritten by the game's copy once Battle Lab has them (repair, reinstall,
# update). ddraw.ini too: an original folder with its own cnc-ddraw would otherwise replace Battle Lab's display
# settings on every repair and update.
PLAYER_FILES = {'ra2md.ini', 'keyboardmd.ini', 'ddraw.ini'}

# The Battle Lab folder's layout (the user's option B, 2026-12-01): the folder the player
# opens holds only the launcher, the setup's own copy, the launcher's settings, Licenses and Game; the game copy and
# every file that must sit next to gamemd.exe go in Game. GAME_DIR is that subfolder's name (installer.c and
# launcher.c use the same name).
GAME_DIR = 'Game'
LICENSES_DIR = 'Licenses'
TOP_NAMES = {'battle lab.exe', 'repair or uninstall.exe', 'battlelablauncher.ini', LICENSES_DIR.lower(), GAME_DIR.lower()}
TOP_FILES = {'battle lab.exe'}                                        # payload/bin files that go at the top
LICENSE_FILES = {'battle lab third-party licenses.txt'}   # payload files that go in Licenses
# Files an earlier Battle Lab shipped that this one doesn't (Ares and Syringe, and cnc-ddraw's config tool, up to
# 0.2.x). An update removes them from Game (and Licenses): nothing loads them any more (the fingerprint, ModVersion.cpp,
# no longer counts an Ares.dll on disk since 0.3.0; only a loaded one changes the hook list). An earlier Shaders folder
# stays: it is harmless, and a player may point ddraw.ini's shader= at one of its files.
OLD_GAME_FILES = ('Ares.dll', 'Ares.dll.inj', 'ares.mix', 'license_ares.txt', 'Syringe.exe', 'Play-classic.cmd',
                  'cnc-ddraw config.exe')
OLD_LICENSE_FILES = ('license_ares.txt',)

# Controls presets (the player picks one in the installer; every key stays a choice in
# QoL Settings afterwards). Read from mod/files/QoLPresets.ini, the same file the QoL Settings page's "Control style"
# drop-down reads in the game folder, so the two can't drift apart.
PRESET_NAMES = ('classic', 'hybrid', 'modern')


def load_presets(path):
    """{preset: {section: {key: value}}} from QoLPresets.ini (keys written Section.Key)."""
    presets, cur = {}, None
    for line in read_lines(path):
        line = line.strip()
        if not line or line.startswith(';'):
            continue
        m = HDR.match(line)
        if m:
            cur = presets.setdefault(m.group(1).strip().lower(), {})
            continue
        if cur is None or '=' not in line:
            continue
        key, value = (x.strip() for x in line.split('=', 1))
        if '.' in key:
            sec, k = key.split('.', 1)
            cur.setdefault(sec, {})[k] = value
    return presets


def say(kind, text=''):
    print(f'{kind} {text}'.rstrip(), flush=True)


def fail(text):
    # Setup reads one line per message: a reason that spans lines would show only its first
    say('ERROR', re.sub(r'\s*[\r\n]+\s*', ' ', str(text)).strip())
    sys.exit(1)


# ---------------------------------------------------------------- game folder check
def exe_layout_ok(exe):
    """Steam / EA / CD 1.001 gamemd.exe: same link timestamp and entry point (Phobos and Ares hook by address)."""
    with open(exe, 'rb') as f:
        b = f.read(4096)
    pe = struct.unpack_from('<I', b, 0x3C)[0]
    ts = struct.unpack_from('<I', b, pe + 8)[0]
    ep = struct.unpack_from('<I', b, pe + 24 + 16)[0] + 0x400000
    return ts == 0x3BDF544E and ep == 0x7CD80F


_MIX = None


def mixmod():
    """scripts/mix.py, loaded once (the stock file table, the archive reader)."""
    global _MIX
    if _MIX is None:
        spec = importlib.util.spec_from_file_location('mix', os.path.join(HERE, 'mix.py'))
        _MIX = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(_MIX)
    return _MIX


def check_game(game):
    """'' when `game` is a usable Yuri's Revenge folder, else the reason (for the player)."""
    if not game or not os.path.isdir(game):
        return "That folder doesn't exist."
    names = {n.lower() for n in os.listdir(game)}
    if 'gamemd.exe' not in names:
        if 'game.exe' in names or 'ra2.exe' in names:
            return "That's Red Alert 2 without Yuri's Revenge. Pick the folder that has gamemd.exe (Yuri's Revenge)."
        return "That folder has no gamemd.exe: it isn't a Yuri's Revenge folder."
    missing = mixmod().stock_report(game)[0]
    if missing:
        # A CD install can leave these on the disc, and installing again leaves them there again. The patch's own
        # expandmd01.mix may be missing as well: it is named once these are in.
        disc = [n for n in missing if n in mixmod().DISC_FILES]
        if disc and all(n in disc or n == 'expandmd01.mix' for n in missing):
            return ('Some game files are missing there (' + ', '.join(disc) + '). If you installed the game from CDs, copy them from '
                    "the Yuri's Revenge disc into that folder. Otherwise repair or reinstall the game. Then try again.")
        return 'Some game files are missing there (' + ', '.join(missing) + '). Repair or reinstall the game, then try again.'
    exe = next(os.path.join(game, n) for n in os.listdir(game) if n.lower() == 'gamemd.exe')
    try:
        if not exe_layout_ok(exe):
            return ("This Yuri's Revenge is a version Battle Lab can't run on (it needs the 1.001 game, as sold on "
                    "Steam and the EA app). Update the game, or use the Steam / EA app version.")
    except (OSError, struct.error):
        return "gamemd.exe there couldn't be read."
    return ''


def left_out(game):
    """Top-level files of the game folder Battle Lab doesn't copy or build from: other mods' archives (any .mix that
    isn't the stock game's) and loose INIs that would replace the game's rules (mix.MOD_INI). Names as on disk."""
    mix = mixmod()
    return sorted(n for n in os.listdir(game) if os.path.isfile(os.path.join(game, n))
                  and ((n.lower().endswith('.mix') and n.lower() not in mix.STOCK_MIXES) or mix.MOD_INI.match(n)))


def game_notes(game, optional=True):
    """The game page's warnings for a usable folder (check_game ''), one line each, and whether it looks modded:
    (lines, modded). Never a reason to refuse: a CD or Origin game can differ from the Steam sizes.
    optional=False leaves out the missing files the game starts without (an update says nothing about them)."""
    _, other, _, differs = mixmod().stock_report(game)
    extra = left_out(game)
    lines = []
    if other and optional:
        lines.append(f"Your game folder lacks some of the game's files ({', '.join(other)}). Battle Lab may still work "
                     'without them; if the game doesn\'t start, repair or reinstall the game.')
    if extra:
        lines.append(f"Files of another mod are in your game folder ({', '.join(extra)}). Battle Lab leaves them out "
                     'of its copy and uses the game\'s own files.')
    if differs:
        lines.append(f"Some game files differ from the Steam / EA app release ({', '.join(differs)}). If the game "
                     "doesn't start, use a clean install of the game.")
    return lines, bool(extra or differs)


# ---------------------------------------------------------------- INI helpers (scripts/setup.ps1 Merge-Ini / Add-DefaultHotkeys)
import re
HDR = re.compile(r'^\s*\[([^\]]+)\]\s*(;.*)?$')
KEYLINE = re.compile(r'^([^=]+?)\s*=\s*(.*?)\s*(;.*)?$')


def read_lines(path):
    if not os.path.exists(path):
        return []
    with open(path, 'r', encoding='latin-1', newline='') as f:   # every byte survives (game INIs are cp1252)
        # Line ends only: str.splitlines() also breaks at 0x85, 0x0B, 0x0C and 0x1C-0x1E, bytes that turn up inside
        # non-English values (0x85 is the cp1252 ellipsis and a trail byte in GBK, cp949 and Shift-JIS).
        text = f.read()
    lines = re.split(r'\r\n|\n|\r', text)
    if lines and lines[-1] == '':
        lines.pop()   # the file's last line end, as splitlines() had it
    return lines


def write_lines(path, lines):
    # Written next to the file, then swapped in: a Setup that is killed mid-write,
    # or a power cut, leaves the old file whole, never a truncated RA2MD.INI or KeyboardMD.ini.
    # A read-only file (a common way to keep settings) can't be swapped out: the mark goes for the swap and comes back.
    tmp = path + '.battlelab-tmp'
    read_only = os.path.isfile(path) and not os.stat(path).st_mode & stat.S_IWRITE
    try:
        with open(tmp, 'w', encoding='latin-1', newline='') as f:
            f.write('\r\n'.join(lines) + '\r\n')
            f.flush()
            os.fsync(f.fileno())
        if read_only:
            os.chmod(path, 0o666)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.remove(tmp)
        except OSError:
            pass
        raise
    finally:
        if read_only:
            os.chmod(path, 0o444)


def parse_overlay(path_or_dict):
    if isinstance(path_or_dict, dict):
        return path_or_dict
    want, section = {}, None
    for l in read_lines(path_or_dict):
        s = l.strip()
        if not s or s.startswith(';'):
            continue
        m = HDR.match(s)
        if m:
            section = m.group(1).strip()
            want.setdefault(section, {})
            continue
        m = KEYLINE.match(s)
        if section and m:
            want[section][m.group(1)] = m.group(2)
    return want


def merge_ini(target, overlay, add_only=False):
    """Sets / adds every key of `overlay` (a file or {section: {key: value}}) in `target`, keeping everything else.
    add_only: keys already in target keep their value (the player's settings)."""
    lines = read_lines(target)
    for sec, keys in parse_overlay(overlay).items():
        start = next((i for i, l in enumerate(lines) if HDR.match(l) and HDR.match(l).group(1).strip().lower() == sec.lower()), -1)
        if start < 0:
            if lines and lines[-1].strip():
                lines.append('')
            lines.append(f'[{sec}]')
            lines += [f'{k}={v}' for k, v in keys.items()]
            continue
        end = next((i for i in range(start + 1, len(lines)) if HDR.match(lines[i])), len(lines))
        for k, v in keys.items():
            kre = re.compile(r'^\s*' + re.escape(k) + r'\s*=', re.I)
            hit = next((i for i in range(start + 1, end) if kre.match(lines[i])), -1)
            if hit >= 0:
                if not add_only:
                    lines[hit] = f'{k}={v}'
                continue
            at = end
            while at > start + 1 and (not lines[at - 1].strip() or lines[at - 1].lstrip().startswith(';')):
                at -= 1
            lines.insert(at, f'{k}={v}')
            end += 1
    write_lines(target, lines)


# Keyboards of other countries: hotkeys go by the letter on the key, as in the original
# game, whose default keys are the same in every language edition. Letters, digits and F keys exist on every
# keyboard the game is translated for (Korean and Chinese keyboards are the US layout). Punctuation keys don't: French
# AZERTY has no "-" key of its own (it is Shift-less on the 6 key), so Zoom Out's Ctrl+- would never fire. A default
# key on punctuation the player's keyboard lacks goes to the key in the same place instead (Ctrl+")" next to "=").
# US scan code of each punctuation virtual key.
OEM_SCAN = {0xBA: 0x27, 0xBB: 0x0D, 0xBC: 0x33, 0xBD: 0x0C, 0xBE: 0x34, 0xBF: 0x35, 0xC0: 0x29,
            0xDB: 0x1A, 0xDC: 0x2B, 0xDD: 0x1B, 0xDE: 0x28}


def keyboard_layout():
    """(has_vk, vk_at_scan) for the player's keyboard layout (the one a new program starts with), or None."""
    try:
        import ctypes
        user32 = ctypes.WinDLL('user32')
        user32.GetKeyboardLayout.restype = ctypes.c_void_p
        user32.GetKeyboardLayout.argtypes = [ctypes.c_uint]
        user32.MapVirtualKeyExW.restype = ctypes.c_uint
        user32.MapVirtualKeyExW.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p]
        hkl = user32.GetKeyboardLayout(0)
        if not hkl:
            return None
        return (lambda vk: user32.MapVirtualKeyExW(vk, 0, hkl) != 0,     # MAPVK_VK_TO_VSC
                lambda sc: user32.MapVirtualKeyExW(sc, 1, hkl) & 0xFF)   # MAPVK_VSC_TO_VK
    except (OSError, AttributeError, ImportError):
        return None


def layout_remap(layout):
    """code -> code: a punctuation key the layout lacks becomes the layout's key in the same place (see OEM_SCAN)."""
    if not layout:
        return None
    has_vk, vk_at = layout

    def remap(code):
        vk = code & 0xFF
        if vk not in OEM_SCAN or has_vk(vk):
            return code
        alt = vk_at(OEM_SCAN[vk])
        return (code & ~0xFF) | alt if alt and alt != vk else code
    return remap


def add_default_hotkeys(target, defaults, override=False, remap=None):
    """Our default keys, only for commands the player hasn't bound and only on free keys (override: the mod's key
    wins over another command's, used for the Restore Defaults file). remap (layout_remap): keys the player's
    keyboard lacks move to the key in the same place, also where an earlier install wrote the key it lacks."""
    lines = read_lines(target)
    start = next((i for i, l in enumerate(lines) if l.strip().lower() == '[hotkey]'), -1)
    if start < 0:
        say('WARN', "Your keys file has no hotkey list, so Battle Lab's default keys weren't added.")
        return
    end = next((i for i in range(start + 1, len(lines)) if re.match(r'^\s*\[', lines[i])), len(lines))
    bound, used, where = set(), {}, {}
    for i in range(start + 1, end):
        m = re.match(r'^\s*([^=;]+?)\s*=\s*(\d+)', lines[i])
        if m:
            bound.add(m.group(1).lower())   # command names match ignoring case, as in setup.ps1
            where[m.group(1).lower()] = (i, int(m.group(2)))
            if int(m.group(2)):
                used[int(m.group(2))] = m.group(1)
    at = end
    while at > start + 1 and not lines[at - 1].strip():
        at -= 1
    for l in read_lines(defaults):
        m = re.match(r'^\s*([^=;\[]+?)\s*=\s*(\d+)', l)
        if not m:
            continue
        cmd, code = m.group(1), int(m.group(2))
        if remap and remap(code) != code:
            old, code = code, remap(code)
            i, have = where.get(cmd.lower(), (None, None))
            if have == old and code not in used:   # our earlier default on a key this keyboard lacks
                lines[i] = f'{cmd}={code}'
                used.pop(old, None)
                used[code] = cmd
                continue
        if cmd.lower() in bound:
            continue
        if code in used and override:
            other = used.pop(code)
            for i in range(start + 1, at):
                if re.match(r'^\s*' + re.escape(other) + r'\s*=', lines[i]):
                    lines[i] = f'{other}=0'
                    break
        if code in used:
            continue
        lines.insert(at, f'{cmd}={code}')
        at += 1
        used[code] = cmd
    write_lines(target, lines)


def pick_resolution(w, h):
    """scripts/pick-resolution.ps1 Select-GameResolution: whole-number scale so 1080 lines or more stay sharp."""
    scale = max(1, h // 1080)
    while scale > 1 and (w % scale or h % scale):
        scale -= 1
    w, h = w // scale, h // scale
    return (800, 600) if w < 800 or h < 600 else (w, h)


# ---------------------------------------------------------------- steps
def same_file(a, b):
    try:
        sa, sb = os.stat(a), os.stat(b)
    except OSError:
        return False
    return sa.st_size == sb.st_size and int(sa.st_mtime) == int(sb.st_mtime)


def is_same_path(a, b):
    """True when a and b are one file on disk (a junction, subst drive or 8.3 alias included)."""
    try:
        return os.path.samefile(a, b)
    except OSError:
        return False


def folders_overlap(a, b):
    """True when folder a and folder b are the same or one holds the other, compared by where they really are
    (os.path.realpath: junctions, subst drives and 8.3 aliases resolved), not by their path text.
   """
    ra, rb = (os.path.normcase(os.path.realpath(p)) for p in (a, b))
    if ra == rb or ra.startswith(rb.rstrip(os.sep) + os.sep) or rb.startswith(ra.rstrip(os.sep) + os.sep):
        return True
    return os.path.exists(a) and os.path.exists(b) and is_same_path(a, b)


def copy_file(src, out):
    """A plain read / write copy that keeps the file's time (repair compares it). Not shutil.copy2: Python 3.12 calls
    Windows' CopyFile2 there, which Wine doesn't have, and it also copies a
    read-only mark that would get in a later repair's way. Refuses to copy a file onto itself: opening the target
    'wb' would cut the source to 0 bytes."""
    if os.path.exists(out) and is_same_path(src, out):
        raise RuntimeError(f'refusing to copy {src} onto itself')
    try:
        o = open(out, 'wb')
    except PermissionError:   # read-only from an earlier install
        os.chmod(out, 0o666)
        o = open(out, 'wb')
    with open(src, 'rb') as i, o:
        while True:
            b = i.read(1 << 20)
            if not b:
                break
            o.write(b)
    st = os.stat(src)
    os.utime(out, ns=(st.st_atime_ns, st.st_mtime_ns))
    return out


def copy_game(game, dest, repair=False):
    files = []
    skip_top = {n.lower() for n in left_out(game)}   # other mods' archives and INIs
    for root, dirs, names in os.walk(game):
        dirs[:] = [d for d in dirs if d.lower() not in SKIP_DIRS]
        for n in names:
            if n.lower() in SKIP_FILES or n.lower().endswith('.log'):
                continue
            if root == game and n.lower() in skip_top:
                continue
            src = os.path.join(root, n)
            out = os.path.join(dest, os.path.relpath(src, game))
            # The same for saved games next to gamemd.exe (SAVE0001.SAV, the campaign's ALL01UMD.SAV): both games name
            # them alike, so the original's would replace what the player saved in Battle Lab. Custom maps (*.yrm, the
            # launcher's Maps page) and saved random maps (SAVE0001.SED) are the player's too: a source folder with one
            # of the same name never replaces it.
            if (n.lower() in PLAYER_FILES or player_file(n)) and root == game and os.path.exists(out):
                continue
            if repair and same_file(src, out):
                # gamemd.exe by its bytes: one an older Battle Lab re-branded (exe_brand.py, retired) comes back as
                # the player's own even if size and time happen to match
                if not (n.lower() == 'gamemd.exe' and root == game) or filecmp.cmp(src, out, shallow=False):
                    continue
            files.append(src)
    total = sum(os.path.getsize(f) for f in files) or 1
    done = 0
    say('PROGRESS', f'0 {total}')
    last = 0
    for f in files:
        rel = os.path.relpath(f, game)
        out = os.path.join(dest, rel)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        copy_file(f, out)
        done += os.path.getsize(f)
        if done - last > total // 200 or done == total:
            say('PROGRESS', f'{done} {total}')
            last = done
    return len(files)


def move_into(src, out, replace=True):
    """Moves src to out on the same drive (a rename: nothing is copied or deleted). A folder already at out gets
    src's contents merged into it; a file already at out is replaced by src (the older layout's copy is the live
    one), or with replace=False both stay where they are. Safe to run again after a stop half way."""
    if os.path.isdir(src) and not os.path.islink(src) and os.path.isdir(out):
        for n in os.listdir(src):
            move_into(os.path.join(src, n), os.path.join(out, n), replace)
        if not os.listdir(src):
            os.rmdir(src)
    elif replace or not os.path.lexists(out):
        if os.path.isfile(out):
            os.chmod(out, 0o666)
        os.replace(src, out)


# What only the older layout (everything next to Battle Lab.exe) has at the top: the game itself, its start file, and
# what Battle Lab up to 0.2.x shipped. Without one of these (or the shape an uninstall leaves, below) nothing at the
# top is moved, so a player's own folder or a saves backup there stays put.
OLD_LAYOUT_MARKERS = {'gamemd.exe', 'play.cmd'} | {n.lower() for n in OLD_GAME_FILES}
SETTINGS_NAMES = {'ra2md.ini', 'keyboardmd.ini'}
GAME_SEEDS = {'randmap.sed', 'lastmap.sed'}   # installer.c MapName


def player_file(n):
    """A file next to gamemd.exe that is the player's by its name: a saved game (*.sav), a custom map (*.yrm) or a random
    map saved with Save Map before 0.4.0 (SAVExxxx.SED), not the *.sed files the game writes as it works."""
    n = n.lower()
    return len(n) > 4 and n.endswith(('.sav', '.yrm', '.sed')) and n not in GAME_SEEDS


def kept_name(n):
    """What an uninstall keeps unless the player asks for everything to go (installer.c KeptName): saved games, screenshots,
    settings, key presets, custom maps (the Custom Maps folder, *.yrm and saved random maps in the game folder, and the list of the downloaded ones) and
    custom modes (the Custom Modes folder)."""
    n = n.lower()
    return n in {'saved games', 'screenshots', 'downloadedmaps.txt', PRESETS_DIR.lower(), MAPS_DIR.lower(), MODES_DIR.lower()} | SETTINGS_NAMES or player_file(n)


def needs_move(top):
    """True when the top of the Battle Lab folder holds an earlier layout to move into Game: one of its markers, or
    exactly what an uninstall of it kept (only kept names, at least one settings file; installer.c LeftByUninstall)
    while Game holds no game: an uninstall takes the game away, so next to one those files are the player's backup.
    Anything else at the top (a player's folder, a saves backup next to a current install) is left alone."""
    names = [n for n in os.listdir(top) if n.lower() not in TOP_NAMES]
    if not names:
        return False
    if any(n.lower() in OLD_LAYOUT_MARKERS for n in names):
        return True
    if os.path.exists(os.path.join(top, GAME_DIR, 'gamemd.exe')):
        return False
    return all(kept_name(n) for n in names) and any(n.lower() in SETTINGS_NAMES and os.path.isfile(os.path.join(top, n))
                                                   for n in names)


def move_to_game_folder(dest, game_dir):
    """An earlier Battle Lab (everything next to Battle Lab.exe), or what its uninstall kept (saves and settings at
    the top), moves into Game once: saves, settings, hotkeys and the game copy go along, so the repair after it
    only copies what changed. What needs_move goes by goes last (the settings files, then the layout's markers), so a
    move stopped half way is still found and finished by the next run. Without a marker, a file that Game already has
    is never replaced: the one at the top stays there."""
    old_layout = any(n.lower() in OLD_LAYOUT_MARKERS for n in os.listdir(dest))
    for n in sorted(os.listdir(dest), key=lambda n: (n.lower() in OLD_LAYOUT_MARKERS, n.lower() in SETTINGS_NAMES, n.lower())):
        if n.lower() in TOP_NAMES:
            continue
        os.makedirs(game_dir, exist_ok=True)
        move_into(os.path.join(dest, n), os.path.join(game_dir, n), replace=old_layout)


def run_py(script, *args):
    # UTF-8 both ways: a Battle Lab folder may have letters the system code page lacks, and a script that prints the
    # path would stop there (peer review of the languages, 2026-12-04)
    r = subprocess.run([sys.executable, '-I', '-X', 'utf8', os.path.join(HERE, script), *args], capture_output=True,
                       text=True, encoding='utf-8', errors='replace')
    if r.returncode:
        # A Python traceback's reason is its last line ("ValueError: ..."); the frames above it mean nothing to a
        # player
        lines = [l.strip() for l in (r.stderr or r.stdout or '').splitlines() if l.strip()]
        reason = lines[-1][-300:] if lines else f'exit code {r.returncode}'
        raise RuntimeError(f'{os.path.basename(script)} failed: {reason}')
    return r.stdout


def extract_base_from_mixes(game, names, out):
    """What mix.py extract-base writes for these names, from the MIX files alone. Battle Lab's own copy of the game has
    our merged INIs loose next to them, which extract-base would take for the base; they are only read past here,
    never moved or deleted, so an update that stops leaves them as they were."""
    mix = mixmod()
    for name in names:
        hits = mix.find_all(game, name)
        if hits:
            with open(os.path.join(out, name), 'wb') as f:
                f.write(hits[0].read(name))


ASIDE_DIR = 'Left out by Battle Lab'   # other mods' files moved out of Battle Lab's copy when the original is gone


def clean_copy(dest, from_copy, ours, game=None):
    """Repair / update: another mod's archives and INIs an earlier Battle Lab copied in (it copied the whole folder)
    leave the copy, so the game in it runs on the game's own files. One the original folder (`game`) still has is
    deleted (the original keeps its own); one it doesn't have (the player put it into Battle Lab's game, or the
    original is gone: from_copy) moves into ASIDE_DIR, which the game doesn't read. `ours`: INIs Battle Lab writes
    itself next, which stay."""
    gone = [n for n in left_out(dest) if n.lower() not in ours]
    kept = None if from_copy or not game else {n.lower() for n in os.listdir(game)}
    moved = []
    for n in gone:
        p = os.path.join(dest, n)
        os.chmod(p, 0o666)
        if from_copy or (kept is not None and n.lower() not in kept):
            os.makedirs(os.path.join(dest, ASIDE_DIR), exist_ok=True)
            os.replace(p, os.path.join(dest, ASIDE_DIR, n))
            moved.append(n)
        else:
            os.remove(p)
    if moved:
        # ASIDE_DIR's name spelled out: Setup translates a line with one part in it (lang.h TrLine)
        say('WARN', f"Files of another mod ({', '.join(moved)}) were moved out of Battle Lab's game into its folder "
                    '"Left out by Battle Lab". Battle Lab runs on the game\'s own files.')
    removed = [n for n in gone if n not in moved]
    if removed:
        say('INFO', f"removed other mods' files from the copy: {', '.join(removed)}")
    return gone


def repair_lacks(game, dest):
    """Stock files neither the original game folder nor Battle Lab's copy has: Repair can't put them back."""
    return [n for n in mixmod().stock_report(game)[1] if not os.path.exists(os.path.join(dest, n))]


def install(a):
    game, top, payload = os.path.abspath(a.game), os.path.abspath(a.dest), os.path.abspath(a.payload)
    why = check_game(game)
    if why:
        fail(why)
    # An update whose original game is gone (uninstalled from Steam, its drive unplugged) runs from Battle Lab's own
    # copy in Game: its MIX files are the game's, so the copy step is skipped and the base INIs come from its MIX files.
    real = lambda p: os.path.normcase(os.path.realpath(p))
    from_copy = a.repair and real(game) == real(os.path.join(top, GAME_DIR))
    if not from_copy:   # the game page showed them; the Done page lists them again (Repair skips that page). Battle
        for line in game_notes(game, not a.repair)[0]:   # Lab's own copy has our rulesmd.ini loose: no note on it
            say('WARN', line)
    if not from_copy and folders_overlap(game, top):
        fail('Pick a Battle Lab folder outside your game folder, and a game folder outside Battle Lab\'s: '
             'your game stays as it is.')
    a.made_dest = not os.path.exists(top)   # ours to take away again if the install fails
    os.makedirs(top, exist_ok=True)
    # Everything below works in Game; only the launcher and the licences go at the top. An earlier layout, or what
    # its uninstall kept, moves into Game; anything else at the top is the player's and stays (needs_move).
    dest = os.path.join(top, GAME_DIR)
    moving = needs_move(top)
    # A first install into a folder that was already there (empty, or with the player's own things): what it adds is
    # taken away again if it fails, so Setup still sees that folder as before and a retry installs into it. Not when
    # an earlier layout or an uninstall's kept saves moved into Game: those are the player's.
    if not a.repair and not a.made_dest and not moving and not os.path.exists(dest):
        a.made_in = set(os.listdir(top))
    if moving:
        say('STEP', 'Moving Battle Lab into its Game folder')
        move_to_game_folder(top, dest)
    os.makedirs(dest, exist_ok=True)

    say('STEP', 'Checking your game files' if a.repair else 'Copying your game')
    if a.repair:
        overlays = os.path.join(payload, 'mod', 'overlays')
        clean_copy(dest, from_copy, {n.lower() for n in os.listdir(overlays)} if os.path.isdir(overlays) else set(), game)
        lacking = repair_lacks(game, dest)
        if lacking and not from_copy:
            # Only files the game starts without (check_game refuses the folder for any other): the log, no warning
            say('INFO', f"not in the game folder either, so not put back: {', '.join(lacking)}")
    if from_copy:
        say('INFO', 'the original game folder is not there: updating from the game copy in Battle Lab')
    else:
        copy_game(game, dest, a.repair)

    say('STEP', 'Installing Battle Lab')
    binp = os.path.join(payload, 'bin')
    # The launcher goes in last, with the version file (end of install): it shows the version built into it, so a new
    # Battle Lab.exe on top of an update that stopped half way said "up to date" over old game files. Left until the
    # end, a stopped update keeps the old launcher, which still offers the update.
    last = []
    for root, dirs, names in os.walk(binp):
        for n in names:
            rel = os.path.relpath(os.path.join(root, n), binp)
            out = os.path.join(dest, rel)
            if rel.lower() in TOP_FILES:
                last.append((os.path.join(root, n), os.path.join(top, rel)))
                continue
            elif rel.lower() in LICENSE_FILES:
                out = os.path.join(top, LICENSES_DIR, rel)
            if rel.lower() == 'ddraw.ini' and os.path.exists(out):
                continue   # a reinstall keeps the player's display settings (merged below)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            copy_file(os.path.join(root, n), out)
    files = os.path.join(payload, 'mod', 'files')
    if os.path.isdir(files):
        for n in os.listdir(files):
            src = os.path.join(files, n)
            out = os.path.join(top, LICENSES_DIR, n) if n.lower() in LICENSE_FILES else os.path.join(dest, n)
            if os.path.isdir(src):
                shutil.copytree(src, out, dirs_exist_ok=True, copy_function=copy_file)
            else:
                os.makedirs(os.path.dirname(out), exist_ok=True)
                copy_file(src, out)
    # An earlier layout's licences and launcher came along into Game: their place is the top now.
    for n in os.listdir(dest):
        if n.lower() in LICENSE_FILES or n.lower() in TOP_FILES:
            os.remove(os.path.join(dest, n))
    for folder, names in ((dest, OLD_GAME_FILES), (os.path.join(top, LICENSES_DIR), OLD_LICENSE_FILES)):
        for n in names:
            if os.path.isfile(os.path.join(folder, n)):
                os.remove(os.path.join(folder, n))
                say('INFO', f'removed {n} (an earlier version needed it)')
    # PLAY_WINE: under Wine (Linux players run Setup and Battle Lab.exe there) the game must load our ddraw.dll, which
    # places the hooks, and our wsock32.dll, not Wine's builtins; Wine reads WINEDLLOVERRIDES from the environment a
    # program starts with, and Windows ignores it. The player's own overrides come after ours, so theirs still win.
    # Key presets (the game's Keyboard page, the launcher's KEYS page) are .ini files in this folder: made here so
    # the player can find it before saving the first one (setup.ps1 makes the dev copy's).
    os.makedirs(os.path.join(dest, PRESETS_DIR), exist_ok=True)
    with open(os.path.join(dest, 'Play.cmd'), 'w', encoding='ascii', newline='') as f:
        f.write(f'@echo off\r\ncd /d "%~dp0"\r\n{PLAY_WINE}\r\nset BATTLELAB_HOOK_DLLS={HOOK_DLLS}\r\n"%~dp0gamemd.exe" {GAME_SWITCHES} %*\r\n')
    # The copy's gamemd.exe stays exactly the player's own (its icon and name everywhere,
    # 2026-11-28 policy): copy_game puts back one an older Battle Lab re-branded. Battlelab.ico next to the game was
    # only for that branding and the game window; an older install's copy goes.
    old_ico = os.path.join(dest, 'Battlelab.ico')
    if os.path.isfile(old_ico):
        os.remove(old_ico)

    say('STEP', 'Building art and settings from your game files')
    run_py('makeart.py', '--out', dest, '--game', game)
    overlays = os.path.join(payload, 'mod', 'overlays')
    with tempfile.TemporaryDirectory() as tmp:
        names, ready = ('rulesmd.ini', 'artmd.ini', 'aimd.ini', 'thememd.ini'), []
        if from_copy:
            extract_base_from_mixes(game, names, tmp)
        else:
            run_py('mix.py', 'extract-base', '--game', game, '--out', tmp)
        for name in names:
            ov = os.path.join(overlays, name)
            if not os.path.exists(ov):
                continue
            base = os.path.join(tmp, name)
            if not os.path.exists(base):
                # Without rulesmd.ini the mod's rules are missing and the version check differs from friends': never
                # "done". The words are check_game's, so every language has them.
                if name == 'rulesmd.ini':
                    fail(f'Some game files are missing there ({name}). Repair or reinstall the game, then try again.')
                say('WARN', f"A game file ({name}) wasn't found, so Battle Lab's changes to it are missing. Repair or reinstall the game, then run Repair in the launcher.")
                continue
            merge_ini(base, ov)
            ready.append(name)
        for name in ready:   # only now, with all of them made: a stop before this leaves the old ones in place
            copy_file(os.path.join(tmp, name), os.path.join(dest, name))

    say('STEP', 'Applying your settings')
    ra2md = os.path.join(dest, 'RA2MD.INI')
    first = not any(HDR.match(l) and HDR.match(l).group(1).strip().lower() == 'phobos' for l in read_lines(ra2md))
    merge_ini(ra2md, os.path.join(overlays, 'RA2MD.ini'), add_only=not first)
    if first and a.screen:
        try:
            w, h = (int(x) for x in a.screen.lower().split('x'))
            gw, gh = pick_resolution(w, h)
            merge_ini(ra2md, {'Video': {'ScreenWidth': str(gw), 'ScreenHeight': str(gh)}})
        except ValueError:
            pass
    if not a.repair:   # a repair keeps the player's choices
        presets = load_presets(os.path.join(payload, 'mod', 'files', 'QoLPresets.ini'))
        if a.preset not in presets:
            fail(f'controls preset {a.preset} is missing from QoLPresets.ini')
        merge_ini(ra2md, presets[a.preset])

    # Restore Defaults on the QoL Settings page reads its [Phobos] defaults from this copy (setup.ps1 does the same).
    copy_file(os.path.join(overlays, 'RA2MD.ini'), os.path.join(dest, 'QoLDefaults.ini'))
    kb = os.path.join(dest, 'KeyboardMD.ini')
    remap = layout_remap(keyboard_layout())   # keys the player's keyboard lacks
    if not os.path.exists(kb):   # the game writes it on its first start; start from its own defaults instead
        try:
            run_py('mix.py', 'extract', os.path.join(game, 'langmd.mix', 'keyboardmd.ini'), kb)
        except RuntimeError:
            say('WARN', "Setup couldn't read the game's default keys. Battle Lab's default keys are added the next time you run Repair.")
    if os.path.exists(kb):
        add_default_hotkeys(kb, os.path.join(overlays, 'KeyboardMD.ini'), remap=remap)
    kbd = os.path.join(dest, 'KeyboardQoLDefaults.ini')
    try:
        run_py('mix.py', 'extract', os.path.join(game, 'langmd.mix', 'keyboardmd.ini'), kbd)
        add_default_hotkeys(kbd, os.path.join(overlays, 'KeyboardMD.ini'), override=True, remap=remap)
    except RuntimeError:
        say('WARN', "Restore Defaults on the Keyboard page won't work, because Setup couldn't read the game's default keys.")
    ddraw = os.path.join(dest, 'ddraw.ini')
    if os.path.exists(ddraw):
        merge_ini(ddraw, os.path.join(overlays, 'ddraw.ini'))
    for src, out in last:
        try:
            copy_file(src, out)
        except PermissionError:   # Setup asks for an open launcher to be closed before it starts: this one was opened since
            if not a.repair:
                raise
            fail("The launcher was opened during the update, so it couldn't be replaced. Close it, then run Repair from "
                 '"Repair or Uninstall.exe" in your Battle Lab folder (or Settings > Apps) to finish the update.')
    ver = os.path.join(payload, 'VERSION')
    if os.path.exists(ver):
        copy_file(ver, os.path.join(dest, 'Battle Lab version.txt'))
    say('DONE')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cmd', nargs='?', choices=['check', 'selftest'])
    ap.add_argument('--game')
    ap.add_argument('--dest')
    ap.add_argument('--payload', default=os.path.dirname(HERE))
    ap.add_argument('--preset', choices=PRESET_NAMES, default='hybrid')
    ap.add_argument('--screen', help='the monitor size, WxH (picks the game resolution on a first install)')
    ap.add_argument('--repair', action='store_true', help='repair / update an existing Battle Lab folder')
    a = ap.parse_args()
    if a.cmd == 'check':
        # Setup's game page (installer.c CheckGame): the reason, or OK then a line per warning and MODDED when the
        # folder looks like another mod's (Setup then offers a clean game it found, if any)
        why = check_game(a.game)
        print(why or 'OK')
        if not why:
            lines, modded = game_notes(a.game)
            for line in lines:
                print('WARN', line)
            if modded:
                print('MODDED')
        sys.exit(1 if why else 0)
    if a.cmd == 'selftest':
        assert pick_resolution(3840, 2160) == (1920, 1080) and pick_resolution(1024, 576) == (800, 600)
        assert pick_resolution(2560, 1440) == (2560, 1440) and pick_resolution(5120, 2160) == (2560, 1080)
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, 'a.ini')
            write_lines(p, ['[A] ;c', 'x=1', '', '; next', '[B]', 'y=2'])
            merge_ini(p, {'A': {'x': '5', 'z': '3'}, 'C': {'w': '1'}})
            assert read_lines(p) == ['[A] ;c', 'x=5', 'z=3', '', '; next', '[B]', 'y=2', '', '[C]', 'w=1'], read_lines(p)
            merge_ini(p, {'A': {'x': '9'}}, add_only=True)
            assert read_lines(p)[1] == 'x=5'
        print('selftest ok')
        return
    if not (a.game and a.dest):
        ap.error('--game and --dest are needed')
    a.made_dest, a.made_in = False, None

    def undo_first_install():
        """A failed first install leaves no half-made folder behind; True when it was one."""
        top = os.path.abspath(a.dest)
        if a.made_dest:
            shutil.rmtree(top, ignore_errors=True)
        elif a.made_in is not None and os.path.isdir(top):   # the folder was there: only what this install added goes
            for n in set(os.listdir(top)) - a.made_in:
                p = os.path.join(top, n)
                if os.path.isdir(p) and not os.path.islink(p):
                    shutil.rmtree(p, ignore_errors=True)
                else:
                    try:
                        os.remove(p)
                    except OSError:
                        pass
        else:
            return False
        return True

    try:
        install(a)
    except SystemExit as e:   # a reason install() gave itself (fail): the same clean-up
        if e.code:
            undo_first_install()
        raise
    except Exception as e:   # whatever it is, the player gets the reason, not a silent stop
        if undo_first_install():
            fail(f'Installation stopped and nothing was installed: {e}')
        # An update or repair that stopped half way leaves some new files and some old ones: say how to finish it.
        fail(f'Installation stopped: {e}. Battle Lab may be only partly updated: run Repair from '
             f'"Repair or Uninstall.exe" in your Battle Lab folder (or Settings > Apps) to finish it.')


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')   # how the setup reads it: a reason can name a folder with any letters
    main()
