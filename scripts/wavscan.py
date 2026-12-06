"""wavscan: look for a stutter or repeat in a voice line of a game recording (tools/bin/gamerec; board
lxzdq0nlp84fxpav6sh5, "battle - bat- bat- battle control terminated").

    python -I scripts/wavscan.py REC.wav --at SECONDS [--len 4] [--png OUT.png]

--at is where the line was asked for (yrbot recstop puts the waiteva mark there). From the first sound after
--at - 0.3 s, for --len seconds, the recording is cut into 10 ms frames (loudness and zero crossings, 16 kHz mono).
A repeat = a 60 ms stretch whose frames come back almost unchanged 60 ms to 1.5 s later, confirmed by the samples
themselves (normalised correlation >= 0.95). Normal speech never repeats that closely; a sound buffer that is
played again (the stutter) repeats it exactly. Exit 1 if one is found, 2 if the stretch is silent (nothing to
judge: the recording missed the game's sound). The last line printed is a one-line verdict.
"""
import argparse, math, struct, sys, wave, zlib

FR = 160            # 10 ms frames at 16 kHz
WIN = 6             # 60 ms compared at a time
MINLAG, MAXLAG = 6, 150


def load(path, start, length):
    w = wave.open(path, 'rb')
    rate, ch, width = w.getframerate(), w.getnchannels(), w.getsampwidth()
    if width != 2: sys.exit('wavscan: 16-bit WAV only')
    w.setpos(max(0, min(w.getnframes(), int(start * rate))))
    raw = w.readframes(int(length * rate))
    n = len(raw) // (2 * ch)
    s = struct.unpack(f'<{n * ch}h', raw[:n * ch * 2])
    mono = [sum(s[i * ch:(i + 1) * ch]) / ch for i in range(n)]
    step = rate // 16000 or 1      # 48 kHz -> 16 kHz (box average; enough for envelopes)
    return [sum(mono[i:i + step]) / step for i in range(0, n - step + 1, step)], w.getnframes() / rate


def frames(x):
    out = []
    for i in range(0, len(x) - FR + 1, FR):
        f = x[i:i + FR]
        rms = math.sqrt(sum(v * v for v in f) / FR)
        zc = sum(1 for a, b in zip(f, f[1:]) if (a < 0) != (b < 0)) / FR
        out.append((rms, zc))
    return out


def ncc(x, a, b, n):
    if b + n > len(x): return 0.0
    sa = x[a:a + n]; sb = x[b:b + n]
    num = sum(p * q for p, q in zip(sa, sb))
    den = math.sqrt(sum(p * p for p in sa) * sum(q * q for q in sb))
    return num / den if den else 0.0


def png(path, env, marks, h=200):
    """A loudness strip (dB, -60..0) with the repeats marked red: for the report and by-eye checks."""
    w = max(1, len(env)); rows = []
    for y in range(h):
        row = bytearray([0])
        for i, v in enumerate(env):
            db = 20 * math.log10(max(v, 1) / 32768); top = int((1 - (db + 60) / 60) * h)
            red = any(a <= i < b for a, b in marks)
            on = y >= top
            row += bytes((220, 60, 60) if on and red else (230, 230, 230) if on else (30, 30, 30))
        rows.append(bytes(row))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(b''.join(rows), 9)) + chunk(b'IEND', b''))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('wav'); ap.add_argument('--at', type=float, required=True)
    ap.add_argument('--len', type=float, default=4.0); ap.add_argument('--png')
    # --sound-only: only "is anything playing?" (music: loop-based tracks repeat bars on purpose, which the stutter
    # search would flag; 56-ra2-music).
    ap.add_argument('--sound-only', action='store_true')
    a = ap.parse_args()
    start = max(0.0, a.at - 0.3)
    x, total = load(a.wav, start, a.len + 0.3)
    fr = frames(x)
    if not fr: print(f'nothing recorded at {a.at:.2f} s (file is {total:.1f} s)'); return 2
    peak = max(r for r, _ in fr)
    if peak < 300:   # about -40 dB: no game sound reached the recorder
        print(f'silent around {a.at:.2f} s (peak {20 * math.log10(max(peak, 1) / 32768):.0f} dB): the recording missed the sound')
        return 2
    gate = peak * 0.05
    onset = next(i for i, (r, _) in enumerate(fr) if r >= gate)
    voiced = [i for i, (r, _) in enumerate(fr) if r >= gate]
    end = voiced[-1]
    print(f'line from {start + onset * 0.01:.2f} s to {start + end * 0.01:.2f} s ({(end - onset) * 0.01:.2f} s), '
          f'peak {20 * math.log10(peak / 32768):.0f} dB')
    if a.sound_only:
        if a.png: png(a.png, [r for r, _ in fr], [])
        print('sound: the game is playing something'); return 0
    repeats = []
    i = onset
    while i + WIN <= end:
        if sum(r for r, _ in fr[i:i + WIN]) / WIN < gate: i += 1; continue   # too quiet to judge
        best = None
        for lag in range(MINLAG, MAXLAG):
            j = i + lag
            if j + WIN > len(fr): break
            d = sum(abs(fr[i + k][0] - fr[j + k][0]) / (fr[i + k][0] + fr[j + k][0] + 1) +
                    abs(fr[i + k][1] - fr[j + k][1]) for k in range(WIN)) / WIN
            if d < 0.12 and (best is None or d < best[1]): best = (lag, d)
        if best:
            c = ncc(x, i * FR, (i + best[0]) * FR, WIN * FR)
            if c >= 0.95:
                repeats.append((i, i + best[0], c))
                i += best[0]; continue
        i += 1
    for i, j, c in repeats:
        print(f'  repeat: {start + i * 0.01:.2f} s comes again at {start + j * 0.01:.2f} s (correlation {c:.2f})')
    if a.png:
        png(a.png, [r for r, _ in fr], [(i, i + WIN) for i, _, _ in repeats] + [(j, j + WIN) for _, j, _ in repeats])
    if repeats:
        print(f'STUTTER: {len(repeats)} repeated stretch(es) in the line'); return 1
    print(f'clean: no repeated stretch in the {(end - onset) * 0.01:.2f} s line'); return 0


if __name__ == '__main__':
    sys.exit(main())
