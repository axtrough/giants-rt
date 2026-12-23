"""The frame of the signs over gates ("stronger here"), four times as large, for a texture pack.

The game's own is 32 texels wide with steps in its sides, which an upscaler only sharpens. So its shape, a box with round
corners and on two of them a point at the bottom, is measured and drawn anew: how opaque it is at each distance from the
edge is taken from its straight side.

Usage: python sign_frame.py <pack folder> <folder of export.py with global.pak's textures>
"""
import os
import subprocess
import sys

import numpy as np
from PIL import Image

# The key and whether it has the point.
FRAMES = (('76ae09c8a571e5c4', 0), ('b86d189fad31340f', 0), ('6352af1b3ae2d707', 1),
          ('2876b01edbd0b4ef', 0), ('f005ebf2c20612da', 0), ('3d7a8aeb836ec90f', 1))
TOP, BOTTOM = 13.0, 85.0  # the middle of the line, in texels


def distance(x, y, left, radius, point):
    """From the line, less than 0 inside. The right side is open: a tile or another cap goes on there."""
    qx, qy = left + radius - x, np.abs(y - (TOP + BOTTOM) / 2) - ((BOTTOM - TOP) / 2 - radius)
    box = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - radius
    if point is None:
        return box
    at, half, deep = point
    # The two sides of the point, cut off inside the box.
    sides = ((y - BOTTOM) * half + (np.abs(x - at) - half) * deep) / np.hypot(half, deep)
    return np.minimum(box, np.maximum(sides, BOTTOM - 8 - y))


def draw(profile, shape, left, radius, point, scale):
    y, x = (np.mgrid[0:shape[0] * scale, 0:shape[1] * scale] + 0.5) / scale
    return np.interp(distance(x, y, left, radius, point), *profile)


def redraw(small, pointed):
    alpha = small[..., 3].astype(float)
    # Down the last column, from outside to inside the line.
    rows = np.arange(24)
    profile = (TOP - (rows + 0.5))[::-1], alpha[rows, -1][::-1]
    points = [(at, half, deep) for at in np.arange(44, 64) for half in (7, 8, 9, 10, 11) for deep in (7, 8, 9, 10, 11)] if pointed else [None]
    def off(left, radius, point, rows=slice(None)):
        return np.abs(draw(profile, alpha.shape, left, radius, point, 1) - alpha)[rows].mean()

    _, left, radius = min((off(left, radius, None, slice(60)), left, radius)
                          for left in np.arange(12, 16, 0.25) for radius in np.arange(6, 18, 0.5))
    point = min(points, key=lambda point: off(left, radius, point))
    print(f'left {left}, radius {radius}, point {point}, {off(left, radius, point):.1f} of 255 off')
    assert off(left, radius, point) < 12, 'another shape than this knows'
    big = np.empty((alpha.shape[0] * 4, alpha.shape[1] * 4, 4))
    big[..., :3] = np.median(small[alpha > 30][:, :3], 0)
    big[..., 3] = draw(profile, alpha.shape, left, radius, point, 4)
    high, wide = alpha.shape[0] * 4, alpha.shape[1] * 4  # whole blocks of the game's, as in make_pack.py
    return np.pad(big.round().astype('u1'), ((0, -high % 16), (0, -wide % 16), (0, 0)), 'edge')


def main(pack, source):
    lines = ''
    for key, pointed in FRAMES:
        big = redraw(np.asarray(Image.open(f'{source}/{key}.dds').convert('RGBA')), pointed)
        raw = f'{pack}/{key}.raw'
        big.tofile(raw)
        if os.path.exists(f'{pack}/textures/{key}.dds'):
            os.remove(f'{pack}/textures/{key}.dds')  # to_dds writes over nothing
        lines += f'{big.shape[1]} {big.shape[0]} 3 {raw}|{pack}/textures/{key}.dds\n'
    subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), 'to_dds.exe')], input=lines, text=True, check=True)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(*sys.argv[1:])
