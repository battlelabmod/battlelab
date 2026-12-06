"""Make the website's window-mode loop (Alt+Enter, drag the edge, Alt+Enter back).

The window frame and the desktop are drawn by Windows, outside the game's frame buffer, so they can't be
recorded without a screen copy (CLAUDE.md). This loop is made instead: real game footage (an existing loop,
default site/media/hero.mp4) shown full screen, then inside a drawn window on a plain background, resized by
a drawn cursor, then full screen again. Ticket lno0x376vj7z7hz1leg7, spots (1) and (5).

  python -I scripts/make-window-loop.py [--src site/media/hero.mp4] [--out site/media] [--name display-window]

Writes NAME.webm / NAME.mp4 / NAME.jpg with make-loop.py's encoder settings. Needs Pillow and ffmpeg
(tools/manifest.json sources "ffmpeg" localExe, or YRQOL_FFMPEG).
"""
import argparse, math, os, subprocess, sys
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from importlib import import_module
ffmpeg_exe = import_module('make-loop').ffmpeg_exe

W, H, FPS, SECONDS = 1280, 720, 30, 10.0
TITLE_H = 30
FONT = 'C:/Windows/Fonts/segoeui.ttf'
FONT_B = 'C:/Windows/Fonts/segoeuib.ttf'


def ease(x):
    x = min(max(x, 0.0), 1.0)
    return x * x * (3 - 2 * x)


def lerp(a, b, x):
    return a + (b - a) * x


def background():
    bg = Image.new('RGB', (W, H))
    px = ImageDraw.Draw(bg)
    for y in range(H):  # plain dark gradient, no wallpaper art
        t = y / H
        px.line([(0, y), (W, y)], fill=(int(lerp(22, 10, t)), int(lerp(34, 16, t)), int(lerp(52, 26, t))))
    return bg


def window_rect(t):
    """Client area (x, y, w, h) at time t, or None when the game is full screen."""
    full = (0, 0, W, H)
    small = (220, 150, 768, 432)
    big = (130, 90, 1008, 567)
    if t < 2.0 or t >= 8.6:
        return None
    if t < 2.5:  # Alt+Enter: shrink into the window
        k = ease((t - 2.0) / 0.5); a, b = full, small
    elif t < 4.2:
        k = 0; a, b = small, small
    elif t < 5.4:  # drag the bottom-right corner out
        k = ease((t - 4.2) / 1.2); a, b = small, big
    elif t < 6.2:
        k = 0; a, b = big, big
    elif t < 7.2:  # and back in
        k = ease((t - 6.2) / 1.0); a, b = big, small
    elif t < 8.1:
        k = 0; a, b = small, small
    else:  # Alt+Enter: back to full screen
        k = ease((t - 8.1) / 0.5); a, b = small, full
    return tuple(round(lerp(a[i], b[i], k)) for i in range(4))


def draw_arrow(d, x, y):
    pts = [(0, 0), (0, 17), (4, 13), (7, 20), (10, 19), (7, 12), (12, 12)]
    d.polygon([(x + px, y + py) for px, py in pts], fill='white', outline='black')


def draw_resize(d, x, y):  # diagonal double arrow, centred on the corner
    a, b = (x - 9, y - 9), (x + 9, y + 9)
    for w, c in ((5, 'black'), (2, 'white')):
        d.line([a, b], fill=c, width=w)
        for (hx, hy), s in ((a, 1), (b, -1)):
            d.polygon([(hx, hy), (hx + 7 * s, hy), (hx, hy + 7 * s)], fill=c)


def draw_keys(d, t, start, font):
    """'Alt + Enter' key caps for 0.9 s from start."""
    if not (start <= t < start + 0.9):
        return
    caps = ['Alt', 'Enter']
    x, y = W // 2 - 110, H - 96
    for i, c in enumerate(caps):
        w = 70 if c == 'Alt' else 100
        d.rounded_rectangle([x, y, x + w, y + 48], 8, fill=(236, 236, 236), outline=(60, 60, 60), width=2)
        tw = d.textlength(c, font=font)
        d.text((x + (w - tw) / 2, y + 9), c, fill=(20, 20, 20), font=font)
        x += w
        if i == 0:
            d.text((x + 10, y + 7), '+', fill='white', font=font, stroke_width=2, stroke_fill='black')
            x += 40


def frame(t, game, bg, fonts):
    r = window_rect(t)
    if r is None:
        img = game.resize((W, H), Image.LANCZOS) if game.size != (W, H) else game.copy()
    else:
        x, y, w, h = r
        img = bg.copy()
        d = ImageDraw.Draw(img)
        # shadow, title bar, client area
        d.rectangle([x - 1, y - TITLE_H - 1, x + w, y + h], outline=(70, 80, 95))
        d.rectangle([x, y - TITLE_H, x + w - 1, y - 1], fill=(243, 243, 243))
        d.text((x + 12, y - TITLE_H + 6), "Yuri's Revenge", fill=(30, 30, 30), font=fonts['title'])
        cx, cy = x + w - 23, y - TITLE_H // 2  # close, maximise, minimise glyphs
        d.line([(cx - 5, cy - 5), (cx + 5, cy + 5)], fill=(40, 40, 40), width=1)
        d.line([(cx - 5, cy + 5), (cx + 5, cy - 5)], fill=(40, 40, 40), width=1)
        d.rectangle([cx - 46 - 5, cy - 5, cx - 46 + 5, cy + 5], outline=(40, 40, 40))
        d.line([(cx - 92 - 5, cy), (cx - 92 + 5, cy)], fill=(40, 40, 40))
        img.paste(game.resize((w, h), Image.LANCZOS), (x, y))
        # cursor: walks to the corner, drags it, lets go
        corner = (x + w - 1, y + h - 1)
        if 3.4 <= t < 4.2:
            k = ease((t - 3.4) / 0.8)
            draw_arrow(d, round(lerp(W - 200, corner[0] + 6, k)), round(lerp(H - 40, corner[1] + 6, k)))
        elif 4.2 <= t < 7.4:
            draw_resize(d, *corner)
        elif 7.4 <= t < 8.1:
            draw_arrow(d, corner[0] + 6 + round((t - 7.4) * 80), corner[1] + 6 + round((t - 7.4) * 40))
    d = ImageDraw.Draw(img)
    draw_keys(d, t, 1.2, fonts['key'])
    draw_keys(d, t, 7.3, fonts['key'])
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--src', default='site/media/hero.mp4')
    ap.add_argument('--out', default='site/media')
    ap.add_argument('--name', default='display-window')
    ap.add_argument('--crf', type=int, default=34)
    a = ap.parse_args()
    ff = ffmpeg_exe()
    n = int(SECONDS * FPS)
    rd = subprocess.Popen([ff, '-v', 'error', '-stream_loop', '-1', '-i', a.src, '-vf', f'scale={W}:{H},fps={FPS}',
                           '-frames:v', str(n), '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], stdout=subprocess.PIPE)
    tmp = os.path.join(a.out, a.name + '.tmp.mkv')
    wr = subprocess.Popen([ff, '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-video_size', f'{W}x{H}',
                           '-framerate', str(FPS), '-i', '-', '-c:v', 'ffv1', tmp], stdin=subprocess.PIPE)
    bg = background()
    fonts = {'title': ImageFont.truetype(FONT, 14), 'key': ImageFont.truetype(FONT_B, 22)}
    for i in range(n):
        buf = rd.stdout.read(W * H * 3)
        if len(buf) < W * H * 3:
            sys.exit(f'make-window-loop: source ran out at frame {i}')
        wr.stdin.write(frame(i / FPS, Image.frombytes('RGB', (W, H), buf), bg, fonts).tobytes())
    wr.stdin.close(); wr.wait(); rd.wait()
    base = os.path.join(a.out, a.name)
    for ext, opts in (('.webm', ['-c:v', 'libvpx-vp9', '-b:v', '0', '-crf', str(a.crf), '-row-mt', '1', '-pix_fmt', 'yuv420p']),
                      ('.mp4', ['-c:v', 'libx264', '-crf', str(max(a.crf - 11, 18)), '-preset', 'slow', '-pix_fmt', 'yuv420p',
                                '-movflags', '+faststart']),
                      ('.jpg', ['-ss', '3', '-frames:v', '1', '-q:v', '3'])):
        subprocess.run([ff, '-v', 'error', '-y', '-i', tmp] + opts + [base + ext], check=True)
        print(base + ext, os.path.getsize(base + ext))
    os.remove(tmp)


if __name__ == '__main__':
    main()
