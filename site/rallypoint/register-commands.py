"""Register Rally Point's commands for every server that adds the app (board discord-room-join-app).

Run once, and again only when the commands change:  py -3 -I site/rallypoint/register-commands.py
It asks for the bot token (Developer Portal > Rally Point > Bot > Reset Token), uses it for these requests and keeps
it nowhere: not on disk, not in the repo. The Worker needs the same token too, as its own secret (it posts and ends
the cards with it), so a Reset Token here means saving the new one to the Worker again: from site/rallypoint/,
`wrangler secret put DISCORD_BOT_TOKEN` (you paste it at the hidden prompt). Until then cards are posted as the
command's reply and never expire, and `wrangler tail` shows "bot token rejected".

The commands are global, so any server that installs Rally Point (its install link, Guild Install) gets /host and
Apps > Join button; Discord can take a few minutes to show a change. The first version registered them on the Battle
Lab server only; that server-only copy is cleared here so the commands don't show twice there.
"""
import getpass
import json
import pathlib
import sys
import urllib.error
import urllib.request

APP_ID = "1577416593909227621"     # Rally Point
GUILD_ID = "1577001712479113266"   # Battle Lab server (only to clear the old server-only copy)
API = "https://discord.com/api/v10"

# The command's texts per language (src/i18n.json); Discord shows each player the one for their Discord language.
# The command is /host everywhere, as the website and the Discord posts call it.
TEXTS = json.loads((pathlib.Path(__file__).parent / "src" / "i18n.json").read_text(encoding="utf-8"))
DISCORD = {"ru": ["ru"], "zh": ["zh-CN"], "zh-tw": ["zh-TW"], "es": ["es-ES", "es-419"], "pt-br": ["pt-BR"], "de": ["de"],
           "fr": ["fr"], "pl": ["pl"], "ko": ["ko"]}


def local(key):
    return {code: TEXTS[lang][key] for lang, codes in DISCORD.items() for code in codes}


COMMANDS = [
    {
        "name": "host",
        "type": 1,
        "description": TEXTS["en"]["cmdHost"],
        "description_localizations": local("cmdHost"),
        "integration_types": [0],   # server installs
        "contexts": [0],            # in servers only
        "options": [{
            "type": 3, "name": "code", "required": True, "min_length": 12, "max_length": 24,
            "description": TEXTS["en"]["cmdCode"],
            "description_localizations": local("cmdCode"),
        }],
    },
    # right-click a message > Apps > Join button
    {"name": "Join button", "name_localizations": local("cmdJoin"), "type": 3, "integration_types": [0], "contexts": [0]},
]


def put(path, body, token):
    req = urllib.request.Request(
        API + path, data=json.dumps(body).encode(), method="PUT",
        headers={"Authorization": f"Bot {token}", "Content-Type": "application/json",
                 "User-Agent": "DiscordBot (https://battlelab.games, 1.0)"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def main():
    token = getpass.getpass("Rally Point bot token (typing is hidden): ").strip()
    if not token:
        print("No token, nothing done.")
        return 1
    try:
        names = [c["name"] for c in put(f"/applications/{APP_ID}/commands", COMMANDS, token)]
        print("Registered for every server:", ", ".join(names))
        put(f"/applications/{APP_ID}/guilds/{GUILD_ID}/commands", [], token)
        print("Cleared the old Battle Lab-only copy.")
        return 0
    except urllib.error.HTTPError as e:
        print(f"Discord said {e.code}: {e.read().decode(errors='replace')[:400]}")
        if e.code == 401:
            print("The token was wrong: reset it again on the Bot page and paste the new one.")
        return 1
    finally:
        token = None


if __name__ == "__main__":
    sys.exit(main())
