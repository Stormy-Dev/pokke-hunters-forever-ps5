#!/usr/bin/env python3
"""Finds what the in-between pictures show and the game's flips do not, in a dump made with MHF_VK_DUMP +
MHF_VK_DUMP_EVERY=1 + MHF_VK_DUMP_EVEN=1 (vk_<n>_<phase>.ppm: 100 the flip, 025/050/075 the pictures between).

For each flip A -> B with its pictures between P1..P3, per pixel (luminance):
  ghost:   the picture between differs strongly from both flips and from its neighbours on both sides in the same
           direction (something there for one picture only), or differs from both flips where A and B agree
           (something drawn where neither flip has anything).
  flicker: the pixel goes up and down again across the pictures between (more than once, by a lot).
Prints the worst flips and writes, for each, a strip (A, P1, P2, P3, B and a map of the pixels found) as PNG.
Needs numpy and pillow."""
import argparse, glob, os, re
import numpy as np
from PIL import Image

SHRINK = 4

def load(path):
    """The picture, and its luminance averaged over SHRINK x SHRINK blocks (a texture's fine detail shimmers as it
    moves; what is looked for is larger: a piece in the wrong place, a cloud of dust coming and going)."""
    a = np.asarray(Image.open(path), dtype=np.float32)
    l = 0.299 * a[..., 0] + 0.587 * a[..., 1] + 0.114 * a[..., 2]
    h, w = l.shape[0] // SHRINK * SHRINK, l.shape[1] // SHRINK * SHRINK
    return a, l[:h, :w].reshape(h // SHRINK, SHRINK, w // SHRINK, SHRINK).mean(axis=(1, 3))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('folder')
    ap.add_argument('--top', type=int, default=12)
    ap.add_argument('--threshold', type=float, default=40.0)
    ap.add_argument('--out', default=None)
    ap.add_argument('--shrink', type=int, default=4)
    ap.add_argument('--alt', type=float, default=4.0, help='alternating: the least change from flip to flip')
    ap.add_argument('--hud', default='', help='x0,y0,x1,y1;... regions to leave out (fractions of the picture)')
    args = ap.parse_args()
    global SHRINK
    SHRINK = args.shrink
    files = sorted(glob.glob(os.path.join(args.folder, 'vk_*_*.ppm')))
    seq = [(int(m.group(1)), int(m.group(2)), f) for f in files for m in [re.search(r'vk_(\d+)_(\d+)\.ppm$', f)] if m]
    groups = []  # (A, [P...], B)
    last_flip = None
    between = []
    for n, phase, f in seq:
        if phase == 100:
            if last_flip is not None and len(between) >= 1: groups.append((last_flip, between, f))
            last_flip, between = f, []
        elif phase < 100:
            between.append(f)
        else:
            last_flip, between = None, []
    out = args.out or os.path.join(args.folder, 'check')
    os.makedirs(out, exist_ok=True)
    T = args.threshold
    results = []
    mask = None
    for a_path, ps, b_path in groups:
        A, a = load(a_path)
        B, b = load(b_path)
        lum = [a] + [load(p)[1] for p in ps] + [b]
        s = np.stack(lum)  # k+2, h, w
        if mask is None:
            mask = np.ones(a.shape, bool)
            for r in filter(None, args.hud.split(';')):
                x0, y0, x1, y1 = (float(v) for v in r.split(','))
                h, w = a.shape
                mask[int(y0 * h):int(y1 * h), int(x0 * w):int(x1 * w)] = False
        agree = np.abs(a - b) < T / 2
        ghost = np.zeros(a.shape, bool)
        for i in range(1, s.shape[0] - 1):
            p = s[i]
            far = (np.abs(p - a) > T) & (np.abs(p - b) > T)
            spike = ((p - s[i - 1]) * (p - s[i + 1]) > T * T) & (np.abs(p - s[i - 1]) > T) & (np.abs(p - s[i + 1]) > T)
            ghost |= far & (spike | agree)
        d = np.diff(s, axis=0)
        big = np.abs(d) > T
        turns = ((d[1:] * d[:-1]) < 0) & big[1:] & big[:-1]
        flicker = turns.sum(axis=0) >= 2
        ghost &= mask
        flicker &= mask
        moved = ((np.abs(a - b) > T) & mask).sum()
        results.append((int(ghost.sum()), int(flicker.sum()), int(moved), a_path, ps, b_path, ghost, flicker))
    # Alternating: the flips themselves going back and forth (A, B, A again), a block at a time.
    flips = [g[0] for g in groups] + ([groups[-1][2]] if groups else [])
    alt_total, alt_flips = 0, []
    prev = [load(f)[1] for f in flips[:2]]
    for i in range(2, len(flips)):
        c = load(flips[i])[1]
        a, b = prev
        alt = (np.abs(a - b) > args.alt) & (np.abs(b - c) > args.alt) & (np.abs(a - c) < args.alt / 3) & ((b - a) * (b - c) > 0)
        if mask is not None: alt &= mask
        alt_total += int(alt.sum())
        alt_flips.append((int(alt.sum()), flips[i - 1]))
        prev = [b, c]
    alt_flips.sort(reverse=True)
    print(f'alternating flips: {alt_total} block-pixels in all; worst: ' + ', '.join(f'{os.path.basename(f)[3:9]} {n}' for n, f in alt_flips[:6]))
    print(f'{len(groups)} flips; ghost pixels: total {sum(r[0] for r in results)}, flips with > 50: '
          f'{sum(r[0] > 50 for r in results)}; flicker pixels: total {sum(r[1] for r in results)}, flips with > 50: '
          f'{sum(r[1] > 50 for r in results)}')
    for kind, key in (('ghost', 0), ('flicker', 1)):
        worst = sorted(results, key=lambda r: -r[key])[:args.top]
        for rank, r in enumerate(worst):
            if r[key] == 0: break
            name = os.path.basename(r[3])[3:9]
            print(f'{kind:7s} {r[key]:6d} px  (moved {r[2]:6d})  flip {name}')
            pics = [Image.open(p) for p in [r[3]] + r[4] + [r[5]]]
            m = (r[6] if key == 0 else r[7])
            overlay = np.asarray(pics[-1]).copy()
            big = np.kron(m, np.ones((SHRINK, SHRINK), bool))
            overlay[:big.shape[0], :big.shape[1]][big] = [255, 0, 255]
            pics.append(Image.fromarray(overlay))
            w, h = pics[0].size
            ys, xs = np.nonzero(m)
            cx, cy = (int(xs.mean()) * SHRINK, int(ys.mean()) * SHRINK) if len(xs) else (w // 2, h // 2)
            cw, ch = min(w, 320), min(h, 240)
            x0, y0 = max(0, min(w - cw, cx - cw // 2)), max(0, min(h - ch, cy - ch // 2))
            strip = Image.new('RGB', (cw * 3, ch * 2))
            for i, p in enumerate(pics[:6]):
                strip.paste(p.crop((x0, y0, x0 + cw, y0 + ch)), ((i % 3) * cw, (i // 3) * ch))
            strip.save(os.path.join(out, f'{kind}_{rank:02d}_{name}.png'))

if __name__ == '__main__':
    main()
