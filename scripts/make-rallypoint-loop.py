"""The website's Rally Point loop (ticket docs-rallypoint-website): four still shots of the real Discord flow, then
the game's own frames joining the room, cut together at 1280x720.

    python -I scripts/make-rallypoint-loop.py SHOTS_DIR GAME_MP4 --out site/media [--name site-rallypoint-3]

SHOTS_DIR holds (tests/README "Video loops", "Rally Point"):
  1-message.png  2-hover.png  3-leaving.png   Claude in Chrome zooms of the Discord tab, region 270,84-1370,703 of a
                                              1568x746 view (1456x819 saved): the /host message, the cursor on Join
                                              game, Discord's "Leaving Discord" box. Cropped to the card and to the box,
                                              so no other chat text or mod tool is in frame.
  4-joinpage.jpg                              a 1568x746 screenshot of join.battlelab.games/<code>, cropped to the middle.
                                              Shoot it in the app's built-in browser pane, not the user's Chrome: the
                                              page opens battlelab:// on load and Chrome would start an installed
                                              Battle Lab (tests/README "Video loops").
GAME_MP4 is make-loop.py's --keep-size --max-still 1 cut of tests/twopc/rally-video.txt's site-rallypoint.raw
(800x600): main menu -> hub -> "Join it?" until --a-end, then from --b-start (after "Looking for lobby...") the room.
The Room Code in the shots is the throwaway netpeer TEST identity's (tools/bin/net-qol/zt-peer), never a player's.
Writes NAME.webm, NAME.mp4 and NAME.jpg (poster: the message shot); run site/make-webp.py afterwards.
"""
import argparse, json, os, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument('shots'); ap.add_argument('game'); ap.add_argument('--out', required=True)
ap.add_argument('--name', default='site-rallypoint-3')  # a re-shot loop takes a new name: /media/ is cached for days (docs/WEBSITE.md)
ap.add_argument('--a-end', type=float, default=3.9, help='game cut A: 0 .. this (the Join it? box answered)')
ap.add_argument('--b-start', type=float, default=8.4, help='game cut B starts here (the room is open)')
ap.add_argument('--b-end', type=float, default=13.6)
a = ap.parse_args()

repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ff = os.environ.get('YRQOL_FFMPEG') or next(s['localExe'] for s in json.load(open(os.path.join(repo, 'tools', 'manifest.json')))['sources'] if s.get('id') == 'ffmpeg')
S = lambda n: os.path.join(a.shots, n)
W, H, FPS, XF = 1280, 720, 30, 0.25
card = 'crop=520:292:0:527,scale=%d:%d:flags=lanczos' % (W, H)      # the Rally Point card alone: no chat text above it
leave = 'crop=456:256:452:281,scale=%d:%d:flags=lanczos' % (W, H)   # Discord's "Leaving Discord" box alone
page = 'crop=760:428:404:120,scale=%d:%d:flags=lanczos' % (W, H)
game = 'crop=800:450:0:0,scale=%d:%d:flags=lanczos' % (W, H)
# (input, filter, seconds on screen)
stills = [(S('1-message.png'), card, 1.8), (S('2-hover.png'), card, 1.1), (S('3-leaving.png'), leave, 1.4), (S('4-joinpage.jpg'), page, 1.6)]
args = [ff, '-v', 'error', '-y']
for f, _, d in stills:
    args += ['-loop', '1', '-framerate', str(FPS), '-t', str(d + XF), '-i', f]
args += ['-i', a.game]
gi = len(stills)
fc = []
for i, (_, flt, _) in enumerate(stills):
    fc.append('[%d:v]%s,fps=%d,format=yuv420p,setsar=1[s%d]' % (i, flt, FPS, i))
fc.append('[%d:v]trim=0:%s,setpts=PTS-STARTPTS,%s,fps=%d,format=yuv420p,setsar=1[ga]' % (gi, a.a_end, game, FPS))
fc.append('[%d:v]trim=%s:%s,setpts=PTS-STARTPTS,%s,fps=%d,format=yuv420p,setsar=1[gb]' % (gi, a.b_start, a.b_end, game, FPS))
parts = ['s0', 's1', 's2', 's3', 'ga', 'gb']
lens = [d + XF for _, _, d in stills] + [a.a_end, a.b_end - a.b_start]
cur, t = parts[0], lens[0]
for i in range(1, len(parts)):
    t -= XF
    nxt = 'x%d' % i
    fc.append('[%s][%s]xfade=transition=fade:duration=%s:offset=%.3f[%s]' % (cur, parts[i], XF, t, nxt))
    cur, t = nxt, t + lens[i]
fc = ';'.join(fc)
base = os.path.join(a.out, a.name)
subprocess.run(args + ['-filter_complex', fc, '-map', '[%s]' % cur, '-an', '-c:v', 'libvpx-vp9', '-crf', '34', '-b:v', '0', '-row-mt', '1', base + '.webm'], check=True)
subprocess.run(args + ['-filter_complex', fc, '-map', '[%s]' % cur, '-an', '-c:v', 'libx264', '-crf', '24', '-preset', 'slow', '-pix_fmt', 'yuv420p', '-movflags', '+faststart', base + '.mp4'], check=True)
subprocess.run([ff, '-v', 'error', '-y', '-i', S('1-message.png'), '-vf', card, '-q:v', '3', base + '.jpg'], check=True)
for ext in ('webm', 'mp4', 'jpg'):
    print('%s.%s  %d KB' % (base, ext, os.path.getsize(base + '.' + ext) // 1024))
print('length about %.1f s' % t)
