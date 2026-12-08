"""Make the public snapshot: ONE commit holding the dev branch's files, minus scripts/public-exclude.txt,
authored by the mod's public GitHub account (ticket push-clean-snapshot, product 2026-12-01).

The dev history is not published: its commits carry the personal account as author and Claude's co-author
lines. This writes a NEW repository with a single commit instead; that commit carries one generic Claude
co-author line (CO_AUTHOR), so Claude is credited on the public repo without the dev history. It never pushes; pushing is product's step.

    python -I scripts/public-snapshot.py OUT_DIR [--branch dev] [--terms private/scrub-terms.txt]
    python -I scripts/public-snapshot.py OUT_DIR --branch main --on-top https://github.com/battlelabmod/battlelab.git
                                          (every push after the first: the commit's parent is the public main)
    python -I scripts/public-snapshot.py OUT_DIR --branch v0.1.1 --on-top PREV_OUT --rewrite FILE --date ISO
                                          (rebuild an old release on a local parent, with reworded text)
    python -I scripts/public-snapshot.py --check-staged      (the pre-commit hook's guard)
    python -I scripts/public-snapshot.py --check-msg FILE    (the commit-msg hook's guard)
    python -I scripts/public-snapshot.py --scan-dir DIR      (package-release: the release payload)

The personal terms live in the gitignored private/scrub-terms.txt, one per line (# comments). A line
"public-only: TERM" is checked only in files that get published (Claude's own notes may keep board links).
In a second worktree of the repository (the queue runner's lane folder), which has no private/ of its own, the
main folder's private/ is used (ticket wf-runner-second-lane, part 2).
Every scan looks for each term as UTF-8 and as UTF-16 (Windows binaries), ignoring case; a term made only of
letters and digits must stand alone (so "...LibraryAndExit..." doesn't count as a name). Text also gets a few
generic checks: private keys, GitHub tokens, private-network addresses, real home folders, a Cloudflare
account id. Findings print the file and the term's line number in the terms file, never the term itself.

The snapshot and --scan-dir also refuse files that come from the game (ticket test-release-game-file-guard): a game
file type, or the same SHA-1 as a file of the Steam game (--game DIR; without that folder they stop).
"""
import argparse
import fnmatch
import hashlib
import io
import os
import re
import subprocess
import sys
import tarfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SAFE = ["-c", "safe.directory=*"]
NAME = "battlelabmod"
EMAIL = "363159276+battlelabmod@users.noreply.github.com"
CO_AUTHOR = "Co-Authored-By: Claude <noreply@anthropic.com>"
# One exact text a file may hold on purpose: a third-party author's credit in the licences we must ship.
ALLOW = {"mod/files/Battle Lab third-party licenses.txt": ["sergiogdb" + "@" + "gmail.com"],
         # libzt's UPnP code (the network layer, payload bin/) carries a home-router address prefix of its own.
         "bin/wsock32.dll": ["192" + ".168."]}
PATTERNS = [
    ("a private key", re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("a GitHub token", re.compile(rb"\b(?:gh[pousr]_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,})")),
    ("a private-network address", re.compile(rb"(?<![\d.])(?:10\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])|192\.168)\.\d{1,3}\.\d{1,3}(?![\d.])")),
    ("a real Windows home folder", re.compile(rb"(?i)\b[a-z]:[\\/]{1,2}users[\\/]{1,2}(?!player\b|public\b|default\b)[a-z0-9_][a-z0-9._-]+")),
    ("a real Linux home folder", re.compile(rb"(?i)/home/(?!player\b|user\b)[a-z0-9_][a-z0-9._-]+")),
    ("a Cloudflare account id", re.compile(rb"(?i)account_id\"?\s*[:=]\s*\"?[0-9a-f]{32}")),
    ("a Discord webhook URL", re.compile(rb"(?i)discord(?:app)?\.com/api/(?:v\d+/)?webhooks/\d{17,20}/[\w-]{30,}")),
]
GAME_DIR = r"E:\Games\Steam\steamapps\common\Command & Conquer Red Alert II"      # as in setup.ps1
GAME_TYPES = set("mix shp csf vxl hva aud bik vqa pal wsa fnt idx bag tem sno urb ubn des lun "
                 "mmx mmp yro mpr yrm".split())
GAME_ALLOW = {"ares.mix"}        # Ares's own file, not the game's


def git(cwd, *args, **kw):
    return subprocess.run(["git", *SAFE, *args], cwd=cwd, check=True, **kw)


def read_list(path):
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                out.append(line)
    return out


def load_terms(path):
    """[(number, term, public_only)], numbered as the term's place among the file's non-comment lines."""
    out = []
    for n, t in enumerate(read_list(path), 1):
        pub = t.lower().startswith("public-only:")
        out.append((n, (t.split(":", 1)[1] if pub else t).strip().lower(), pub))
    return out


def excluded(path, patterns):
    for p in patterns:
        if p.endswith("/"):
            if path.startswith(p):
                return True
        elif fnmatch.fnmatchcase(path, p) and path.count("/") == p.count("/"):
            return True
    return False


def term_regex(term):
    body = re.escape(term.encode("utf-8"))
    alnum = re.fullmatch(r"[a-z0-9]+", term) is not None
    forms = [body, re.escape(term.encode("utf-16-le"))]
    if alnum:   # stand-alone only: no letter or digit right before or after (UTF-8; UTF-16 checks the char before its 0)
        return re.compile(rb"(?i)(?<![a-z0-9])" + forms[0] + rb"(?![a-z0-9])|(?<![a-z0-9]\x00)" + forms[1] + rb"(?![a-z0-9]\x00)")
    return re.compile(rb"(?i)" + rb"|".join(forms))


def scan(path, data, terms, published, text_checks=True):
    """Findings for one file's bytes: term numbers (and generic checks for text). published = the file goes public."""
    found = []
    allowed = ALLOW.get(path, [])
    for a in allowed:
        data = re.sub(re.escape(a.encode()), b"", data, flags=re.I)
    low_path = path.lower()
    for n, term, pub in terms:
        if pub and not published:
            continue
        if term in low_path or term_regex(term).search(data):
            found.append(f"term #{n}")
    if text_checks and b"\x00" not in data[:8000]:
        for what, rx in PATTERNS:
            if rx.search(data):
                found.append(what)
    return found


def game_index(root):
    """{size: [paths]} of the Steam game's files, so only files of a matching size need hashing. Stops without the game."""
    if not os.path.isfile(os.path.join(root, "gamemd.exe")):
        sys.exit(f"STOP no gamemd.exe in {root}: the check for game files can't run (--game DIR)")
    index = {}
    for dp, _, fn in os.walk(root):
        for name in fn:
            p = os.path.join(dp, name)
            size = os.path.getsize(p)
            if size:
                index.setdefault(size, []).append(p)
    return index


def sha1(data):
    return hashlib.sha1(data).digest()


def game_file(path, data, index):
    """Why this file looks like one of the game's, or None."""
    name = path.rsplit("/", 1)[-1].lower()
    if name not in GAME_ALLOW and "." in name and name.rsplit(".", 1)[1] in GAME_TYPES:
        return "a game file type"
    for p in index.get(len(data), []):
        with open(p, "rb") as f:
            if sha1(f.read()) == sha1(data):
                return f"the same file as the game's {os.path.basename(p)}"
    return None


def report_game(hits, where):
    if hits:
        print(f"STOP game files in {where}:", file=sys.stderr)
        for h in hits:
            print("  " + h, file=sys.stderr)
    return bool(hits)


def private_dir():
    """This checkout's private/, or, in a second worktree that has none (private/ is gitignored), the main
    folder's: the worktree's .git file points at the main folder's .git, whose parent is the main folder."""
    own = os.path.join(REPO, "private")
    if os.path.isdir(own):
        return own
    try:
        p = subprocess.run(["git", *SAFE, "rev-parse", "--path-format=absolute", "--git-common-dir"], cwd=REPO,
                           capture_output=True, text=True)
    except OSError:
        return own
    common = p.stdout.strip().rstrip("/\\")
    if p.returncode == 0 and os.path.basename(common) == ".git":
        main = os.path.join(os.path.dirname(common), "private")
        if os.path.isdir(main):
            return main
    return own


def need_terms(quiet_ok=False):
    folder = private_dir()
    terms_file = os.path.join(folder, "scrub-terms.txt")
    if os.path.isfile(terms_file):
        terms = load_terms(terms_file)
        if terms:
            return terms
    if os.path.isdir(folder):
        print(f"STOP {terms_file} is missing or empty: the personal-terms checks can't run.", file=sys.stderr)
        sys.exit(1)
    if not quiet_ok:
        print("warning: no private/scrub-terms.txt on this PC; only the generic checks run.", file=sys.stderr)
    return []


def report(hits, head):
    if not hits:
        return 0
    print(head, file=sys.stderr)
    for h in hits:
        print("  " + h, file=sys.stderr)
    print("Use a placeholder (<user>, <laptop>, /home/player) or move the detail to private/.", file=sys.stderr)
    return 1


def check_staged():
    """Pre-commit: text files are judged by their added lines, binary files (and renames) by the whole staged file."""
    terms = need_terms()
    patterns = read_list(os.path.join(REPO, "scripts", "public-exclude.txt"))
    names = git(REPO, "diff", "--cached", "--name-only", "--diff-filter=ACMRT", "-z", capture_output=True).stdout
    hits = []
    for path in [n for n in names.decode("utf-8", "replace").split("\0") if n]:
        blob = git(REPO, "show", f":{path}", capture_output=True).stdout
        if b"\x00" in blob[:8000]:
            data, text = blob, False
        else:
            diff = git(REPO, "diff", "--cached", "-U0", "--", path, capture_output=True).stdout
            data = b"\n".join(l[1:] for l in diff.splitlines() if l.startswith(b"+") and not l.startswith(b"+++"))
            text = True
        for f in scan(path, data, terms, not excluded(path, patterns), text):
            hits.append(f"{path}: {f}")
    return report(hits, "pre-commit: personal details in staged changes (term numbers = lines of private/scrub-terms.txt):")


def check_msg(msgfile):
    """commit-msg: the message itself (history is backed up even though it is never published)."""
    terms = need_terms()
    with open(msgfile, "rb") as f:
        data = b"\n".join(l for l in f.read().splitlines() if not l.startswith(b"#"))
    hits = [f"commit message: {x}" for x in scan("COMMIT_MSG", data, terms, False)]
    return report(hits, "commit-msg: personal details in the commit message:")


def scan_dir(root, game):
    """Every file under root, as published (binaries: terms only, UTF-8 and UTF-16)."""
    terms = need_terms()
    index = game_index(game)
    hits, game_hits = [], []
    for dp, _, fn in os.walk(root):
        for name in fn:
            p = os.path.join(dp, name)
            rel = os.path.relpath(p, root).replace(os.sep, "/")
            with open(p, "rb") as f:
                data = f.read()
            binary = b"\x00" in data[:8000]
            for x in scan(rel, data, terms, True, not binary):
                hits.append(f"{rel}: {x}")
            why = game_file(rel, data, index)
            if why:
                game_hits.append(f"{rel}: {why}")
    bad = report(hits, f"STOP personal details in {root}:")
    if report_game(game_hits, root) or bad:
        return 1
    print(f"OK no personal details and no game files in {root}")
    return 0


def load_rewrites(path):
    """[(file, old, new)] from a tab-separated list (# comments): text to change in the published files. Used to
    rebuild an old release's public commit with today's wording (product 2026-12-06, the public history reset)."""
    out = []
    for line in read_list(path):
        parts = line.split("\t")
        if len(parts) != 3:
            sys.exit(f"STOP {path}: a line needs FILE<tab>OLD<tab>NEW: {line[:60]!r}")
        out.append(tuple(parts))
    return out


def apply_rewrites(files, rewrites):
    for path, old, new in rewrites:
        if path not in files:
            continue
        data = files[path]
        n = data.count(old.encode("utf-8"))
        if n != 1:
            sys.exit(f"STOP rewrite in {path}: the old text is there {n} times, not once: {old[:60]!r}")
        files[path] = data.replace(old.encode("utf-8"), new.encode("utf-8"))


def snapshot(out, branch, game, on_top=None, rewrites=(), date=None):
    if os.path.exists(out) and os.listdir(out):
        sys.exit(f"STOP {out} is not empty")
    terms = need_terms()
    if not terms:
        sys.exit("STOP the snapshot needs private/scrub-terms.txt")
    index = game_index(game)
    patterns = read_list(os.path.join(REPO, "scripts", "public-exclude.txt"))
    tar = git(REPO, "archive", "--format=tar", branch, capture_output=True).stdout
    files, left_out, links = {}, 0, []
    with tarfile.open(fileobj=io.BytesIO(tar)) as t:
        for m in t.getmembers():
            if m.issym() or m.islnk():
                links.append(m.name)
            if not m.isfile() or excluded(m.name, patterns):
                left_out += m.isfile()
                continue
            files[m.name] = t.extractfile(m).read()
    if links:
        sys.exit("STOP links in the tree (not published by this script): " + ", ".join(links))
    apply_rewrites(files, rewrites)
    hits = []
    for path, data in sorted(files.items()):
        hits += [f"{path}: {x}" for x in scan(path, data, terms, True, b"\x00" not in data[:8000])]
    bad = report(hits, "STOP personal details found:")
    found = [(path, game_file(path, data, index)) for path, data in sorted(files.items())]
    if report_game([f"{path}: {why}" for path, why in found if why], "the public copy") or bad:
        sys.exit(1)
    os.makedirs(out, exist_ok=True)
    for path, data in files.items():
        dest = os.path.join(out, *path.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as f:
            f.write(data)
    version = files.get("mod/VERSION", b"").decode().strip() or "snapshot"
    env = dict(os.environ, GIT_AUTHOR_NAME=NAME, GIT_AUTHOR_EMAIL=EMAIL, GIT_COMMITTER_NAME=NAME, GIT_COMMITTER_EMAIL=EMAIL)
    if date:    # a rebuilt release keeps the date it was first published
        env.update(GIT_AUTHOR_DATE=date, GIT_COMMITTER_DATE=date)
    git(out, "init", "-q", "-b", "main")
    git(out, "config", "user.name", NAME)
    git(out, "config", "user.email", EMAIL)
    if on_top:
        # A later push (ticket bug-online-joiner-dropped-room-open-freeze, 0.1.1): the public main may not be
        # force-pushed (ruleset "Protect main"), so the snapshot's one commit gets the public main as its parent.
        # Only the public history is fetched; the index starts empty, so the tree is exactly the files above.
        git(out, "fetch", "-q", "--depth", "1", on_top, "main")
        git(out, "reset", "-q", "--soft", "FETCH_HEAD")
    git(out, "add", "-A")
    # Claude wrote most of the code (README "Built with AI"): the co-author line puts it in the public repo's
    # contributors list (product 2026-12-08). Generic name: one snapshot spans work by several models.
    git(out, "commit", "-q", "-m", f"Battle Lab {version}\n\n{CO_AUTHOR}", env=env)
    who = git(out, "log", "-1", "--format=%an <%ae> | %cn <%ce>", capture_output=True, text=True).stdout.strip()
    if who != f"{NAME} <{EMAIL}> | {NAME} <{EMAIL}>":
        sys.exit(f"STOP the commit's identity is {who}")
    print(f"OK {len(files)} files ({left_out} left out by public-exclude.txt), 0 personal details, 0 game files, one commit by {NAME}, "
          f"in {out}. Not pushed.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?", help="new, empty folder for the snapshot repository")
    ap.add_argument("--branch", default="dev")
    ap.add_argument("--on-top", metavar="URL", help="put the commit on top of URL's main (every push after the first)")
    ap.add_argument("--rewrite", metavar="FILE", help="FILE<tab>OLD<tab>NEW lines: text to change in the published files")
    ap.add_argument("--date", help="author and commit date (ISO 8601), for a rebuilt release")
    ap.add_argument("--check-staged", action="store_true")
    ap.add_argument("--check-msg", metavar="FILE")
    ap.add_argument("--scan-dir", metavar="DIR")
    ap.add_argument("--game", metavar="DIR", default=GAME_DIR, help="the Steam game's folder (only read)")
    a = ap.parse_args()
    if a.check_staged:
        sys.exit(check_staged())
    if a.check_msg:
        sys.exit(check_msg(a.check_msg))
    if a.scan_dir:
        sys.exit(scan_dir(a.scan_dir, a.game))
    if not a.out:
        ap.error("OUT_DIR is needed")
    snapshot(a.out, a.branch, a.game, a.on_top, load_rewrites(a.rewrite) if a.rewrite else (), a.date)


if __name__ == "__main__":
    main()
