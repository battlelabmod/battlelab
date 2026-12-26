#!/usr/bin/env python3
"""Build the Battle Lab website: src/site.html -> public/ (one real page per view, prerendered).

  python -I build.py           # preview build: every page says noindex (search engines skip it)
  python -I build.py --live    # launch build: indexable, robots.txt allows crawling
  python -I build.py --prelaunch   # launch build before the first release: as --live, but the Download page says
                                   # "Coming soon" and GitHub / GitHub Sponsors mentions are left out (data-gh / data-soon)
  python -I build.py --og      # also redraw public/og.png (the link-preview image) from src/og.html
  python -I build.py --no-placeholders   # fail while a page shows a placeholder or names a missing /media/ file (--live does too)
  python -I build.py --media DIR   # take the screenshots and loops from DIR instead of site/media (gitignored). In a
                                   # second git worktree with no site/media (the queue runner's lane folder), the main
                                   # folder's site/media is used by itself
  python -I build.py --missing FILE   # save the lines the language files (src/i18n) have no translation for

Each page gets its own title, description, canonical address, link-preview tags and structured data (schema.org),
then headless Chrome (or Edge) loads it with ?prerender and the finished HTML is saved, holding only that page's view.
So search engines read plain HTML with real links (/manual/display/), not one page that swaps views by script.
Writes public/sitemap.xml, robots.txt, 404.html and _headers too. Deploy with `wrangler deploy` (docs/WEBSITE.md); it
refuses a preview build (deploy_check.py), since the Worker serves the live site.
"""
import base64, copy, datetime, functools, hashlib, html, http.server, json, os, pathlib, re, shutil, subprocess, sys, tempfile, threading

HERE = pathlib.Path(__file__).resolve().parent
SRC, OUT = HERE / "src", HERE / "public"
WIPED = False  # main() has emptied OUT (run() then removes it on a failure)
MEDIA = HERE / "media"  # screenshots and loops: game captures, kept out of git (CLAUDE.md: no game assets); main() may
                        # point it elsewhere (media_dir)
SITE = "https://battlelab.games"
GAME = "Command & Conquer: Red Alert 2 – Yuri's Revenge"
DESC_HOME = ("Free quality-of-life mod for Command & Conquer: Red Alert 2 – Yuri's Revenge: smooth scrolling, 4K, "
             "new hotkeys and online play. Balance unchanged.")
BROWSERS = [r"C:\Program Files\Google\Chrome\Application\chrome.exe",
            r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
            r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
            r"C:\Program Files\Microsoft\Edge\Application\msedge.exe"]
# Media the pages still lack: site.html's media() shows a placeholder where an entry has no file yet. The literal
# "... placeholder" text keeps media()'s own source (also in the saved DOM) out of the count.
PLACEHOLDER = re.compile(r'<span class="media-tag">((?:Loop|Screenshot) placeholder)[^<]*</span>'
                         r'<span class="media-what">([^<]*)</span>')
# game screenshots and videos that exist per language as NAME-<code>.jpg (.webm, .mp4, .webp)
LANG_MEDIA = ("qol-menu", "friends-hub-cnc", "keyboard-page", "site-room-joiner-2", "site-room-chat-2", "manual-rejoin", "site-observer",
              "site-rallypoint-3", "manual-colors-cvd", "launcher", "setup-2", "manual-crash")
MEDIA_REF = re.compile(r'(?:src|href|poster)="/media/([\w.-]+)"')

# path, title, description, breadcrumb name (None = top level). Titles lead with what people search for.
PAGES = [
    ("/", "Battle Lab – Free Red Alert 2: Yuri's Revenge QoL Mod", DESC_HOME, None),
    ("/download/", "Download Battle Lab – Yuri's Revenge Mod for Windows and Linux",
     "Download Battle Lab, the free mod for Red Alert 2: Yuri's Revenge. One setup for Windows 10, 11 or Linux with "
     "Wine, for the Steam and EA app versions.", "Download"),
    ("/manual/", "Field Manual – Battle Lab's Features for Yuri's Revenge",
     "The Battle Lab Field Manual for Red Alert 2: Yuri's Revenge: install, display, controls, build queues, "
     "hotkeys, multiplayer and troubleshooting.", "Field Manual"),
    ("/about/", "About Battle Lab – A Fan-Made Command & Conquer Mod",
     "Why Battle Lab exists: modern RTS conveniences for Red Alert 2: Yuri's Revenge with the classic look and "
     "original balance. Free and open source.", "About"),
    ("/help/", "Help and FAQ – Battle Lab Yuri's Revenge Mod",
     "Answers about Battle Lab for Red Alert 2: Yuri's Revenge: game versions, Windows and Linux, the firewall "
     "prompt, online play, crashes and bug reports.", "Help"),
    ("/credits/", "Credits – Phobos, Ares, cnc-ddraw and the C&C Community | Battle Lab",
     "Battle Lab builds on the Command & Conquer modding community: Phobos, Ares, cnc-ddraw, ZeroTier, CnCNet and "
     "more. Every project and license it uses.", "Credits"),
    ("/support/", "Support Battle Lab – Free Red Alert 2 Mod",
     "Battle Lab is free, with every feature included. Support the Red Alert 2: Yuri's Revenge mod on Patreon or "
     "GitHub Sponsors, or by reporting bugs.", "Support"),
    # Guides (tickets site-guide-*): the game itself, for people who search for a fix rather than a mod.
    ("/yuris-revenge-windows-11/", "Run Red Alert 2 and Yuri's Revenge on Windows 11: Fixes",
     "Red Alert 2 or Yuri's Revenge won't start on Windows 11, or the screen stays black? Fixes for the Steam and "
     "EA app versions, with and without a mod.", "Windows 11 guide"),
    ("/yuris-revenge-widescreen/", "Red Alert 2 and Yuri's Revenge: Widescreen and 4K Guide",
     "How to set a widescreen or 4K resolution in Red Alert 2 and Yuri's Revenge: the INI settings, their limits, and "
     "sharp scaling with Battle Lab.", "Widescreen guide"),
    ("/play-yuris-revenge-online/", "Red Alert 2 and Yuri's Revenge Online: 3 Ways to Play",
     "CnCNet, Battle Lab and LAN compared: three ways to play Red Alert 2 and Yuri's Revenge online, who each one suits "
     "and what you need.", "Online guide"),
]
# Pre-launch builds (--prelaunch): no download and no public GitHub yet, so these pages say so in search results too.
PRELAUNCH_TEXT = {
    "/download/": ("Battle Lab – Yuri's Revenge Mod for Windows and Linux, Coming Soon",
                   "Battle Lab, the free mod for Red Alert 2: Yuri's Revenge, is almost ready for Windows 10, 11 and "
                   "Linux with Wine. Join the Discord to hear first."),
    "/support/": (None, "Battle Lab is free, with every feature included. Support the Red Alert 2: Yuri's Revenge mod "
                        "monthly on Patreon, or help by reporting bugs and sharing ideas."),
}
CHAPTERS = [
    ("getting-started", "Getting Started", "Install the Yuri's Revenge Mod on Windows 10, 11 or Linux | Battle Lab",
     "Install Battle Lab for Red Alert 2: Yuri's Revenge on Windows 10, 11 or Linux with Wine: first launch, "
     "controls presets and Quality of Life settings."),
    ("display", "Display", "Yuri's Revenge in 4K, Widescreen and Borderless | Battle Lab",
     "Run Red Alert 2: Yuri's Revenge in borderless fullscreen or a window, change resolution in a match and get "
     "sharp scaling on widescreen and 4K monitors."),
    ("controls", "Controls and Selection", "Yuri's Revenge Controls: Smooth Scrolling, Attack-Move, Select Army",
     "Modern RTS controls for Red Alert 2: Yuri's Revenge: smooth scrolling, attack-move, queued orders, select your "
     "army and box selection that skips miners."),
    ("building", "Building and Production", "Build Queues and Sidebar Hotkeys in Yuri's Revenge | Battle Lab",
     "Faster production in Red Alert 2: Yuri's Revenge: queue five at once, sidebar tab progress, idle harvester and "
     "factory keys and a superweapon bar."),
    ("battlefield", "Battlefield Information", "Health Bars, Pips and Colorblind-Friendly Colors in Yuri's Revenge",
     "Read the battlefield at a glance in Red Alert 2: Yuri's Revenge: health bars, bigger pips, defense range, "
     "colorblind-friendly colors and control groups."),
    ("hotkeys", "Settings and Hotkeys", "Yuri's Revenge Hotkeys and Key Bindings | Battle Lab",
     "The new hotkeys Battle Lab adds to Red Alert 2: Yuri's Revenge, how to change key bindings, and the QoL "
     "Settings page that switches each feature."),
    ("multiplayer", "Multiplayer", "Play Yuri's Revenge Online with Friends | Battle Lab",
     "Play Red Alert 2: Yuri's Revenge online with friends: Room Codes, ready checks, observers, rematch and rejoin. "
     "No server or account needed. LAN works too."),
    ("custom-maps-and-modes", "Custom Maps and Modes", "Custom Maps and Game Modes in Yuri's Revenge | Battle Lab",
     "Add custom maps and game modes to Red Alert 2: Yuri's Revenge with Battle Lab, play them in Skirmish and share "
     "them with friends in a game room."),
    ("accessibility", "Accessibility", "Accessibility Options for Yuri's Revenge | Battle Lab",
     "Make Red Alert 2: Yuri's Revenge easier to see and control: colorblind-friendly colors, readable text, health "
     "bars, rebindable keys and calmer camera."),
    ("streaming", "Streaming and Recording", "Stream Yuri's Revenge with OBS or Discord | Battle Lab",
     "Stream or record Red Alert 2: Yuri's Revenge with OBS or Discord: capture the game, send game sound only, and "
     "keep your Room Codes hidden on stream."),
    ("troubleshooting", "Troubleshooting", "Yuri's Revenge Mod Troubleshooting: Crashes and Connections | Battle Lab",
     "Fix common Battle Lab problems in Red Alert 2: Yuri's Revenge: crashes, version mismatches, connection trouble "
     "and the Windows SmartScreen warning."),
]
for cid, name, title, desc in CHAPTERS:
    PAGES.append((f"/manual/{cid}/", title, desc, name))
# Pages under a chapter (site.html SUB): parent id, id, breadcrumb name, title, description.
SUBPAGES = [
    ("multiplayer", "rally-point", "Rally Point", "Discord Join Buttons for Yuri's Revenge: Rally Point | Battle Lab",
     "Rally Point, Battle Lab's free Discord app, turns a Red Alert 2: Yuri's Revenge Room Code into a Join game "
     "button. Host with /host, join in one click."),
]
for parent, sid, name, title, desc in SUBPAGES:
    PAGES.append((f"/manual/{parent}/{sid}/", title, desc, name))

# Pages that moved: old address -> new one. build.py writes public/_redirects from it (Cloudflare answers 301, in every
# language; the browser keeps the #anchor), so links people saved or shared go on working. Never drop a line.
MOVED = {"/custom-maps-and-modes/": "/manual/custom-maps-and-modes/"}


# Translated pages: src/i18n/<code>.json holds one language. docs/WEBSITE.md "Languages".
EN_ONLY = ()  # pages not translated yet; every other page needs its "pages" entry in each language file
TR_PATHS = [p for p, *_ in PAGES if p not in EN_ONLY]
# The same in every language, so language files leave them out.
TR_KEEP = ["Battle Lab", "CnCNet", "SHA-256", "Discord", "GitHub", "Patreon", "GitHub Sponsors", "BattleLab-Setup.exe.sha256"]
EN = {"code": "en", "hreflang": "en", "name": "English", "langLabel": "Language", "og": "en_US"}


def opencc_dir():
    """tools/bin/opencc (tools/manifest.json sources "opencc", unpacked, gitignored); in a second git worktree that has
    none, the main folder's."""
    own = HERE.parent / "tools" / "bin" / "opencc"
    if own.is_dir():
        return own
    try:
        common = subprocess.run(["git", "-c", "safe.directory=*", "rev-parse", "--path-format=absolute",
                                 "--git-common-dir"], cwd=HERE, capture_output=True, text=True).stdout.strip()
    except OSError:
        common = ""
    main = pathlib.Path(common).parent / "tools" / "bin" / "opencc" if common else own
    if pathlib.Path(common).name == ".git" and main.is_dir():
        return main
    raise SystemExit(f"{own}: no OpenCC (tools/manifest.json sources \"opencc\"): it makes the Traditional Chinese pages")


@functools.cache
def derived_language(spec_file):
    """A language made from another language file when the site is built:
    src/i18n/derived/<code>.json names the source file ("from"), an OpenCC profile, its own header fields, the game files
    whose labels must come out exactly as the game shows them ("keep"), and fixes applied after the conversion."""
    spec = json.loads(spec_file.read_text(encoding="utf-8"))
    sys.path.insert(0, str(opencc_dir()))
    try:
        import opencc
    except ImportError as e:  # the pinned wheel is for CPython 3.13 on 64-bit Windows
        raise SystemExit(f"OpenCC in {opencc_dir()} doesn't load in this Python ({sys.version.split()[0]}): {e}. "
                         "It makes the Traditional Chinese pages (tools/manifest.json sources \"opencc\").")
    finally:
        sys.path.pop(0)
    conv, back = opencc.OpenCC(spec["opencc"]), opencc.OpenCC("t2s")
    src = json.loads((SRC / "i18n" / f"{spec['from']}.json").read_text(encoding="utf-8"))

    def values(o):
        if isinstance(o, str):
            yield o
        elif isinstance(o, dict):
            for v in o.values():
                yield from values(v)
        elif isinstance(o, list):
            for v in o:
                yield from values(v)
    text = "\n".join(values(src))
    fixes = {k: v for k, v in spec["fixes"].items() if not k.startswith("_")}
    for f in spec["keep"]:  # a game label quoted on the page: the conversion's own wording gives way to the game's
        for label in values(json.loads((HERE.parent / f).read_text(encoding="utf-8"))):
            if len(label) < 3:
                continue
            # zh.json quotes most labels exactly as the game shows them (Traditional), some in Simplified
            for quoted in {label, back.convert(label)}:
                if quoted in text and conv.convert(quoted) != label:
                    fixes[conv.convert(quoted)] = label
    # one pass, longest match first, so a fix's own output is never fixed again
    fix = re.compile("|".join(map(re.escape, sorted(fixes, key=len, reverse=True))))
    hits = dict.fromkeys(fixes, 0)

    def one(m):
        hits[m.group(0)] += 1
        return fixes[m.group(0)]

    def convert(o):
        if isinstance(o, str):
            o = fix.sub(one, conv.convert(o))
            # zh.json glosses a word with the game's label in brackets; converted, both halves can be the same word
            return re.sub(r"(「?)([\u4e00-\u9fff]{2,12})(」?)（\2）", r"\1\2\3", o)
        if isinstance(o, dict):
            return {k: convert(v) for k, v in o.items()}  # keys are English lines and page paths
        if isinstance(o, list):
            return [convert(v) for v in o]
        return o
    out = convert(src)
    done = "\n".join(values(out))
    left = [w for w in spec.get("mustNotContain", ()) if w in done]
    if left:
        raise SystemExit(f"{spec_file.name}: the converted text still has {left}: add a fix (or fix zh.json)")
    unused = [k for k, n in hits.items() if not n and spec["fixes"].get(k) != k]
    if unused:
        print(f"{spec_file.name}: fixes that matched nothing (zh.json changed?): {', '.join(map(ascii, unused))}")
    head = {k: spec[k] for k in ("order", "hreflang", "name", "og", "media")}
    return out | head | {"code": spec_file.stem}


def languages():
    """The language files, in the order the switch lists them: src/i18n/<code>.json, and the languages made from one of
    them (src/i18n/derived)."""
    langs = [json.loads(f.read_text(encoding="utf-8")) | {"code": f.stem} for f in (SRC / "i18n").glob("*.json")]
    langs += [copy.deepcopy(derived_language(f)) for f in sorted((SRC / "i18n" / "derived").glob("*.json"))]
    return sorted(langs, key=lambda l: l["order"])


def lang_path(code, path):
    return path if code == "en" else f"/{code}{path}"


def alternates(path, langs):
    """(hreflang, address) of a page in every language it exists in, English also as x-default."""
    if path not in TR_PATHS or not langs:
        return []
    return [(l["hreflang"], SITE + lang_path(l["code"], path)) for l in [EN] + langs] + [("x-default", SITE + path)]


# A globe in the line style of the site's icons: drawn in currentColor, so it takes the button's colour.
GLOBE = ('<svg class="globe" viewBox="0 0 24 24" width="16" height="16" aria-hidden="true" focusable="false">'
         '<g fill="none" stroke="currentColor" stroke-width="1.8"><circle cx="12" cy="12" r="9.2"/>'
         '<ellipse cx="12" cy="12" rx="4" ry="9.2"/><path d="M3 12h18M4.6 7h14.8M4.6 17h14.8"/></g></svg>')


def switch_label(lang):
    """The button's accessible name in that language: "Sprache: Deutsch"."""
    return f'{lang.get("langLabel", "Language")}: {lang["name"]}'


def lang_switch(path, here, langs):
    """The language list in the top bar. On a page that isn't translated the entries point at that language's home page
    (for a browser without scripts) and carry data-only, the "only in English" line: site.html's script then keeps the
    visitor on the page and remembers the choice."""
    if not langs:
        return ""
    items = []
    if path == "/404/":  # a missing address: every language leads to that language's home page, English too
        path = "/"
    for l in [EN] + langs:
        same = path in TR_PATHS
        cur = ' aria-current="true"' if l["code"] == here["code"] else ""
        only = f' data-only="{esc(l["only"])}"' if not same and l.get("only") else ""
        items.append(f'<li><a href="{lang_path(l["code"], path if same or l["code"] == "en" else "/")}" '
                     f'lang="{l["hreflang"]}" hreflang="{l["hreflang"]}"{cur}{only} data-label="{esc(switch_label(l))}">'
                     f'{esc(l["name"])}</a></li>')
    pages = "" if path in TR_PATHS else f' data-pages="{" ".join(TR_PATHS)}"'
    # The globe says "languages" to a visitor who can't read the button's word; screen
    # readers skip it and hear "Sprache: Deutsch" instead (the name stays in the label, as it is what they see).
    label = switch_label(here)
    return (f'<details class="lang" translate="no"{pages}><summary aria-label="{esc(label)}">{GLOBE}'
            f'<span>{esc(here["name"])}</span></summary><ul>' + "".join(items) +
            "</ul></details>")


def lite_script(template, strings):
    """A translated page's whole script: site.html's #keep parts, with the UI words translated."""
    body = "\n".join(re.findall(r"^//#keep\n(.*?)^//#end$", template, re.S | re.M))
    ui = re.search(r"^const UI = \{.*\};$", body, re.M).group(0)
    new = re.sub(r'"([^"]+)"', lambda m: json.dumps(strings.get(m.group(1), m.group(1)), ensure_ascii=False), ui)
    return "\n" + body.replace(ui, new)


def esc(s):
    return html.escape(s, quote=True)


PRELAUNCH = False  # set by main() from --prelaunch


def software(version):
    if PRELAUNCH:  # nothing to download and no public repository yet
        return {k: v for k, v in software_full(version).items() if k not in ("downloadUrl", "codeRepository")}
    return software_full(version)


def software_full(version):
    return {
        "@type": "SoftwareApplication", "@id": SITE + "/#software", "name": "Battle Lab", "url": SITE + "/",
        "description": DESC_HOME, "applicationCategory": "GameApplication", "applicationSubCategory": "Game mod",
        "operatingSystem": "Windows 10, Windows 11, Linux (Wine)", "softwareVersion": version,
        "softwareRequirements": GAME + ", version 1.001", "isAccessibleForFree": True,
        "offers": {"@type": "Offer", "price": "0", "priceCurrency": "USD"},
        "license": "https://www.gnu.org/licenses/gpl-3.0.html",
        "downloadUrl": "https://github.com/battlelabmod/battlelab/releases/latest/download/BattleLab-Setup.exe",
        "codeRepository": "https://github.com/battlelabmod/battlelab", "image": SITE + "/og.png",
        "keywords": "Yuri's Revenge mod, Red Alert 2 mod, Command and Conquer mod, C&C mod, RA2, YR, quality of life, "
                    "widescreen, 4K, hotkeys, online multiplayer",
        "isBasedOn": {"@type": "VideoGame", "name": GAME, "alternateName": ["Red Alert 2: Yuri's Revenge", "Yuri's Revenge", "RA2 YR"]
                      + [n for l in languages() for n in l["gameNames"]],
                      "gamePlatform": "PC"},
    }


def faq_page(faq):
    return {"@type": "FAQPage", "mainEntity": [
        {"@type": "Question", "name": q, "acceptedAnswer": {"@type": "Answer", "text": a}} for q, a in faq]}


def structured(path, crumb, faq, version, lang=EN):
    org = {"@type": "Organization", "@id": SITE + "/#org", "name": "Battle Lab", "url": SITE + "/",
           "logo": SITE + "/logo.png", "email": "contact@battlelab.games",
           # Pre-launch: the GitHub repo is still empty and Sponsors isn't approved, so neither is named yet.
           "sameAs": [u for u in ["https://github.com/battlelabmod/battlelab", "https://www.patreon.com/battlelabmod",
                                  "https://github.com/sponsors/battlelabmod", "https://discord.gg/TG6HVXkEpw"]
                      if not (PRELAUNCH and u.startswith("https://github.com/"))],
           "contactPoint": [
               {"@type": "ContactPoint", "contactType": "customer support", "email": "support@battlelab.games"},
               {"@type": "ContactPoint", "contactType": "press", "email": "press@battlelab.games"},
               {"@type": "ContactPoint", "contactType": "general", "email": "contact@battlelab.games"}]}
    graph = [{"@type": "WebSite", "@id": SITE + "/#website", "name": "Battle Lab", "url": SITE + "/",
              "inLanguage": [l["hreflang"] for l in [EN] + languages()], "publisher": {"@id": SITE + "/#org"}}, org]
    if path in ("/", "/download/"):
        sw = software(version)
        if lang is not EN:
            sw |= {"description": lang["pages"]["/"][1], "keywords": lang["keywords"]}
        graph.append(sw)
    if lang is not EN:
        graph.append({"@type": "WebPage", "url": SITE + lang_path(lang["code"], path), "inLanguage": lang["hreflang"],
                      "isPartOf": {"@id": SITE + "/#website"}, "name": lang["pages"][path][0]})
    if crumb:
        def at(n, p):  # the name and address in this language, where it has them
            return (lang.get("strings", {}).get(n, n), lang_path(lang["code"], p) if p in TR_PATHS else p)
        items = [at("Battle Lab", "/")]
        if path.startswith("/manual/") and path != "/manual/":
            items.append(at("Field Manual", "/manual/"))
            parts = path.strip("/").split("/")
            if len(parts) == 3:  # a page under a chapter: its chapter comes first
                items.append(at(next(n for c, n, *_ in CHAPTERS if c == parts[1]), f"/manual/{parts[1]}/"))
        items.append(at(crumb, path))
        graph.append({"@type": "BreadcrumbList", "itemListElement": [
            {"@type": "ListItem", "position": i + 1, "name": n, "item": SITE + p} for i, (n, p) in enumerate(items)]})
    if path == "/help/" and faq and lang is EN:  # a translated page gets its own from the finished text (main)
        graph.append(faq_page(faq))
    data = json.dumps({"@context": "https://schema.org", "@graph": graph}, ensure_ascii=False, indent=1)
    return '<script type="application/ld+json">\n' + data.replace("</", "<\\/") + "\n</script>"


def head(path, title, desc, crumb, faq, version, live, noindex=False, lang=EN, langs=()):
    url = SITE + lang_path(lang["code"], path)
    alts = [] if noindex else alternates(path, list(langs))
    tags = [f"<title>{esc(title)}</title>", f'<meta name="description" content="{esc(desc)}">']
    if noindex or not live:
        tags.append('<meta name="robots" content="noindex, nofollow">')
    tags += [
        "" if noindex else f'<link rel="canonical" href="{url}">',
        *[f'<link rel="alternate" hreflang="{h}" href="{u}">' for h, u in alts],
        # Google ignores this tag; Yandex and some Asian engines may still read it.
        f'<meta name="keywords" content="{esc(lang["keywords"])}">' if lang is not EN else "",
        '<link rel="icon" type="image/png" href="/favicon.png">',
        '<link rel="apple-touch-icon" href="/apple-touch-icon.png">',
        '<link rel="sitemap" type="application/xml" href="/sitemap.xml">',
        '<meta name="theme-color" content="#070404">',
        '<meta property="og:type" content="website">', '<meta property="og:site_name" content="Battle Lab">',
        f'<meta property="og:locale" content="{lang["og"]}">',
        *[f'<meta property="og:locale:alternate" content="{l["og"]}">' for l in [EN, *langs] if alts and l["code"] != lang["code"]],
        f'<meta property="og:title" content="{esc(title)}">', f'<meta property="og:description" content="{esc(desc)}">',
        "" if noindex else f'<meta property="og:url" content="{url}">', f'<meta property="og:image" content="{SITE}/og.png">',
        '<meta property="og:image:width" content="1200">', '<meta property="og:image:height" content="630">',
        '<meta property="og:image:alt" content="%s">' % esc(lang.get("ogAlt", "Battle Lab: a free quality-of-life mod for Red Alert 2: Yuri's Revenge")),
        '<meta name="twitter:card" content="summary_large_image">',
        f'<meta name="twitter:title" content="{esc(title)}">', f'<meta name="twitter:description" content="{esc(desc)}">',
        f'<meta name="twitter:image" content="{SITE}/og.png">',
        structured(path, crumb, faq, version, lang),
    ]
    return "\n".join(t for t in tags if t)


def not_found_page(home, lang):
    """A language's 404 page (<code>/404.html): its finished home page with the notice above it, noindex, and no
    canonical, alternate or og:url lines. The text is the language file's "notFound"."""
    nf, code = lang["notFound"], lang["code"]
    for pat in (r'<link rel="canonical"[^>]*>\n?', r'<link rel="alternate" hreflang[^>]*>\n?', r'<meta property="og:url"[^>]*>\n?'):
        home = re.sub(pat, "", home)
    home = re.sub(r"<title>.*?</title>", lambda m: f"<title>{esc(nf['title'])}</title>", home, count=1, flags=re.S)
    home = re.sub(r'(<meta (?:property="og:title"|name="twitter:title") content=")[^"]*"',
                  lambda m: m.group(1) + esc(nf["title"]) + '"', home)
    if '<meta name="robots"' not in home:
        home = re.sub(r'(<meta name="description"[^>]*>)', r'\1\n<meta name="robots" content="noindex, nofollow">', home, count=1)
    text = nf["text"].format(home=f'<a href="/{code}/">{esc(nf["home"])}</a>',
                             manual=f'<a href="/{code}/manual/">{esc(nf["manual"])}</a>')
    notice = ('<div class="wrap" role="status" style="display:grid;gap:8px;padding-block:28px 30px">'
              f'<p class="eyebrow">{esc(nf["eyebrow"])}</p><p class="lede">{text}</p></div>')
    home, n = re.subn(r"(<main)([^>]*>)", lambda m: m.group(1) + " data-notfound" + m.group(2) + notice, home, count=1)
    if n != 1:
        raise SystemExit(f"{code}: no <main> for the 404 page")
    return home


def find_repo():
    """The mod's repo: the site's parent once it lives in site/, else the dev checkout (staging, 2026-11-30)."""
    for r in (HERE.parent, pathlib.Path(r"C:\Games\Battle Lab\Mod")):
        if (r / "mod" / "VERSION").exists():
            return r
    raise SystemExit("can't find mod/VERSION")


def exe_file_version(data):
    """The FileVersion string of a Windows exe's version resource (build-installer.ps1 writes mod/VERSION there), or
    None. Read from the bytes, so it works on any OS: the UTF-16 key "FileVersion", padding to 4 bytes, the value."""
    key = "FileVersion\0".encode("utf-16-le")
    at = data.find(key)
    if at < 0:
        return None
    at += len(key)
    at += (-at) % 4
    end = at
    while end + 1 < len(data) and data[end:end + 2] != b"\0\0" and end - at < 128:
        end += 2
    try:
        return data[at:end].decode("utf-16-le").strip() or None
    except UnicodeDecodeError:
        return None


def setup_problems(exe, sha, version):
    """Why dist/'s setup can't go on the Download page as this version: its
    .sha256 must be the exe's own hash and the exe must be built for mod/VERSION. An empty list = fine."""
    data = exe.read_bytes()
    problems = []
    real = hashlib.sha256(data).hexdigest()
    if real != sha:
        problems.append(f"{exe.name}.sha256 says {sha[:12]}..., the file itself hashes to {real[:12]}... (run package-release.ps1 again)")
    built = exe_file_version(data)
    if built != version:
        problems.append(f"{exe.name} was built for version {built!r}, mod/VERSION is {version!r} (run build-installer.ps1 and package-release.ps1 again)")
    return problems


def release_facts(live):
    """Version from mod/VERSION; size, date and SHA-256 from dist/ (package-release.ps1 output).

    A --live build refuses to run without a dist/ setup built from this version whose .sha256 is its own hash, so the
    Download page never shows a stale checksum. Preview builds show what dist/
    holds, with a warning when it would be refused, or placeholders. Not checked: that dist/ holds the same file as
    the published GitHub release (the build downloads nothing); package-release refuses an unsigned or stale setup.
    """
    repo = find_repo()
    version = (repo / "mod" / "VERSION").read_text(encoding="utf-8").strip()
    exe, sha_file = repo / "dist" / "BattleLab-Setup.exe", repo / "dist" / "BattleLab-Setup.exe.sha256"
    if exe.exists() and sha_file.exists():
        sha = (sha_file.read_text(encoding="utf-8").split() or [""])[0].lower()
        if not re.fullmatch(r"[0-9a-f]{64}", sha):
            raise SystemExit(f"{sha_file}: not a SHA-256")
        problems = setup_problems(exe, sha, version)
        if problems and live:
            raise SystemExit("--live refuses dist/'s setup: " + "; ".join(problems))
        for why in problems:
            print(f"warning: {why} (a --live build would refuse)")
        size = f"{exe.stat().st_size / 1e6:.0f} MB"
        released = datetime.date.fromtimestamp(exe.stat().st_mtime).strftime("%B %-d, %Y" if os.name != "nt" else "%B %#d, %Y")
    elif live:
        raise SystemExit("--live needs dist/BattleLab-Setup.exe and its .sha256 (run package-release.ps1 first)")
    else:
        sha, size, released = "checksum of the release file appears here", "about 27 MB", "date to come"
    return {"@VERSION@": version, "@SHA256@": sha, "@SIZE@": size, "@RELEASED@": released}


def whats_new(changelog, version):
    """The Download page's "What's new": (version, [lines]) of the newest CHANGELOG section with Highlights that is not
    newer than mod/VERSION. A fix release without Highlights keeps showing the last big one, under that one's number."""
    number = lambda v: tuple(int(n) for n in v.split("."))
    for m in re.finditer(r"(?ms)^## (\d+\.\d+\.\d+)\b.*?(?=^## |\Z)", changelog.replace("\r\n", "\n")):
        high = re.search(r"(?ms)^### Highlights$(.*?)(?=^### |\Z)", m.group(0))
        lines = re.findall(r"(?m)^- (.+?)\s*$", high.group(1)) if high else []
        if lines and number(m.group(1)) <= number(version):
            return m.group(1), lines
    raise SystemExit("CHANGELOG.md: no section with Highlights up to this version (the Download page's What's new)")


def media_dir(argv):
    """(folder, why): --media DIR; else site/media; else, in a second git worktree (it has no site/media: gitignored),
    the main folder's site/media. why is None for plain site/media."""
    if "--media" in argv:
        i = argv.index("--media")
        if i + 1 >= len(argv):
            raise SystemExit("--media needs a folder")
        d = pathlib.Path(argv[i + 1]).resolve()
        if not d.is_dir():
            raise SystemExit(f"--media {d}: no such folder")
        return d, "--media"
    if MEDIA.exists():
        return MEDIA, None
    try:
        common = subprocess.run(["git", "-c", "safe.directory=*", "rev-parse", "--path-format=absolute",
                                 "--git-common-dir"], cwd=HERE, capture_output=True, text=True).stdout.strip()
    except OSError:
        common = ""
    if common and pathlib.Path(common).name == ".git":
        main = pathlib.Path(common).parent / HERE.name / "media"
        if main.resolve() != MEDIA.resolve() and main.is_dir():
            return main, "the main folder's: this is a second worktree with no site/media"
    return MEDIA, None


def text_of(fragment):
    return re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]+>", "", fragment))).strip()


def strip_comments(dom):
    """Drop the source's notes from a published page: HTML comments, CSS /* */ comments and whole-line // comments in
    scripts. They are for whoever edits site.html, not for visitors. Chrome's --dump-dom already starts with a doctype."""
    def script(m):
        body = re.sub(r"/\*.*?\*/", "", m.group(2), flags=re.S)
        body = "\n".join(l for l in body.split("\n") if not l.lstrip().startswith("//"))
        return m.group(1) + body + m.group(3)
    def style(m):
        return m.group(1) + re.sub(r"/\*.*?\*/", "", m.group(2), flags=re.S) + m.group(3)
    dom = re.sub(r"(<script\b[^>]*>)(.*?)(</script>)", script, dom, flags=re.S)
    dom = re.sub(r"(<style\b[^>]*>)(.*?)(</style>)", style, dom, flags=re.S)
    dom = re.sub(r"<!--.*?-->", "", dom, flags=re.S)
    return dom if dom.lstrip().lower().startswith("<!doctype") else "<!doctype html>\n" + dom


def browser():
    for b in BROWSERS:
        if os.path.exists(b):
            return b
    raise SystemExit("needs Chrome or Edge")


def serve(root):
    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):
            pass
    handler = functools.partial(Quiet, directory=str(root))
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def chrome(args, profile):
    cmd = [browser(), "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
           "--disable-extensions", f"--user-data-dir={profile}"] + args
    return subprocess.run(cmd, capture_output=True, timeout=120)


def main():
    global PRELAUNCH, MEDIA, WIPED
    PRELAUNCH = "--prelaunch" in sys.argv
    MEDIA, why = media_dir(sys.argv)
    if why:
        print(f"media: {MEDIA} ({why})")
    live, redraw_og = "--live" in sys.argv or PRELAUNCH, "--og" in sys.argv
    strict = live or "--no-placeholders" in sys.argv
    left_media, missing, untranslated = {}, set(), {}
    template = (SRC / "site.html").read_text(encoding="utf-8")
    if PRELAUNCH:
        # The page script reads this: it drops [data-gh] (GitHub, Sponsors, release details) and shows [data-soon].
        if template.count('<html lang="en">') != 1:
            raise SystemExit("site.html: can't find <html lang=\"en\"> for the prelaunch flag")
        template = template.replace('<html lang="en">', '<html lang="en" data-prelaunch>')
    facts = release_facts(live and not PRELAUNCH)
    news_version, news = whats_new((find_repo() / "CHANGELOG.md").read_text(encoding="utf-8"), facts["@VERSION@"])
    facts["@NEWSVERSION@"] = news_version
    if template.count("@NEWS@") != 1:
        raise SystemExit("site.html: expected one @NEWS@ (the Download page's What's new list)")
    template = template.replace("@NEWS@", "\n".join(f"          <li>{html.escape(line, quote=False)}</li>" for line in news))
    def fill(text, lang=EN):
        """Release facts into the finished page: after the prerender, so translations name @VERSION@, not a number."""
        for token, value in facts.items():
            if token == "@RELEASED@" and lang is not EN:
                try:  # no English month names on a translated page
                    value = datetime.datetime.strptime(value, "%B %d, %Y").date().isoformat()
                except ValueError:
                    pass
            text = text.replace(token, html.escape(value))
        return text
    langs = languages()
    left = re.findall(r"@[A-Z0-9]+@", fill(template))
    if left:
        raise SystemExit(f"unfilled tokens in site.html: {sorted(set(left))}")
    version = facts["@VERSION@"]
    # FAQ structured data: the Help page's questions only (the Support page has its own .qa blocks).
    help_view = re.search(r'<div data-view="help".*?(?=<div data-view="|<footer)', template, re.S).group(0)
    # The FAQ data must say what the page shows: the page script drops [data-gh] or [data-soon] parts (inline spans).
    help_view = re.sub(r'<span data-gh>[^<]*(?:<a[^>]*>[^<]*</a>[^<]*)*</span>' if PRELAUNCH
                       else r'<span data-soon hidden>[^<]*(?:<a[^>]*>[^<]*</a>[^<]*)*</span>', "", help_view)
    help_view = fill(help_view)
    def questions(view):
        return [(text_of(q), text_of(a)) for q, a in
                re.findall(r'<div class="qa"><h3>(.*?)</h3><p class="muted">(.*?)</p></div>', view, re.S)]
    faq = questions(help_view)

    # fonts.css is cached for a year (immutable), so its link carries a hash of its contents: an edit gets a new address.
    fonts_ver = hashlib.sha256((SRC / "static" / "fonts" / "fonts.css").read_bytes()).hexdigest()[:10]
    if template.count('href="/fonts/fonts.css"') != 1:
        raise SystemExit("site.html: expected one /fonts/fonts.css link")
    template = template.replace('href="/fonts/fonts.css"', f'href="/fonts/fonts.css?v={fonts_ver}"')
    WIPED = True  # from here on a failure leaves public/ half built: run() removes it
    if OUT.exists():
        shutil.rmtree(OUT)
    shutil.copytree(SRC / "static", OUT)
    if MEDIA.exists():
        shutil.copytree(MEDIA, OUT / "media")
    work = pathlib.Path(tempfile.mkdtemp(prefix="blsite-"))
    profile = pathlib.Path(tempfile.mkdtemp(prefix="blchrome-"))
    srv = None
    try:
        shutil.copytree(SRC / "static", work, dirs_exist_ok=True)
        if MEDIA.exists():
            shutil.copytree(MEDIA, work / "media", dirs_exist_ok=True)
        pages = [(p, (PRELAUNCH and PRELAUNCH_TEXT.get(p, (None,))[0]) or t,
                  (PRELAUNCH and PRELAUNCH_TEXT.get(p, (None, None))[1]) or d, c) for p, t, d, c in PAGES]
        pages += [("/404/", "Page not found | Battle Lab", DESC_HOME, None)]
        for path, title, desc, crumb in pages:
            page = template.replace("<!--PAGE-HEAD-->", head(path, title, desc, crumb, faq, version, live,
                                                              noindex=path == "/404/", langs=langs))
            page = page.replace("<!--LANGS-->", lang_switch(path, EN, langs))
            (work / path.strip("/")).mkdir(parents=True, exist_ok=True)
            (work / path.strip("/") / "index.html").write_text(page, encoding="utf-8")
        shutil.copy(SRC / "i18n" / "translate.js", work / "_translate.js")
        crumbs = {p: c for p, _, _, c in PAGES}
        for lang in langs:
            for path in TR_PATHS:
                title, desc = (PRELAUNCH and lang["pages"].get(path + "#soon")) or lang["pages"][path]
                page = template.replace('<html lang="en"', f'<html lang="{lang["hreflang"]}" data-tr', 1)
                page = page.replace("<!--PAGE-HEAD-->", head(path, title, desc, crumbs[path], faq, version, live,
                                                             lang=lang, langs=langs))
                page = page.replace("<!--LANGS-->", lang_switch(path, lang, langs))
                data = json.dumps({"strings": lang["strings"], "keep": TR_KEEP, "base": "/" + lang["code"],
                                   "pages": TR_PATHS}, ensure_ascii=False).replace("<", "\\u003c")
                page = page.replace("</body>", f'<script id="tr-data">window.__TR = {data}</script>'
                                               '<script id="tr-run" src="/_translate.js"></script></body>')
                d = work / lang["code"] / path.strip("/")
                d.mkdir(parents=True, exist_ok=True)
                (d / "index.html").write_text(page, encoding="utf-8")
        srv = serve(work)
        base = f"http://127.0.0.1:{srv.server_address[1]}"
        for path, title, desc, crumb in pages:
            r = chrome(["--virtual-time-budget=3000", "--dump-dom", base + path + "?prerender"], profile)
            dom = fill(r.stdout.decode("utf-8"))
            if "<title>" not in dom or 'data-view="' not in dom:
                raise SystemExit(f"prerender failed for {path}: {r.stderr.decode(errors='replace')[-400:]}")
            views = re.findall(r'data-view="([\w-]+)"', dom)
            if len(views) != 1:
                raise SystemExit(f"{path}: expected one view, got {views}")
            if path != "/404/":  # 404 is a copy of home: don't count it twice
                for kind, what in PLACEHOLDER.findall(dom):
                    left_media.setdefault((kind, html.unescape(what)), []).append(path)
                missing.update(m for m in MEDIA_REF.findall(dom) if not (MEDIA / m).exists())
            if path == "/404/":
                dom = dom.replace('<main', '<main data-notfound', 1)
                # The home view keeps its own h1; the notice is a status line above it, not a second h1.
                dom = re.sub(r'(<main[^>]*>)', r'\1<div class="wrap" role="status" style="display:grid;gap:8px;padding-block:28px 30px">'
                             r'<p class="eyebrow">Page not found</p>'
                             r'<p class="lede">That page doesn&#39;t exist. The home page is below, or try the '
                             r'<a href="/manual/">Field Manual</a>.</p></div>', dom, count=1)
                (OUT / "404.html").write_text(strip_comments(dom), encoding="utf-8", newline="\n")
                continue
            dest = OUT / path.strip("/") / "index.html" if path != "/" else OUT / "index.html"
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_text(strip_comments(dom), encoding="utf-8", newline="\n")
            print(f"{path:32} {views[0]:9} {len(dom) // 1024:4} KB  {title}")
        for lang in langs:
            lite = lite_script(template, lang["strings"])
            for path in TR_PATHS:
                r = chrome(["--virtual-time-budget=3000", "--dump-dom", base + lang_path(lang["code"], path) + "?prerender"], profile)
                dom = r.stdout.decode("utf-8")
                report = re.search(r'<script type="application/json" id="tr-report">(.*?)</script>', dom, re.S)
                if not report:
                    raise SystemExit(f"translation failed for {lang['code']} {path}: {r.stderr.decode(errors='replace')[-400:]}")
                for kind, keys in json.loads(report.group(1)).items():
                    untranslated.setdefault(lang["code"], {}).setdefault(kind, {}).update(dict.fromkeys(keys, ""))
                dom = re.sub(r'<script[^>]* id="tr-report">.*?</script>|<script id="tr-(?:data|run)".*?</script>', "", dom, flags=re.S)
                if path == "/help/":  # the FAQ data says what the translated page says
                    qa = questions(fill(dom, lang))
                    if len(qa) != len(faq):
                        raise SystemExit(f"{lang['code']} /help/: {len(qa)} questions, English has {len(faq)}")
                    data = json.dumps({"@context": "https://schema.org", "inLanguage": lang["hreflang"]} | faq_page(qa),
                                      ensure_ascii=False, indent=1).replace("</", "<\\/")
                    dom = dom.replace("</head>", f'<script type="application/ld+json">\n{data}\n</script></head>', 1)
                mc = lang.get("media", lang["code"])  # a derived language may share its source's pictures
                for m in LANG_MEDIA:  # this language's own screenshot, where there is one
                    if (MEDIA / f"{m}-{mc}.jpg").exists():
                        dom = re.sub(rf"/media/{m}(?=(?:-640|-full)?\.)", f"/media/{m}-{mc}", dom)
                missing.update(m for m in MEDIA_REF.findall(dom) if not (MEDIA / m).exists())
                dom, n = re.subn(r"<script>.*?</script>", lambda m: "<script>" + lite + "</script>", dom, flags=re.S)
                if n != 1:
                    raise SystemExit(f"{lang['code']} {path}: expected one page script, found {n}")
                dest = OUT / lang["code"] / path.strip("/") / "index.html"
                dest.parent.mkdir(parents=True, exist_ok=True)
                final = strip_comments(fill(dom.replace(" data-tr=\"\"", "", 1), lang))
                dest.write_text(final, encoding="utf-8", newline="\n")
                if path == "/":  # <code>/404.html: the host serves the nearest one up the address (wrangler.jsonc)
                    (OUT / lang["code"] / "404.html").write_text(not_found_page(final, lang), encoding="utf-8", newline="\n")
            print(f"/{lang['code']}/ {len(TR_PATHS)} pages")  # the console may not print the language's own name
        if redraw_og or not (SRC / "static" / "og.png").exists():
            r = chrome(["--hide-scrollbars", "--window-size=1200,630", f"--screenshot={OUT / 'og.png'}",
                        base + "/og.html"], profile) if (work / "og.html").exists() else None
            if r is None or not (OUT / "og.png").exists():
                print("og.png: not drawn (src/static/og.html missing?)")
            else:
                shutil.copy(OUT / "og.png", SRC / "static" / "og.png")
                print("og.png drawn")
    finally:
        if srv:
            srv.shutdown()
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(profile, ignore_errors=True)
    (OUT / "og.html").unlink(missing_ok=True)

    today = datetime.date.today().isoformat()
    def sm_url(address, path):
        alts = "".join(f'<xhtml:link rel="alternate" hreflang="{h}" href="{u}"/>' for h, u in alternates(path, langs))
        return f"  <url><loc>{SITE}{address}</loc><lastmod>{today}</lastmod>{alts}</url>\n"
    urls = "".join(sm_url(p, p) for p, *_ in PAGES)
    urls += "".join(sm_url(lang_path(l["code"], p), p) for l in langs for p in TR_PATHS)
    (OUT / "sitemap.xml").write_text('<?xml version="1.0" encoding="UTF-8"?>\n'
                                     '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9" '
                                     'xmlns:xhtml="http://www.w3.org/1999/xhtml">\n' + urls + "</urlset>\n",
                                     encoding="utf-8", newline="\n")
    (OUT / "robots.txt").write_text(("User-agent: *\nAllow: /\n" if live else "User-agent: *\nDisallow:\n# Preview build: pages carry noindex until launch.\n")
                                    + f"\nSitemap: {SITE}/sitemap.xml\n", encoding="utf-8", newline="\n")
    headers = (SRC / "static" / "_headers").read_text(encoding="utf-8")
    # Content-Security-Policy: same-origin only; the one inline page script is allowed by its hash (JSON-LD blocks
    # are data, not script). style-src keeps 'unsafe-inline' for the style attributes the page script sets.
    # Cloudflare Web Analytics (kept; cookie-less visit counts, the Help page's Privacy list says so)
    # is a beacon script Cloudflare injects, which loads from static.cloudflareinsights.com and reports to
    # cloudflareinsights.com.
    hashes = set()
    for f in OUT.rglob("*.html"):
        for body in re.findall(r"<script>(.*?)</script>", f.read_text(encoding="utf-8"), re.S):
            hashes.add("'sha256-" + base64.b64encode(hashlib.sha256(body.encode("utf-8")).digest()).decode() + "'")
    csp = ("default-src 'self'; script-src 'self' https://static.cloudflareinsights.com " + " ".join(sorted(hashes)) +
           "; style-src 'self' 'unsafe-inline'; img-src 'self'; media-src 'self'; font-src 'self'; "
           "connect-src 'self' https://cloudflareinsights.com; object-src 'none'; base-uri 'none'; "
           "form-action 'none'; frame-ancestors 'none'")
    headers = headers.replace("/*\n", "/*\n  Content-Security-Policy: " + csp + "\n", 1)
    if live:
        headers = re.sub(r"^  X-Robots-Tag:.*\n", "", headers, flags=re.M)
        # Browsers that have seen the site once go straight to https:// from then on (the http -> https redirect itself
        # is Cloudflare's "Always Use HTTPS", docs/WEBSITE.md).
        headers = headers.replace("/*\n", "/*\n  Strict-Transport-Security: max-age=31536000\n", 1)
    elif "X-Robots-Tag" not in headers:
        raise SystemExit("_headers lost its noindex line")
    (OUT / "_headers").write_text(headers, encoding="utf-8", newline="\n")
    moved = []
    for old, new in MOVED.items():
        if new not in TR_PATHS or old in {p for p, *_ in PAGES}:
            raise SystemExit(f"MOVED: {old} -> {new}: the new address must be a translated page and the old one gone")
        for pre in ["", *("/" + l["code"] for l in langs)]:
            moved += [f"{pre}{old} {pre}{new} 301", f"{pre}{old.rstrip('/')} {pre}{new} 301"]
    (OUT / "_redirects").write_text("\n".join(moved) + "\n", encoding="utf-8", newline="\n")
    if live:      # build.txt: the commit this was built from, for the board's Ready to deploy list
        subprocess.run([sys.executable, "-I", str(HERE / "stamp.py"), str(OUT)], check=True)
    for (kind, what), paths in left_media.items():
        print(f"  {paths[0]:32} {kind}: {what}")
    if missing:
        print(f"  missing in {MEDIA}: " + ", ".join(sorted(missing)))
    print(f"placeholders left: {len(left_media)}, media files missing: {len(missing)}")
    # English text a language file has no line for shows up in English: a warning, so an English edit never blocks a
    # deploy. --missing FILE saves the lines to translate; "bad" = the translation lost or added a <1> tag.
    for code, kinds in untranslated.items():
        for kind, keys in kinds.items():
            if keys:
                print(f"  {code}: {len(keys)} {'lines not translated' if kind == 'missing' else 'lines with wrong <n> tags'}, e.g. {next(iter(keys))[:70]!r}")
    if "--missing" in sys.argv:
        pathlib.Path(sys.argv[sys.argv.index("--missing") + 1]).write_text(
            json.dumps(untranslated, ensure_ascii=False, indent=1), encoding="utf-8")
    if strict and (left_media or missing):
        shutil.rmtree(OUT, ignore_errors=True)  # leave nothing deployable
        raise SystemExit("placeholders or missing media (list above): --live / --no-placeholders refuse")
    print(("PRELAUNCH (live, download coming soon)" if PRELAUNCH else "LIVE" if live else "PREVIEW (noindex)") + f" build: {len(PAGES)} pages + 404 + {len(langs) * len(TR_PATHS)} translated in {OUT}")


def run():
    # Once main() has emptied public/, any failure (prerender, a check, Ctrl+C)
    # removes it, so a deploy after a failed build finds nothing instead of a site with no pages. A failure before
    # that leaves the last good build alone.
    try:
        main()
    except BaseException as e:
        if WIPED and not (isinstance(e, SystemExit) and e.code in (0, None)):
            shutil.rmtree(OUT, ignore_errors=True)
            print(f"build failed: {OUT} removed, nothing to deploy", file=sys.stderr)
        raise


if __name__ == "__main__":
    run()
