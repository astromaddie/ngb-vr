#!/usr/bin/env python3
"""Renderer hitch attribution from an NGB_VR_HITCH_TRACE file (docs/VR_ARCHITECTURE.md, Renderer Hitches).

usage: hitch_trace.py RUN_DIR [START_S_BEFORE_END END_S_BEFORE_END]
RUN_DIR holds trace.txt. The window is counted back from the last sealed frame (default 70 s to 6 s before it).
"""
import sys, bisect, collections, statistics as st
d = sys.argv[1]
a_back = float(sys.argv[2]) if len(sys.argv) > 2 else 70
b_back = float(sys.argv[3]) if len(sys.argv) > 3 else 6
ev = collections.defaultdict(list)
for line in open(d + '/trace.txt', errors='replace'):
    p = line.split()
    if len(p) < 3: continue
    try: ev[p[0]].append([int(x) for x in p[1:]])
    except ValueError: pass
S = ev['S']
if not S: sys.exit('no seals')
end = S[-1][0]
t0, t1 = end - a_back * 1e9, end - b_back * 1e9
play = [s for s in S if t0 <= s[0] <= t1]
dur_s = (t1 - t0) / 1e9
def overlap(kind, a, b):
    tot = 0; n = 0; big = 0
    for e in ev[kind]:
        s, du = e[0], e[1]
        if s + du < a or s > b: continue
        o = min(b, s + du) - max(a, s)
        if o > 0: tot += o; n += 1; big = max(big, du)
    return tot / 1e6, n, big / 1e6
print(f'play window {dur_s:.0f} s, frames sealed {len(play)} ({len(play)/dur_s:.2f}/s)')
lat = sorted(s[1] / 1e6 for s in play)
print(f'renderer lateness ms: median {lat[len(lat)//2]:.1f} p90 {lat[len(lat)*9//10]:.1f} max {lat[-1]:.1f}')
gl = sorted(s[2] / 1e6 for s in play)
print(f'guest lateness ms: median {gl[len(gl)//2]:.1f} p90 {gl[len(gl)*9//10]:.1f} max {gl[-1]:.1f}')
# hitches: frames over 20 ms; a run of them counts once (the first)
hitches = []
prev_hitch = False
for s in play:
    h = s[1] > 20e6
    if h and not prev_hitch: hitches.append(s)
    prev_hitch = h
over = [s for s in play if s[1] > 20e6]
print(f'frames over 20 ms: {len(over)} ({len(over)/dur_s*60:.0f}/min), hitch episodes {len(hitches)} ({len(hitches)/dur_s*60:.1f}/min)')
# whole-window renderer budget
for k, name in [('B', 'game batches'), ('X', 'xr frames'), ('E', '  eye/hud targets'), ('I', 'idle >1ms'), ('F', 'fence waits'),
                ('Q', 'queue submits'), ('P', 'pipeline builds'), ('K', 'match worker'), ('G', 'guest waits')]:
    tot, n, big = overlap(k, t0, t1)
    print(f'{name:18} {tot/dur_s:7.1f} ms/s  n {n/dur_s:6.1f}/s  biggest {big:.1f} ms')
for site in (1, 2, 3):
    for eye in (0, 1):
        sel = [e for e in ev['F'] if e[2] == site and e[3] == eye and t0 <= e[0] <= t1]
        if sel: print(f'  fence site {site} eye-context {eye}: {len(sel)} waits, {sum(e[1] for e in sel)/1e6/dur_s:.1f} ms/s, max {max(e[1] for e in sel)/1e6:.1f}')
# per over-20 frame: renderer activity between record and seal
cls = collections.Counter(); rows = []
for s in over:
    a, b = s[0] - s[1], s[0]
    span = (b - a) / 1e6
    parts = {k: overlap(k, a, b)[0] for k in 'BXIFPG'}
    busy = parts['B'] + parts['X']
    top = max(('batches', parts['B'] - parts['F']), ('xr', parts['X']), ('idle', parts['I']), ('fence', parts['F']), ('pipeline', parts['P']), key=lambda x: x[1])
    cls[top[0]] += 1
    rows.append((span, parts, busy))
print('over-20 frames by largest share of their record->seal span:', dict(cls))
sp = [r[0] for r in rows]
if rows:
    print(f'  span median {st.median(sp):.1f} ms; batches {st.median(r[1]["B"] for r in rows):.1f}, xr {st.median(r[1]["X"] for r in rows):.1f}, idle {st.median(r[1]["I"] for r in rows):.1f}, fence {st.median(r[1]["F"] for r in rows):.1f}, pipeline {st.median(r[1]["P"] for r in rows):.1f}, renderer busy {st.median(r[2]/r[0] for r in rows)*100:.0f}%')
# per second: renderer busy share, seals, guest waits
print('per second: t  seals  late>20  batches_ms  xr_ms  idle_ms  fence_ms  pipe_ms  guestwait_ms  cpu/khz')
U = [u for u in ev['U'] if t0 <= u[0] <= t1]
t = t0
while t + 1e9 <= t1 + 1:
    n = [s for s in play if t <= s[0] < t + 1e9]
    u = [x for x in U if t <= x[0] < t + 1e9]
    cpu = ','.join(f'{x[5]}/{x[6]//1000}' for x in u)
    print(f'{(t-t0)/1e9:4.0f} {len(n):3d} {sum(1 for s in n if s[1] > 20e6):3d} {overlap("B", t, t+1e9)[0]:7.1f} {overlap("X", t, t+1e9)[0]:6.1f} {overlap("I", t, t+1e9)[0]:6.1f} {overlap("F", t, t+1e9)[0]:6.1f} {overlap("P", t, t+1e9)[0]:6.1f} {overlap("G", t, t+1e9)[0]:6.1f}  {cpu}')
    t += 1e9
Uall = ev['U']
if len(Uall) > 2:
    x0, x1 = Uall[0], Uall[-1]
    wall = (x1[0] - x0[0]) / 1e9
    print(f'renderer thread over run: cpu {(x1[1]+x1[2]-x0[1]-x0[2])/1e6/wall*100:.0f}% of a core, voluntary switches {(x1[3]-x0[3])/wall:.0f}/s, involuntary {(x1[4]-x0[4])/wall:.0f}/s')
    print('renderer cores seen:', collections.Counter(u[5] for u in Uall).most_common())
V = ev['V']
if len(V) > 2:
    print('guest cores seen:', collections.Counter(u[5] for u in V).most_common())
