#!/usr/bin/env python3
"""Builds the Battlelab icon (board launcher-logo): mod/icon/battlelab-icon.js -> mod/icon/Battlelab.ico.

  python -I scripts/build-icon.py            # render with headless Chrome (or Edge), write the .ico and the 256 PNG
  python -I scripts/build-icon.py --sheet    # also save a contact sheet (tests/out/icon-sheet.png) to check by eye

The icon is the launcher's and the setup's only: build-launcher.ps1 / build-installer.ps1 embed it as icon 1, and it is
not in mod/files, so it never lands next to the game (which keeps its own icon). The drawing uses SVG filters, so it
needs a real browser. The .ico is committed; rerun this only after changing the drawing, then rebuild both programs.
"""
import base64, html, json, os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'scripts'))
BROWSERS = [r'C:\Program Files\Google\Chrome\Application\chrome.exe',
            r'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
            r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
            r'C:\Program Files\Microsoft\Edge\Application\msedge.exe']


def pack_ico(images):
    """[(size, png bytes)] -> .ico bytes; PNG entries (read by Windows Vista and later at every size)."""
    import struct
    images = sorted(images)
    head = struct.pack('<HHH', 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries, blobs = b'', b''
    for w, data in images:
        b = 0 if w == 256 else w
        entries += struct.pack('<BBBBHHII', b, b, 0, 0, 1, 32, len(data), offset + len(blobs))
        blobs += data
    return head + entries + blobs


def main():
    browser = next((b for b in BROWSERS if os.path.exists(b)), None)
    if not browser:
        sys.exit('no Chrome or Edge found (needed to render the SVG)')
    page = 'file:///' + os.path.join(ROOT, 'mod', 'icon', 'render.html').replace('\\', '/')
    common = [browser, '--headless=new', '--disable-gpu', '--allow-file-access-from-files', '--virtual-time-budget=8000']
    dom = subprocess.run(common + ['--dump-dom', page], capture_output=True, text=True, encoding='utf-8').stdout
    m = re.search(r'<pre id="png">(.*?)</pre>', dom, re.S)
    if not m or not m.group(1).strip():
        sys.exit('render page produced no PNGs')
    pngs = {int(k): base64.b64decode(v.split(',', 1)[1]) for k, v in json.loads(html.unescape(m.group(1))).items()}
    ico = os.path.join(ROOT, 'mod', 'icon', 'Battlelab.ico')
    with open(ico, 'wb') as f:
        f.write(pack_ico(list(pngs.items())))
    with open(os.path.join(ROOT, 'mod', 'icon', 'Battlelab-256.png'), 'wb') as f:
        f.write(pngs[256])
    print(f'wrote mod/icon/Battlelab.ico ({", ".join(str(s) for s in sorted(pngs))} px, {os.path.getsize(ico)} bytes)')
    if '--sheet' in sys.argv:
        out = os.path.join(ROOT, 'tests', 'out', 'icon-sheet.png')
        os.makedirs(os.path.dirname(out), exist_ok=True)
        subprocess.run(common + ['--hide-scrollbars', '--window-size=1100,560', f'--screenshot={out}', page], capture_output=True)
        print(f'wrote {out}')


if __name__ == '__main__':
    main()
