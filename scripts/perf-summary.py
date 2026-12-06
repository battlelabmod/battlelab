"""perf-summary.py: a table of frame time over match time from a stress run's perf.csv (board research-late-game-perf).

  python -I scripts/perf-summary.py tests/out/stress-<ts>/perf.csv [--minutes 2] [--budget-ms 16.67]

perf.csv is written by our Phobos (src/QoL/PerfDiag.cpp, YRQOL_PERFDIAG; scripts/stress.ps1 -Perf): one row per 5 s
with the average frame's parts. This groups the rows per --minutes of real time and prints, as a Markdown table:
frames per second, the average work per frame (everything but the SyncDelay wait) split into render / logic / other,
the wait that is left, the share of frames whose work went over the budget (the frame time at the game's speed:
16.67 ms = 60 fps), the slowest frame, and how many objects the match had.
"""
import csv
import sys


def main():
    a = sys.argv[1:]
    minutes, budget = 2.0, 16.67
    path = None
    i = 0
    while i < len(a):
        if a[i] == '--minutes':
            minutes = float(a[i + 1]); i += 2
        elif a[i] == '--budget-ms':
            budget = float(a[i + 1]); i += 2
        else:
            path = a[i]; i += 1
    if not path:
        sys.exit(__doc__)
    rows = list(csv.DictReader(open(path)))
    if not rows:
        sys.exit('no rows')
    over = 'over16' if budget < 25 else 'over33' if budget < 50 else 'over66'
    print('| minutes | game frame | fps | work ms | render | logic | other | wait ms | over budget | slowest ms | objects | buildings |')
    print('|---|---|---|---|---|---|---|---|---|---|---|---|')
    span = minutes * 60
    start = 0.0
    while True:
        part = [r for r in rows if start < float(r['wall_s']) <= start + span]
        if not part:
            if start > float(rows[-1]['wall_s']):
                break
            start += span
            continue
        n = sum(int(r['frames']) for r in part)
        avg = lambda k: sum(float(r[k]) * int(r['frames']) for r in part) / n
        secs = sum(int(r['frames']) / float(r['fps']) for r in part)
        work = avg('total_ms') - avg('wait_ms')
        print(f"| {start / 60:.0f}-{(start + span) / 60:.0f} | {part[-1]['frame']} | {n / max(secs, 1):.1f} | {work:.1f} | "
              f"{avg('render_ms'):.1f} | {avg('logic_ms'):.1f} | {avg('other_ms'):.1f} | {avg('wait_ms'):.1f} | "
              f"{100 * sum(int(r[over]) for r in part) / n:.1f}% | {max(float(r['max_work_ms']) for r in part):.0f} | "
              f"{max(int(r['technos']) for r in part)} | {max(int(r['buildings']) for r in part)} |")
        start += span


if __name__ == '__main__':
    main()
