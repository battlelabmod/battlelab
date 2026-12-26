#!/usr/bin/env python3
"""Turns a yrbot recording (vidstart / vidstop NAME -> NAME.raw + NAME.txt, the game's own frames) into a website
loop: NAME.webm (VP9), NAME.mp4 (H.264 fallback) and NAME.jpg (poster = the loop's first frame), no sound.

  python -I scripts/make-loop.py tests/out/<run>/NAME.raw [--out DIR] [--name NEW] [--start S] [--seconds 10]
                                 [--height 720] [--crop W:H:X:Y] [--crf 34] [--keep-size] [--vf FILTER]

The picture is scaled to --height (16:9 crops are yours to give with --crop, in game pixels, before scaling).
--beside OTHER.raw puts a second take to the right of this one (before | after), each cropped with --crop first. The two
may have different frame rates: each picture stays as long as it did in the game, at the higher rate of the two.
--beside-start S shifts the second take's start, when its order came a moment later or earlier.
--vf FILTER is an ffmpeg filter chain used in place of --crop, for a frame made of two close-ups side by side
(docs/testing/video-loops.md "Video loops": the sidebar next to the War Factory).
ffmpeg: tools/manifest.json sources "ffmpeg" (localExe), or the YRQOL_FFMPEG environment variable.
"""
import argparse, json, os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def ffmpeg_exe():
    exe = os.environ.get('YRQOL_FFMPEG')
    if not exe:
        with open(os.path.join(ROOT, 'tools', 'manifest.json'), encoding='utf-8') as f:
            pin = next((s for s in json.load(f).get('sources', []) if s.get('id') == 'ffmpeg'), {})
        exe = pin.get('localExe')
    if not exe or not os.path.exists(exe):
        sys.exit(f'make-loop: no ffmpeg at {exe!r} (tools/manifest.json sources "ffmpeg", or set YRQOL_FFMPEG)')
    return exe


def take(raw):
    """A recording's .txt: (its fields, width, height, bits, fps, frames, ffmpeg pixel format). Stops on a broken one."""
    base = os.path.splitext(raw)[0]
    try:
        info = dict(l.split('=', 1) for l in open(base + '.txt').read().split())
        w, h, bpp, fps, frames = (int(info[k]) for k in ('width', 'height', 'bpp', 'fps', 'frames'))
    except (OSError, KeyError, ValueError) as e:
        sys.exit(f'make-loop: {base}.txt is missing or incomplete ({e})')
    if frames <= 0 or os.path.getsize(raw) < w * h * (bpp // 8) * frames:
        sys.exit(f'make-loop: {raw} holds fewer than the {frames} frames its .txt names')
    pix = {16: 'rgb555le' if info.get('rgb555') == '1' else 'rgb565le', 32: 'bgr0'}.get(bpp)
    if not pix: sys.exit(f'make-loop: {bpp}-bit frames are not supported')
    return info, w, h, bpp, fps, frames, pix


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('raw')
    ap.add_argument('--out'); ap.add_argument('--name')
    ap.add_argument('--start', type=float, default=0.0); ap.add_argument('--seconds', type=float, default=10.0)
    ap.add_argument('--height', type=int, default=720); ap.add_argument('--crop')
    ap.add_argument('--crf', type=int, default=34); ap.add_argument('--keep-size', action='store_true')
    ap.add_argument('--vf', help='an ffmpeg filter chain in place of --crop (e.g. two crops joined with hstack)')
    ap.add_argument('--max-still', type=float,
                    help='shorten every run of identical frames to this many seconds (a menu that freezes while the game '
                         'works, e.g. Host Game); --start / --seconds then count on the shortened take')
    ap.add_argument('--beside', metavar='OTHER.raw', help='a second take shown to the right of this one')
    ap.add_argument('--beside-start', type=float, help='--start for the second take (the same as --start unless given)')
    args = ap.parse_args()
    if args.beside and (args.vf or args.max_still is not None):
        sys.exit('make-loop: --beside goes with --crop, not with --vf or --max-still')

    base = os.path.splitext(args.raw)[0]
    info, w, h, bpp, fps, frames, pix = take(args.raw)

    out = os.path.join(args.out or os.path.dirname(os.path.abspath(args.raw)), args.name or os.path.basename(base))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    raw, tmp = args.raw, None
    if args.max_still is not None:
        # Copy the take without the frames past --max-still in each run of identical frames.
        keep, size, tmp = max(1, int(round(args.max_still * fps))), w * h * (bpp // 8), out + '.still.raw'
        kept, run, last = 0, 0, None
        with open(args.raw, 'rb') as src_f, open(tmp, 'wb') as dst_f:
            for _ in range(frames):
                d = src_f.read(size)
                run = run + 1 if d == last else 1
                last = d
                if run <= keep:
                    dst_f.write(d); kept += 1
        print(f'make-loop: --max-still {args.max_still:g}: kept {kept} of {frames} frames')
        raw, frames = tmp, kept
    vf = ([args.vf] if args.vf else [f'crop={args.crop}'] if args.crop else []) + \
         ([] if args.keep_size else [f'scale=-2:{args.height}:flags=lanczos'])
    src = ['-f', 'rawvideo', '-pix_fmt', pix, '-video_size', f'{w}x{h}', '-framerate', str(fps), '-i', raw,
           '-ss', f'{args.start:.3f}', '-t', f'{args.seconds:.3f}', '-an']
    flt = ['-vf', ','.join(vf)] if vf else []
    if args.beside:
        _, w2, h2, _, fps2, _, pix2 = take(args.beside)
        start2 = args.start if args.beside_start is None else args.beside_start
        src = []
        for f, p, ww, hh, rate, at in ((args.raw, pix, w, h, fps, args.start), (args.beside, pix2, w2, h2, fps2, start2)):
            src += ['-f', 'rawvideo', '-pix_fmt', p, '-video_size', f'{ww}x{hh}', '-framerate', str(rate),
                    '-ss', f'{at:.3f}', '-i', f]
        src += ['-t', f'{args.seconds:.3f}', '-an']
        each = ','.join([f'fps={max(fps, fps2)}'] + ([f'crop={args.crop}'] if args.crop else []))
        size = '' if args.keep_size else f',scale=-2:{args.height}:flags=lanczos'
        flt = ['-filter_complex', f'[0:v]{each}[a];[1:v]{each}[b];[a][b]hstack=inputs=2{size}']
    exe = ffmpeg_exe()
    jobs = (
        ('.webm', flt + ['-c:v', 'libvpx-vp9', '-b:v', '0', '-crf', str(args.crf), '-row-mt', '1', '-pix_fmt', 'yuv420p']),
        ('.mp4', flt + ['-c:v', 'libx264', '-crf', str(max(args.crf - 11, 18)), '-preset', 'slow', '-pix_fmt', 'yuv420p',
                        '-movflags', '+faststart']),
        ('.jpg', flt + ['-frames:v', '1', '-q:v', '3']),
    )
    try:
        for ext, opts in jobs:
            r = subprocess.run([exe, '-hide_banner', '-loglevel', 'error', '-y'] + src + opts + [out + ext],
                               capture_output=True, text=True)
            if r.returncode or not os.path.exists(out + ext) or not os.path.getsize(out + ext):
                sys.exit(f'make-loop: ffmpeg failed on {out + ext}: {r.stderr.strip()[-400:]}')
            print(f'{out + ext}  {os.path.getsize(out + ext) // 1024} KB')
    finally:
        if tmp and os.path.exists(tmp): os.remove(tmp)
    print(f'make-loop: {os.path.basename(out)}: {min(frames / fps - args.start, args.seconds):.1f} s from {w}x{h} at {fps} fps'
          f' ({info.get("late", "?")} late, {info.get("repeated", "?")} repeated frames in the recording)')


if __name__ == '__main__':
    main()
