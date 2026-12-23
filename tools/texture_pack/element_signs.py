"""The white symbols of the elements on the signs ("Life is stronger here"), four times as large, for a texture pack.

The game's own are 70 texels wide, and an upscaler makes jagged edges and cracked lines of them. The game has the same
symbols nearly three times as large, as glass: their outline is laid over the small one where it fits best and drawn
anew. The small one stays the measure: the outline (stroke) and the glow get, at each distance from the edge, what the
small ones have there. Only the star (magic) has gaps in the glass which the small one has not: they are filled.

Usage: python element_signs.py <pack folder> <folder of export.py with global.pak's textures> [<preview.png>]
"""
import os
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

# Glass, symbol, stroke, glow.
SIGNS = {
    'earth': ('16361277a257d887', 'dd0bfdb76c5aa795', '739a553fb58650b6', 'd2413e55afa66e6a'),
    'air': ('9becad920acec6e9', '68e0e114cab9eeca', 'e2d941d833202312', 'fe37d1ec4d89b30e'),
    'fire': ('70539eec0b73f746', '570430a880b3578d', '2e4969c206d6de23', '28605b8b06aab136'),
    'life': ('9a3dcbd708f9a5aa', 'c40c3dc95acc0bb0', 'dd5bf8162f9b44b8', '583a1efef2323463'),
    'location': ('4ae38df1365e4dfc', 'ee84fced948ba8e8', None, 'c7a581c3d7cdfec2'),
    'magic': ('f59de83b9b895e38', '6d70d082451b4808', '2aaec6e7075f48a7', '9723047741a091c2'),
    'magicitem': ('aae1ae4e33ad2204', '29793a42a95ac16a', None, 'bf273e0a579d7d0a'),
    'pet': ('91af94bd8e7e963a', 'f8925cc553d15e14', None, '4a8a1d2d94e9dae0'),
    'tech': ('ce43e604aeaf92f4', '68d2f68f8e62ee3a', 'f54d32776e62e9a9', '71966bc4dbaca693'),
    'undead': ('fa16ac3069920cf6', 'deceb0fcd477b8ba', '2f0f70a547d33168', 'c5da0ee9466e23df'),
    'water': ('019eceb99f5a0128', '6457d0ff46611b40', '8e46a468f62ef5b4', 'bf3a3d65f6a9cbc3'),
}
SMALL, FINE = 128, 1024  # the game's size, and the one it is drawn in before it is made 512


def sized(a, size, how=Image.BICUBIC):
    return np.asarray(Image.fromarray(a.astype('f4')).resize((size, size), how))


def blur(a, sigma):
    r = int(3 * sigma) + 1
    k = np.exp(-(np.arange(-r, r + 1) / sigma) ** 2 / 2)
    k /= k.sum()
    for _ in range(2):
        a = np.apply_along_axis(np.convolve, 0, np.pad(a, ((r, r), (0, 0)), 'edge'), k, 'valid').T
    return a


def laid(glass, p, size):
    """The glass, `p` = scale and shift in parts of the picture across and down, laid over the small symbol."""
    n = glass.shape[0]
    sx, sy, tx, ty = p
    m = (n / size / sx, 0, (0.5 - (0.5 + tx) / sx) * n, 0, n / size / sy, (0.5 - (0.5 + ty) / sy) * n)
    return np.asarray(Image.fromarray(glass.astype('f4')).transform((size, size), Image.AFFINE, m, Image.BICUBIC))


def filled(glass):
    """Without the gaps inside: what the outside does not reach."""
    wall = Image.fromarray(((sized(glass, 512) > 0.2) * 255).astype('u1')).copy()  # else the fill is lost
    ImageDraw.floodfill(wall, (0, 0), 128)
    inside = Image.fromarray(((np.asarray(wall) != 128) * 255).astype('u1')).filter(ImageFilter.MinFilter(5))
    return np.maximum(glass, sized(np.asarray(inside) / 255, 256, Image.BOX))  # over the walls too, but for the rim


def fit(glass, small):
    """Scale, shift and threshold with which the glass is most like the small symbol, and how far off it still is."""
    best = None
    for level in (0.12, 0.2, 0.3, 0.4, 0.5):
        shape = blur(np.clip((sized(glass, 512) - level) * 8 + 0.5, 0, 1), 2)

        def off(p):
            return np.abs(sized(laid(shape, p, 512), SMALL, Image.BOX) - small).sum() / small.sum()

        # The first guess: where the two are and how wide.
        def spread(a):
            y, x = (np.mgrid[0:len(a), 0:len(a)] + 0.5) / len(a)
            mx, my = (a * x).sum() / a.sum(), (a * y).sum() / a.sum()
            return mx, my, np.sqrt((a * (x - mx) ** 2).sum() / a.sum()), np.sqrt((a * (y - my) ** 2).sum() / a.sum())

        (ax, ay, aw, ah), (bx, by, bw, bh) = spread(shape), spread(small)
        sx, sy = bw / aw, bh / ah
        p, step = [sx, sy, bx - 0.5 - (ax - 0.5) * sx, by - 0.5 - (ay - 0.5) * sy], 0.02
        now = off(p)
        while step > 0.0004:
            for i in range(4):
                for way in (step, -step):
                    q = list(p)
                    q[i] += way
                    if off(q) < now:
                        now, p = off(q), q
                        break
                else:
                    continue
                break
            else:
                step /= 2
        if best is None or now < best[0]:
            best = now, p, level
    return best


def distance(inside):
    """From the shape's edge, in the picture's own texels, less than 0 inside; exact up to 160, enough for the glow."""
    n, far = len(inside), 1e4

    def to(there):
        down = np.full((n, n), far)
        for rows in (range(n), range(n - 1, -1, -1)):
            run = np.full(n, far)
            for y in rows:
                run = np.where(there[y], 0, run + 1)
                down[y] = np.minimum(down[y], run)
        out = down ** 2
        for d in range(1, 160):
            out[:, d:] = np.minimum(out[:, d:], down[:, :-d] ** 2 + d * d)
            out[:, :-d] = np.minimum(out[:, :-d], down[:, d:] ** 2 + d * d)
        return np.sqrt(out)

    return np.where(inside, 0.5 - to(~inside), to(inside) - 0.5)


def by_distance(small, far, soft, borrowed=None):
    """What `small` has at each distance from the edge, drawn large, and the slow rest (a glow stronger below)."""
    at = sized(far, SMALL, Image.BOX)
    steps = np.arange(-40, 160, 4.0)  # half a texel of the small one
    near = np.abs(at[None] - steps[:, None, None])
    weight = np.maximum(0, 1 - near / 4)
    known = weight.sum((1, 2)) > 0.5
    curve = np.array([(w * small).sum() / w.sum() for w in weight[known]])
    known, curve = borrowed or (known, curve)
    big = np.interp(far, steps[known], curve)
    if soft:
        big = big + sized(blur(small - sized(big, SMALL, Image.BOX), 2.5), FINE)
    return big, (known, curve)


def redraw(glass, small, stroke, glow, name, strokes={}):
    if name == 'magic':
        glass = filled(glass)
    off, p, level = fit(glass, small)
    assert off < 0.35, 'another shape than this knows'
    far = blur(distance(laid(sized(glass, FINE), p, FINE) > level), 2)
    if name != 'location':  # its thin lines are paler instead
        low, high = -12.0, 12.0  # as much of the picture white as in the small one
        for _ in range(12):
            wider = (low + high) / 2
            low, high = (wider, high) if np.clip(0.5 - (far - wider) / 4, 0, 1).mean() < small.mean() else (low, wider)
        far = far - wider
    # The edge as wide as one texel of the pack's: the small one's is four of them.
    fill = np.clip(0.5 - far / 4, 0, 1)
    # Lines thinner than the small one could show are paler there: as pale here.
    pale = sized(blur(small, 1.5), FINE) / np.maximum(sized(blur(sized(fill, SMALL, Image.BOX), 1.5), FINE), 0.05)
    out = [fill * np.clip(pale, 0, 1) if name == 'location' else fill]
    # The spiral lies a little beside the small one in places, which would blur its stroke: that of the mountain, alike.
    out.append(None)
    if stroke is not None:
        out[1], strokes[name] = by_distance(stroke, far, False, strokes['earth'] if name == 'air' else None)
    out.append(by_distance(glow, far, True)[0])
    print(f'{name}: glass {off:.3f} off, drawn ' + ' '.join(
        f'{np.abs(sized(b, SMALL, Image.BOX) - a).mean() * 255:.1f}' for a, b in zip((small, stroke, glow), out) if a is not None) + ' of 255 off')
    return out


def main(pack, source, preview=None):
    def load(key):
        return np.asarray(Image.open(f'{source}/{key}.dds').convert('RGBA')).astype(float)

    lines, sheet = '', []
    for name, (glass, *keys) in SIGNS.items():
        g = load(glass)
        olds = [None if k is None else load(k) for k in keys]
        news = redraw(g[..., :3].min(-1) * g[..., 3] / 255 ** 2, *(None if o is None else o[..., 3] / 255 for o in olds), name)
        for key, old, new in zip(keys, olds, news):
            if key is None:
                continue
            alpha = np.clip(sized(new, 512, Image.BOX), 0, 1) * 255
            big = np.empty((512, 512, 4))
            big[..., :3] = np.median(old[old[..., 3] > 200][:, :3], 0)
            big[..., 3] = alpha
            sheet.append((old[::-1, :, 3], alpha[::-1]))
            raw, dds = f'{pack}/{key}.raw', f'{pack}/textures/{key}.dds'
            big.round().astype('u1').tofile(raw)
            if os.path.exists(dds):
                os.remove(dds)  # to_dds writes over nothing
            lines += f'512 512 3 {raw}|{dds}\n'
    if preview:
        picture = Image.new('L', (512 * 6, 512 * ((len(sheet) + 2) // 3)))
        for i, pair in enumerate(sheet):
            for j, a in enumerate(pair):
                picture.paste(Image.fromarray(a.round().astype('u1')).resize((512, 512), 0), ((i % 3 * 2 + j) * 512, i // 3 * 512))
        picture.save(preview)
    subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), 'to_dds.exe')], input=lines, text=True, check=True)


if __name__ == '__main__':
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__)
    main(*sys.argv[1:])
