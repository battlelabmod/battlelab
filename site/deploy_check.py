#!/usr/bin/env python3
"""Refuse to deploy a preview (noindex) build to the live site (ticket bug-site-preview-deploy-goes-live).

wrangler runs this before every `wrangler deploy` / `wrangler versions upload` from site/ (wrangler.jsonc "build").
The Worker serves battlelab.games and www, so a plain `python -I build.py` (preview: noindex meta, X-Robots-Tag:
noindex, robots.txt says "Preview build") deployed there makes search engines drop the site.

  python -I deploy_check.py          # exit 0 for a --live / --prelaunch build, 1 for a preview build or no build
  BATTLELAB_PREVIEW_UPLOAD=1 wrangler versions upload   # a private test link of a preview build: allowed, never live

Only `wrangler versions upload` with that variable set is a safe way to look at a preview build (it makes a version
with its own link and leaves the live one alone); never set it for `wrangler deploy`. docs/WEBSITE.md "Publishing".
"""
import os, pathlib, sys

PUBLIC = pathlib.Path(__file__).resolve().parent / "public"


def build_kind(public=PUBLIC):
    """'live', 'preview', or None when public/ holds no finished build."""
    robots, headers = public / "robots.txt", public / "_headers"
    if not robots.is_file() or not headers.is_file() or not (public / "index.html").is_file():
        return None
    r = robots.read_text(encoding="utf-8", errors="replace")
    h = headers.read_text(encoding="utf-8", errors="replace")
    index = (public / "index.html").read_text(encoding="utf-8", errors="replace")
    if "X-Robots-Tag" in h or "Preview build" in r or 'name="robots" content="noindex' in index:
        return "preview"
    return "live"


def privacy_scan(public=PUBLIC):
    """0 when scripts/public-snapshot.py finds no personal details and no game files in what goes live.

    site/media is gitignored, so the commit hook never sees the screenshots and loops: this is their only check.
    """
    import subprocess
    scanner = PUBLIC.parent.parent / "scripts" / "public-snapshot.py"
    if not scanner.is_file():
        print(f"deploy_check: REFUSED: {scanner} is missing, so the personal-details scan can't run", file=sys.stderr)
        return 1
    r = subprocess.run([sys.executable, "-I", str(scanner), "--scan-dir", str(public)])
    if r.returncode:
        print("deploy_check: REFUSED: personal details or game files in public/ (above). Fix the source file "
              "(a re-shot picture takes a new name, docs/WEBSITE.md) and build again.", file=sys.stderr)
    return r.returncode


def main():
    if privacy_scan():
        return 1
    kind = build_kind()
    if kind is None:
        print(f"deploy_check: no finished build in {PUBLIC}: run python -I build.py --prelaunch (or --live) first",
              file=sys.stderr)
        return 1
    if kind == "live":
        print("deploy_check: live build, OK to deploy")
        return 0
    if os.environ.get("BATTLELAB_PREVIEW_UPLOAD") == "1":
        print("deploy_check: preview (noindex) build allowed by BATTLELAB_PREVIEW_UPLOAD=1: use it only with "
              "`wrangler versions upload` (a private link), never `wrangler deploy`")
        return 0
    print("deploy_check: REFUSED: public/ is a preview (noindex) build, and this Worker serves battlelab.games. "
          "Deploying it would tell search engines to drop the site. Build with python -I build.py --prelaunch "
          "(or --live after a release) and deploy again; for a private test link of a preview build use "
          "BATTLELAB_PREVIEW_UPLOAD=1 wrangler versions upload (docs/WEBSITE.md, Publishing).", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
