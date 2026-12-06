#!/usr/bin/env python3
"""Put the commit a deploy was made from into the files that go live: <folder>/build.txt (ticket wf-ready-to-deploy-list).

scripts/deploy-list.py reads it back from the live address and lists the commits since: the board's "Ready to deploy"
list. build.py stamps a live / prelaunch build; site/rallypoint/wrangler.jsonc runs this before every Rally Point deploy.
The stamp is the last commit, so commit first, then build and deploy: work committed afterwards counts as not live yet.

  python -I stamp.py FOLDER
"""
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent


def write(folder):
    """The commit written, or None (no git here: no stamp, and the list says it can't tell)."""
    f = pathlib.Path(folder) / "build.txt"
    try:
        head = subprocess.run(["git", "-c", "safe.directory=*", "rev-parse", "HEAD"], cwd=HERE, check=True,
                              capture_output=True, text=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        f.unlink(missing_ok=True)      # never leave an older commit's stamp behind
        return None
    f.write_text(head + "\n", encoding="ascii", newline="\n")
    return head


if __name__ == "__main__":
    print("stamp:", write(sys.argv[1]) or "no git, not stamped")
