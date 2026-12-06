"""Tell IndexNow search engines (Bing, Yandex, Seznam, Naver...) that the site changed. Run after `wrangler deploy`:

  python -I indexnow.py            # every address in public/sitemap.xml
  python -I indexnow.py /help/     # just these paths

The key is the public file src/static/<KEY>.txt (served at https://battlelab.games/<KEY>.txt); it only proves the
pings come from the site's owner. Only the site's own public addresses are sent. docs/WEBSITE.md "Search engines".
"""
import json
import pathlib
import re
import sys
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
SITE = "https://battlelab.games"
KEY = "1837e2b057939d98c25f927725c49b63"


def main():
    if not (HERE / "src" / "static" / f"{KEY}.txt").is_file():
        raise SystemExit(f"src/static/{KEY}.txt is missing")
    if len(sys.argv) > 1:
        urls = [SITE + p for p in sys.argv[1:]]
    else:
        urls = re.findall(r"<loc>([^<]+)</loc>", (HERE / "public" / "sitemap.xml").read_text(encoding="utf-8"))
    if not urls or any(not u.startswith(SITE + "/") for u in urls):
        raise SystemExit("no addresses, or one outside " + SITE)
    body = json.dumps({"host": "battlelab.games", "key": KEY, "keyLocation": f"{SITE}/{KEY}.txt",
                       "urlList": urls}).encode()
    req = urllib.request.Request("https://api.indexnow.org/indexnow", data=body, method="POST",
                                 headers={"Content-Type": "application/json; charset=utf-8"})
    with urllib.request.urlopen(req, timeout=30) as r:  # 200 = accepted, 202 = accepted, key check pending
        print(f"IndexNow: {r.status} for {len(urls)} address(es)")


if __name__ == "__main__":
    main()
