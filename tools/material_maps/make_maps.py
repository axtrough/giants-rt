"""Makes height, roughness and metal maps from textures extracted by extract.cpp.

Usage: make_maps.py <extracted folder> <output folder>     (make_maps.py --test: self-check)

- Height: the normal map integrated, so it holds the same relief as the game's own bumps. In texels.
  Most level textures have normal maps that are inside out (gaps between planks stand proud); they
  are found by comparing with the painted colour, turned over, and marked in the .gmat so that the
  renderer can turn their normals over too.
- Roughness: the material's specular exponent, varied per texel by its specular map.
- Metal: not in the game's data. METAL below lists the metal textures, judged by eye.

Writes <key>.gmat for the renderer (key: see extract.cpp), all archives into one folder, and PNGs to
look at with a report into previews/<extracted folder's name>.
"""
import collections
import os
import struct
import sys

import numpy as np
from PIL import Image

from glow import GLOW, glow_map

# Not stored in most materials. 1 is what the shader constants held for most draws of a captured
# frame, and the disc files store 5, 10 and 20 but hardly ever 1.
DEFAULT_EXPONENT = 1.0

# File name of the diffuse texture -> which texels are metal: all, the grey ones, the golden ones.
METAL = {
    'cannonball': 'all', 'metaltex_smooth': 'all', 'metaltex_copper': 'all', 'darkmetal': 'all',
    'silver_rivets': 'all', 'bucket': 'all', 'iras': 'all', 'treasure_coin_a': 'all',
    'treasure_coinhole_a': 'all', 'treasure_coinhole_b': 'all', 'treasure_smallcoin_silver': 'all',
    'elves_coin_copper': 'all', 'treasure_pandoran_ring': 'all', 'cynder_medallion': 'all',
    'arkeyan_robot2b': 'all', 'arkeyan_robot_hand01': 'all',
    'barrel_top': 'grey', 'crank': 'grey', 'turntable_switch_01': 'grey',
    'treasurechestv2': 'gold',
}


# Diffuse textures of water surfaces, and of the puddles Thumpback leaves. Not of falls, foam and glimmer, which are layers over them.
WATER = {'waterd', 'watersplash_footprint'}
# Of what shines through the cracks of the texture over it, where that one is clear.
GLOWS = {'greenplasma'}
# The pictures of shiny balls that stand for what surfaces mirror, by how their names begin: those of eyes, glass and
# gems, whose coat is clear, and those of metals.
CLEAR = ('specrim_eye', 'specrim_bigeye', 'cyclopseye', 'glassesspec', 'glassenv', 'gem_env', 'lightmap3_spec_gem', 'rimcrystal', 'gel')
METALLIC = ('rim_metal', 'rimmetal', 'metalenv', 'metal_env', 'metalbot_rims', 'metalrim', 'metaldull_env', 'metal_blue_pocky_env')

# Those of wet or furry skin, whose contrast is that of metal.
SKIN = {'whale_reflection', 'rimsoft3', 'spyro1', 'longgray'}


def smoothstep(low, high, x):
    t = np.clip((x - low) / (high - low), 0, 1)
    return t * t * (3 - 2 * t)


def tiles(image):
    """Whether the opposite edges match about as well as neighbouring rows and columns do."""
    def matches(a):
        inside = np.abs(np.diff(a, axis=0)).mean()
        return np.abs(a[0] - a[-1]).mean() <= 2.5 * inside + 1e-3
    return matches(image), matches(np.swapaxes(image, 0, 1))


def slopes(normal):
    """Height differences per texel to the right and down. The game's pixel shaders compute
    N = -(2 alpha - 1) T + (2 green - 1) B + z N, with T and B along +u and +v (checked on the
    meshes of a captured frame)."""
    x, y = -(normal[..., 3] * 2 - 1), normal[..., 1] * 2 - 1
    z = np.sqrt(np.clip(1 - x * x - y * y, 0.04, 1))
    return -x / z, -y / z


def integrate(right, down, wrap_y, wrap_x):
    """The height whose slopes fit best (least squares, Frankot-Chellappa). Mirrored where the
    texture does not tile, so that opposite edges don't pull at each other."""
    height, width = right.shape
    if not wrap_x:
        right, down = np.hstack([right, -right[:, ::-1]]), np.hstack([down, down[:, ::-1]])
    if not wrap_y:
        right, down = np.vstack([right, right[::-1]]), np.vstack([down, -down[::-1]])
    # Central differences, which is what a slope at a texel's centre means.
    u = 1j * np.sin(2 * np.pi * np.fft.fftfreq(right.shape[1]))[None, :]
    v = 1j * np.sin(2 * np.pi * np.fft.fftfreq(right.shape[0]))[:, None]
    power = np.abs(u) ** 2 + np.abs(v) ** 2
    lost = power < 1e-9  # flat and the finest checkerboard: no slope tells their height
    power[lost] = 1
    spectrum = (np.conj(u) * np.fft.fft2(right) + np.conj(v) * np.fft.fft2(down)) / power
    spectrum[lost] = 0
    return np.real(np.fft.ifft2(spectrum))[:height, :width]


def angle_error(relief, right, down):
    """Median angle in degrees between the normals of the height map and the game's."""
    r = (np.roll(relief, -1, 1) - np.roll(relief, 1, 1)) / 2
    d = (np.roll(relief, -1, 0) - np.roll(relief, 1, 0)) / 2
    dot = (r * right + d * down + 1) / np.sqrt((r * r + d * d + 1) * (right**2 + down**2 + 1))
    return float(np.degrees(np.median(np.arccos(np.clip(dot[1:-1, 1:-1], -1, 1)))))


def details(image):
    """The image without its large shapes (larger than about a sixteenth of it)."""
    picture = Image.fromarray(image.astype('f4'))
    small = (max(picture.width // 16, 1), max(picture.height // 16, 1))
    return image - np.asarray(picture.resize(small, Image.BOX).resize(picture.size, Image.BILINEAR))


def inside_out(relief, diffuse, path):
    """Painters make gaps dark: a relief whose deep parts are the bright ones is inside out. Where
    the colour doesn't tell, what holds for most of the game's level and other textures decides."""
    a, b = details(relief).ravel(), details(diffuse[..., :3].mean(-1)).ravel()
    spread = a.std() * b.std()
    match = ((a - a.mean()) * (b - b.mean())).mean() / spread if spread > 1e-9 else 0.0
    return match < 0 if abs(match) > 0.2 else path.lower().startswith('levels/')


def roughness_map(exponent, specular, shape):
    n = np.full(shape, max(exponent, 0.1))
    if specular is not None:
        # Shinier where the artists painted more specular, by at most four times either way.
        level = specular[..., :3].max(-1)
        n = n * np.clip((level + 0.02) / (level.mean() + 0.02), 0.25, 4)
    # Phong with exponent n is about as wide as Blinn-Phong with 4n; GGX alpha = sqrt(2 / (4n + 2)).
    return np.sqrt(np.sqrt(2 / (4 * n + 2)))


def metal_map(name, diffuse):
    kind = METAL.get(name)
    if not kind:
        return np.zeros(diffuse.shape[:2])
    if kind == 'all':
        return np.ones(diffuse.shape[:2])
    small = Image.fromarray((diffuse[..., :3] * 255).astype('u1'))
    size = small.size
    blurred = small.resize((size[0] // 4, size[1] // 4), Image.BOX).resize(size, Image.BILINEAR)
    c = np.asarray(blurred) / 255.0
    top, low = c.max(-1), c.min(-1)
    saturation = (top - low) / np.maximum(top, 1e-3)
    if kind == 'grey':
        return smoothstep(0.32, 0.2, saturation) * smoothstep(0.1, 0.2, top)
    yellow = c[..., 1] / np.maximum(c[..., 0], 1e-3)  # brown wood has less green than gold
    return smoothstep(0.5, 0.58, saturation) * smoothstep(0.7, 0.76, yellow) * smoothstep(0.45, 0.55, top)


def load(folder, key, size=None):
    path = os.path.join(folder, key + '.dds')
    if not key or not os.path.exists(path):
        return None
    image = Image.open(path).convert('RGBA')
    if size and image.size != size:
        image = image.resize(size, Image.BILINEAR)
    return np.asarray(image) / 255.0


def make(source, target):
    previews = os.path.join(target, 'previews', os.path.basename(os.path.normpath(source)))
    os.makedirs(previews, exist_ok=True)
    names, paths = {}, {}
    for line in open(os.path.join(source, 'images.tsv')):
        key, path = line.split('\t')[:2]
        paths.setdefault(key, path)
        names.setdefault(key, path.split('/')[-1].rsplit('.', 1)[0].lower())
    uses = collections.defaultdict(list)
    for line in open(os.path.join(source, 'materials.tsv')):
        diffuse, normal, specular, exponent = line.rstrip('\n').split('\t')
        uses[diffuse].append((normal, specular, float(exponent)))

    def most_common(values):
        return collections.Counter(values).most_common(1)[0][0] if values else ''

    report = open(os.path.join(previews, 'report.tsv'), 'w')
    report.write('key\tname\texponent\theight texels\tangle error\tinside out\troughness\tmetal\n')
    count, seen = 0, set()
    for key, name in names.items():
        kind = 7 if name in SKIN else 4 if name.startswith(CLEAR) else 5 if name.startswith(METALLIC) else 0
        if kind:
            with open(os.path.join(target, key + '.gmat'), 'wb') as file:
                file.write(struct.pack('<4sIIfI4B', b'GMAT', 1, 1, 0, kind, 255, 255, 255, 255))
    for key, bindings in sorted(uses.items(), key=lambda item: names.get(item[0], '')):
        name = names.get(key, key)
        normal_key = most_common([n for n, _, _ in bindings if n and names.get(n) != 'normalflat'])
        specular_key = most_common([s for _, s, _ in bindings if s and names.get(s) != 'black'])
        if not normal_key and not specular_key and name not in METAL and name not in WATER | GLOWS | GLOW.keys():
            continue  # nothing to make a map from
        diffuse = load(source, key)
        if diffuse is None:
            continue
        if name in GLOWS:
            with open(os.path.join(target, key + '.gmat'), 'wb') as file:  # one texel: its average colour
                file.write(struct.pack('<4sIIfI4B', b'GMAT', 1, 1, 0, 3, *np.round(diffuse[..., :3].mean((0, 1)) * 255).astype(int), 255))
            continue
        # As large as the most detailed of the three.
        size = max((Image.open(os.path.join(source, k + '.dds')).size
                    for k in (key, normal_key, specular_key)
                    if k and os.path.exists(os.path.join(source, k + '.dds'))),
                   key=lambda s: s[0] * s[1])
        diffuse = load(source, key, size)
        specular = load(source, specular_key, size)
        exponent = most_common([e if e >= 0 else DEFAULT_EXPONENT for _, _, e in bindings])
        shape = diffuse.shape[:2]

        relief, error = np.zeros(shape), 0.0
        normal = load(source, normal_key)
        if normal is not None:
            right, down = slopes(normal)
            wrap_y, wrap_x = tiles(normal[..., [1, 3]])
            relief = integrate(right, down, wrap_y, wrap_x)
            error = angle_error(relief, right, down)
            if relief.shape != shape:  # texels of the output size
                scale = size[0] / relief.shape[1]
                relief = np.asarray(Image.fromarray(relief.astype('f4')).resize(size, Image.BILINEAR)) * scale
        turned = normal is not None and bool(inside_out(relief, diffuse, paths.get(key, '')))
        if turned:
            relief = -relief
        # The extremes are a few steep texels: they are cut to keep the steps fine.
        low, high = np.percentile(relief, [0.2, 99.8])
        texels = max(high - low, 0.0)
        level = np.clip((relief - low) / texels, 0, 1) if texels > 1e-3 else np.ones(shape)
        rough = roughness_map(exponent, specular, shape)
        metal = metal_map(name, diffuse)

        packed = np.stack([level, rough, metal, 1 - glow_map(name, diffuse)], -1)
        packed = np.round(packed * 255).astype('u1')
        with open(os.path.join(target, key + '.gmat'), 'wb') as file:
            # "GMAT", width, height, texels from the lowest (0) to the highest (255) height, 1 if the
            # normal map is inside out, 2 for water (3: see GLOWS, 4: CLEAR, 5: METALLIC, 7: SKIN), then RGBA8 rows: height, roughness, metal,
            # 255 less how much it glows.
            file.write(struct.pack('<4sIIfI', b'GMAT', size[0], size[1], texels, 2 if name in WATER else turned))
            file.write(packed.tobytes())
        label = name if name not in seen else f'{name}_{key[:4]}'
        seen.add(name)
        for channel, suffix in enumerate(('height', 'roughness', 'metal')):
            Image.fromarray(packed[..., channel]).save(os.path.join(previews, f'{label}_{suffix}.png'))
        report.write(f'{key}\t{name}\t{exponent:g}\t{texels:.1f}\t{error:.1f}\t{int(turned)}\t{rough.mean():.2f}\t'
                     f'{metal.mean():.2f}\n')
        count += 1
    print(count, 'materials')


def test():
    y, x = np.mgrid[0:128, 0:128] * 2 * np.pi / 128
    truth = 3 * np.sin(2 * x) * np.cos(3 * y) + np.cos(x + y)
    for cut, wrap in ((slice(None), True), (slice(5, 101), False)):
        h = truth[cut, cut]
        right = ((np.roll(truth, -1, 1) - np.roll(truth, 1, 1)) / 2)[cut, cut]
        down = ((np.roll(truth, -1, 0) - np.roll(truth, 1, 0)) / 2)[cut, cut]
        z = 1 / np.sqrt(1 + right**2 + down**2)
        normal = np.zeros(h.shape + (4,))
        normal[..., 3], normal[..., 1] = (right * z + 1) / 2, (-down * z + 1) / 2
        got = integrate(*slopes(normal), wrap, wrap)
        assert np.abs((got - got.mean()) - (h - h.mean())).max() < (0.01 if wrap else 0.35)
    bumps, light = truth, np.repeat(truth[..., None], 3, -1)
    assert not inside_out(bumps, light, 'levels/a') and inside_out(-bumps, light, 'models/a')
    r = [roughness_map(n, None, (1, 1))[0, 0] for n in (1, 7, 20)]
    assert r[0] > r[1] > r[2] and 0 < r[2]
    print('ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        test()
    elif len(sys.argv) == 3:
        make(sys.argv[1], sys.argv[2])
    else:
        sys.exit(__doc__)
