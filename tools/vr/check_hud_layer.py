"""Round 7 HUD layer checks on one capture run directory.

python tools/vr/check_hud_layer.py <run dir>   (needs numpy and Pillow)

Reads sequence.txt to find neutral-on / neutral-off / identity captures in cap/.
Writes review PNGs to <run dir>/review and prints the measurements.
"""
import sys, re, math, pathlib
import numpy as np
from PIL import Image

run = pathlib.Path(sys.argv[1])
cap = run / 'cap'
review = run / 'review'
review.mkdir(exist_ok=True)
shots = {}
for line in (run / 'sequence.txt').read_text().splitlines():
    label = line.split('|')[0]
    left = line.split()[-1]
    shots[label] = pathlib.Path(left).name[:-len('-left.txt')]


def load(name):
    p = cap / name
    if not p.exists():
        return None
    return np.asarray(Image.open(p)).astype(np.float64)


def lin(c):
    c = c / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def enc(l):
    l = np.clip(l, 0, 1)
    return np.where(l <= 0.0031308, l * 12.92, 1.055 * l ** (1 / 2.4) - 0.055) * 255.0


def save(arr, name):
    Image.fromarray(np.clip(np.rint(arr), 0, 255).astype(np.uint8)).save(review / name)


on, off = shots.get('neutral-on'), shots.get('neutral-off')
for eye in ('left', 'right'):
    a, b = load(f'{on}-{eye}.ppm'), load(f'{off}-{eye}.ppm')
    if a is not None and b is not None:
        print(f'world {eye} eye, HUD layer on vs off: changed pixels {int(np.any(a != b, axis=2).sum())} of {a.shape[0]*a.shape[1]}')
on2 = shots.get('neutral-on2')
if on2:
    a, b = load(f'{on}-left.ppm'), load(f'{on2}-left.ppm')
    print('repeat neutral left eye identical:', bool(np.array_equal(a, b)))

hud = load(f'{on}-hud.ppm')
alpha = load(f'{on}-hud-alpha.pgm')
black = load(f'{on}-hud-black.ppm')
white = load(f'{on}-hud-white.ppm')
canon = load(f'{on}-canonical.ppm')
h = 480
if hud is not None:
    a = alpha[:h] / 255.0
    print(f'HUD layer: {hud.shape[1]}x{hud.shape[0]}, transparent {np.mean(a == 0)*100:.2f}%, opaque {np.mean(a >= 0.999)*100:.2f}%, partial {np.mean((a > 0) & (a < 0.999))*100:.2f}%')
    # straight colour for review over checkerboard and grey
    yy, xx = np.mgrid[0:h, 0:hud.shape[1]]
    checker = np.where(((yy // 16) + (xx // 16)) % 2, 200.0, 90.0)[..., None].repeat(3, 2)
    over = enc(lin(hud[:h]) + (1 - a[..., None]) * lin(checker))
    save(over, 'hud-over-checker.png')
    save(np.dstack([hud[:h], alpha[:h]]), 'hud-premultiplied-rgba.png')
    save(np.dstack([alpha] * 3), 'hud-alpha.png')
    # The black pass itself must equal the solved layer over black, the white pass over white.
    rb = enc(lin(hud[:h]))
    rw = enc(lin(hud[:h]) + (1 - a[..., None]))
    print(f'solve over black: MAE {np.mean(np.abs(rb - black)):.4f}, max {np.max(np.abs(rb - black)):.1f}')
    print(f'solve over white: MAE {np.mean(np.abs(rw - white)):.4f}, max {np.max(np.abs(rw - white)):.1f}')

ident = shots.get('identity')
if ident and hud is not None:
    canon = load(f'{ident}-canonical.ppm')
    world = load(f'{ident}-left.ppm')
    if canon is not None and world is not None:
        H, W = canon.shape[:2]
        small = np.asarray(Image.fromarray(world.astype(np.uint8)).resize((W, H), Image.BILINEAR)).astype(np.float64)
        hud_i = load(f'{ident}-hud.ppm')
        a_i = load(f'{ident}-hud-alpha.pgm')[:h] / 255.0
        hud_i = hud_i[:h]
        if (W, H) != (hud_i.shape[1], hud_i.shape[0]):
            print('canonical size differs from the HUD layer', W, H)
        linear = enc(lin(hud_i) + (1 - a_i[..., None]) * lin(small))
        display = black_i = load(f'{ident}-hud-black.ppm')
        # display-space source-over: black pass + (1-a) * world
        display = black_i + (1 - a_i[..., None]) * small
        for name, comp in (('linear-light', linear), ('display-space', display)):
            d = np.abs(comp - canon)
            mask = a_i > 0
            print(f'recomposite ({name}) vs flat frame: MAE {d.mean():.4f}/255, max {d.max():.0f}, HUD pixels MAE {d[mask].mean() if mask.any() else 0:.4f}, '
                  f'pixels off by >8: {int((d.max(axis=2) > 8).sum())}')
        save(np.concatenate([canon, linear], axis=1), 'flat-vs-recomposite.png')
        save(np.abs(linear - canon) * 8, 'recomposite-diff-x8.png')
        # world without the HUD vs flat: shows what the HUD covered
        save(np.concatenate([canon, small], axis=1), 'flat-vs-identity-world.png')


def quat_rot(q, v):
    x, y, z, w = q
    u = np.array([x, y, z])
    t = 2 * np.cross(u, v)
    return v + w * t + np.cross(u, t)


def as_seen(prefix, eye, distance=1.5, width_deg=40.0, aspect=16 / 9):
    """Composite the HUD quad into one eye picture the way the compositor places it."""
    img = load(f'{prefix}-{eye}.ppm')
    side = (cap / f'{prefix}-{eye}.txt').read_text().split('\n')
    other = (cap / f'{prefix}-{"right" if eye == "left" else "left"}.txt').read_text().split('\n')
    def parse(lines, key):
        for l in lines:
            if l.startswith(key + ' '):
                return [float(v) for v in l.split()[1:]]
    fov = parse(side, 'fov')
    pose = parse(side, 'pose')
    pose_o = parse(other, 'pose')
    for l in side:
        if l.startswith('hud_layer'):
            aspect = float(l.split()[-1])
    q = np.array(pose[:4]); p = np.array(pose[4:7]); p_o = np.array(pose_o[4:7])
    mid = (p + p_o) / 2
    fwd = quat_rot(q, np.array([0, 0, -1.0]))
    yaw = math.atan2(-fwd[0], -fwd[2]); pitch = math.asin(max(-1, min(1, fwd[1])))
    right = np.array([math.cos(yaw), 0, -math.sin(yaw)])
    f = np.array([-math.cos(pitch) * math.sin(yaw), math.sin(pitch), -math.cos(pitch) * math.cos(yaw)])
    up = np.cross(right, f)
    centre = mid + distance * f
    qw = 2 * distance * math.tan(math.radians(width_deg / 2)); qh = qw / aspect
    Hh, Ww = img.shape[:2]
    l, r, u, d = fov
    xs = np.tan(l) + (np.arange(Ww) + 0.5) / Ww * (np.tan(r) - np.tan(l))
    ys = np.tan(u) - (np.arange(Hh) + 0.5) / Hh * (np.tan(u) - np.tan(d))
    X, Y = np.meshgrid(xs, ys)
    dirs = np.stack([X, Y, -np.ones_like(X)], -1)
    dirs = quat_rot(q, dirs.reshape(-1, 3)).reshape(Hh, Ww, 3)
    denom = dirs @ f
    t = ((centre - p) @ f) / denom
    hit = p + dirs * t[..., None]
    rel = hit - centre
    s = rel @ right / qw + 0.5
    v = 0.5 - rel @ up / qh
    inside = (s >= 0) & (s < 1) & (v >= 0) & (v < 1) & (t > 0)
    hud_p = load(f'{prefix}-hud.ppm')[:h]
    a_p = load(f'{prefix}-hud-alpha.pgm')[:h] / 255.0
    sx = np.clip((s * hud_p.shape[1]).astype(int), 0, hud_p.shape[1] - 1)
    sy = np.clip((v * h).astype(int), 0, h - 1)
    out = img.copy()
    src = lin(hud_p[sy, sx]); al = a_p[sy, sx][..., None]
    comp = enc(src + (1 - al) * lin(img))
    out[inside] = comp[inside]
    return out


if on:
    try:
        L = as_seen(on, 'left'); R = as_seen(on, 'right')
        save(L, 'as-seen-left.png'); save(R, 'as-seen-right.png')
        both = np.concatenate([L, R], axis=1)
        Image.fromarray(np.clip(both, 0, 255).astype(np.uint8)).resize((both.shape[1] // 2, both.shape[0] // 2), Image.LANCZOS).save(review / 'as-seen-pair-half.png')
        c = load(f'{on}-canonical.ppm')
        if c is not None:
            save(c, 'flat.png')
    except Exception as e:  # keep the other measurements
        print('as-seen composite failed:', e)
yaw = shots.get('yaw30')
if yaw:
    try:
        save(as_seen(yaw, 'left'), 'as-seen-yaw30-left.png')
    except Exception as e:
        print('yaw composite failed:', e)
