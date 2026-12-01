"""Composite a round 8 capture as the headset shows it, one picture per eye.

    python composite_layers.py CAPTURE_DIR [--size 864] [--out DIR]

Each capture that has an xr-<time>-layers.txt sidecar gets xr-<time>-seen-left.png,
-seen-right.png and -review.png (the flat game's frame, then both eyes). Every eye
pixel is a ray from that eye's submitted view. The layers go in submission order:
the projection (the eye pictures, or the black fade cell), the cinema's projection
(its own views onto the screen), then quads (HUD, crosshair, dim, panel, fade) hit
on their planes. Blending is premultiplied in linear light, as the compositor does
with an sRGB swapchain. Needs numpy and Pillow.
"""
import argparse
import pathlib

import numpy as np
from PIL import Image


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055)


def rotate(q, v):
    x, y, z, w = q
    m = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    return v @ m.T


def inverse_rotate(q, v):
    return rotate((-q[0], -q[1], -q[2], q[3]), v)


def load(path):
    return np.asarray(Image.open(path).convert('RGB'), dtype=np.float64) / 255.0 if path.exists() else None


def sample(image, u, v, mask):
    h, w = image.shape[:2]
    x = np.clip((u * w).astype(int), 0, w - 1)
    y = np.clip((v * h).astype(int), 0, h - 1)
    out = np.zeros(u.shape + (image.shape[2],) if image.ndim == 3 else u.shape)
    out[mask] = image[y[mask], x[mask]]
    return out


def parse(path):
    layers, header = [], {}
    for line in path.read_text().splitlines():
        t = line.split()
        if t[0] == 'shown':
            header = {t[i]: float(t[i + 1]) for i in range(0, len(t) - 1, 2)}
            continue
        item = {'kind': t[0], 'source': t[1]}
        i = 2
        while i < len(t):
            key = t[i]
            n = {'eye': 1, 'rect': 4, 'pose': 7, 'fov': 4, 'size': 2}[key]
            item[key] = [float(v) for v in t[i + 1:i + 1 + n]]
            i += 1 + n
        layers.append(item)
    return header, layers


def composite(cap, time, size):
    header, layers = parse(cap / f'xr-{time}-layers.txt')
    eyes_img = [load(cap / f'xr-{time}-{name}.ppm') for name in ('left', 'right')]
    hud = load(cap / f'xr-{time}-hud.ppm')
    hud_alpha = cap / f'xr-{time}-hud-alpha.pgm'
    hud_alpha = np.asarray(Image.open(hud_alpha), dtype=np.float64) / 255.0 if hud_alpha.exists() else None
    panel = load(cap / f'xr-{time}-panel.ppm')
    seen = []
    for eye in (0, 1):
        base = [l for l in layers if l['kind'] == 'projection' and l['source'] in ('eyes', 'black') and int(l['eye'][0]) == eye][0]
        q, p = base['pose'][:4], np.array(base['pose'][4:])
        left, right, up, down = (np.tan(a) for a in base['fov'])
        u = (np.arange(size) + 0.5) / size
        gx, gy = np.meshgrid(left + u * (right - left), up - u * (up - down))
        local = np.stack([gx, gy, -np.ones_like(gx)], -1)
        direction = rotate(q, local)
        colour = np.zeros((size, size, 3))
        everywhere = np.ones((size, size), bool)
        for layer in layers:
            if layer['kind'] == 'projection' and layer.get('eye', [-1])[0] != eye:
                continue
            if layer['kind'] == 'projection' and layer['source'] == 'eyes':
                if eyes_img[eye] is not None:
                    colour = srgb_to_linear(sample(eyes_img[eye], (gx - left) / (right - left), (up - gy) / (up - down), everywhere))
            elif layer['kind'] == 'projection' and layer['source'] == 'black':
                colour[:] = 0
            elif layer['kind'] == 'projection' and layer['source'] == 'cinema':
                d = inverse_rotate(layer['pose'][:4], direction)
                l2, r2, u2, d2 = (np.tan(a) for a in layer['fov'])
                ahead = d[..., 2] < 0
                tx = np.where(ahead, d[..., 0] / -np.where(ahead, d[..., 2], -1), 0)
                ty = np.where(ahead, d[..., 1] / -np.where(ahead, d[..., 2], -1), 0)
                hit = ahead & (tx >= l2) & (tx <= r2) & (ty >= d2) & (ty <= u2)
                if eyes_img[eye] is not None:
                    picture = srgb_to_linear(sample(eyes_img[eye], (tx - l2) / (r2 - l2), (u2 - ty) / (u2 - d2), hit))
                    colour[hit] = picture[hit]
            elif layer['kind'] == 'quad':
                qq, pp = layer['pose'][:4], np.array(layer['pose'][4:])
                w, h = layer['size']
                o = inverse_rotate(qq, (p - pp)[None, :])[0]
                d = inverse_rotate(qq, direction)
                with np.errstate(divide='ignore', invalid='ignore'):
                    t = -o[2] / d[..., 2]
                hx, hy = o[0] + t * d[..., 0], o[1] + t * d[..., 1]
                hit = (t > 0) & (np.abs(hx) <= w / 2) & (np.abs(hy) <= h / 2)
                su, sv = (hx + w / 2) / w, (h / 2 - hy) / h
                rx, ry, rw, rh = layer['rect']
                if layer['source'] in ('fade', 'dim'):
                    level = min(64, int(rx) // 8) / 64.0
                    white = ry >= 8
                    src = np.full(colour.shape, level if white else 0.0)
                    alpha = np.full(colour.shape[:2], level)
                elif layer['source'] == 'panel' and panel is not None:
                    src = srgb_to_linear(sample(panel, su, sv, hit))
                    alpha = np.ones(colour.shape[:2])
                elif layer['source'] in ('hud', 'crosshair') and hud is not None and hud_alpha is not None:
                    H, W = hud.shape[:2]
                    uu, vv = (rx + su * rw) / W, (ry + sv * rh) / H
                    src = srgb_to_linear(sample(hud, uu, vv, hit))
                    alpha = sample(hud_alpha, uu, vv, hit)
                else:
                    continue
                a = np.where(hit, alpha, 0.0)[..., None]
                colour = np.where(hit[..., None], src + (1 - a) * colour, colour)
        seen.append(Image.fromarray((linear_to_srgb(colour) * 255 + 0.5).astype(np.uint8)))
    return header, seen


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('cap', type=pathlib.Path)
    parser.add_argument('--size', type=int, default=864)
    parser.add_argument('--out', type=pathlib.Path)
    args = parser.parse_args()
    out = args.out or args.cap
    out.mkdir(parents=True, exist_ok=True)
    for sidecar in sorted(args.cap.glob('xr-*-layers.txt')):
        time = sidecar.name[3:-len('-layers.txt')]
        header, seen = composite(args.cap, time, args.size)
        for name, image in zip(('left', 'right'), seen):
            image.save(out / f'xr-{time}-seen-{name}.png')
        flat = None
        for name in ('canonical', 'panel'):
            path = args.cap / f'xr-{time}-{name}.ppm'
            if path.exists():
                flat = Image.open(path).convert('RGB')
                break
        tiles = ([flat.resize((args.size * 16 // 9, args.size))] if flat else []) + seen
        sheet = Image.new('RGB', (sum(t.width for t in tiles) + 8 * (len(tiles) - 1), args.size))
        x = 0
        for tile in tiles:
            sheet.paste(tile, (x, 0))
            x += tile.width + 8
        sheet.save(out / f'xr-{time}-review.png')
        print(time, 'shown', int(header.get('shown', -1)), 'world', int(header.get('world', 0)),
              'fade %.3f' % header.get('fade', 0), 'flat' if flat else 'no-flat')


if __name__ == '__main__':
    main()
