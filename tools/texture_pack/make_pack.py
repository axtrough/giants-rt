"""Makes a pack of textures four times as wide and high as the game's, with Upscayl's command line tool.

Usage: make_pack.py <pack folder> <extracted folder>...     (make_pack.py --test: self-check)

The extracted folders come from ../material_maps/extract.cpp. Writes
  <pack>/textures/<key>.dds             what the native renderer shows (native_renderer_upscaled)
  <pack>/pictures/<path in the game>    the same to look at, as .jpg, or .png with see-through parts
Run again it goes on where it stopped. Left at the game's size: normal maps, specular maps and the pictures that
stand for what surfaces mirror; they are values, not paintings.
"""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
UPSCAYL = 'C:/Program Files/Upscayl/resources'
MODEL = 'digital-art-4x'
PAD = 16  # texels around a texture, so that its edges are made from what lies beyond them
BATCH = 48
VALUES = re.compile(r'(_nrm|_n|normal\w*|_spec\w*|specular\w*|spec|_warp|warp|_env\w*|env)\.png$|^(spec|rim|env|matcap)|rimshader|specrim|normalmap')


def tiles(a):
    """Whether the first and last row match about as well as neighbouring rows do."""
    return np.abs(a[0] - a[-1]).mean() <= 2.5 * np.abs(np.diff(a, axis=0)).mean() + 1e-3


def pad(a):
    """With the opposite side around it where it tiles, else with its edge."""
    for axis in (0, 1):
        mode = 'wrap' if tiles(np.moveaxis(a, axis, 0).astype(float)) else 'edge'
        around = [(0, 0)] * a.ndim
        around[axis] = (PAD, PAD)
        a = np.pad(a, around, mode)
    return a


def own_colours(big, small):
    """The model shifts colours and paints over fine grain: gives each of the game's texels its own mean back. From
    afar the texture then looks like the game's."""
    h, w = small.shape[:2]
    off = small - big.reshape(h, 4, w, 4, -1).mean((1, 3))
    up = [Image.fromarray(off[..., k].astype(np.float32)).resize((w * 4, h * 4), Image.BICUBIC) for k in range(off.shape[2])]
    return np.clip(big + np.stack(up, -1), 0, 255)


def upscale(work):
    """Every .png of work/in, four times the size, into work/out."""
    result = subprocess.run([UPSCAYL + '/bin/upscayl-bin.exe', '-i', work + '/in', '-o', work + '/out', '-m',
                             UPSCAYL + '/models', '-n', MODEL, '-f', 'png'], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit('Upscayl failed: ' + result.stderr[-500:])


def finish(job, work, pack):
    key, path, name = job
    small = np.asarray(Image.open(path).convert('RGBA'))
    bc1 = open(path, 'rb').read(88)[84:] == b'DXT1'
    parts = []
    for part in ('c', 'a'):
        file = f'{work}/out/{key}{part}.png'
        if part == 'a' and not os.path.exists(f'{work}/in/{key}a.png'):
            parts.append(np.full(parts[0].shape[:2] + (1,), small[0, 0, 3], float))
            continue
        big = np.asarray(Image.open(file).convert('RGB')).astype(float)
        big = own_colours(big, pad(small[..., :3] if part == 'c' else small[..., 3:].repeat(3, 2)))
        big = big[PAD * 4:-PAD * 4, PAD * 4:-PAD * 4]
        parts.append(big if part == 'c' else big[..., :1])
    big = np.concatenate(parts, -1).round().astype(np.uint8)
    # Whole blocks: the renderer shows textures of other sizes with the rest of their last blocks.
    h, w = big.shape[:2]
    whole = np.pad(big, ((0, -(-h // 16) * 16 - h), (0, -(-w // 16) * 16 - w), (0, 0)), 'edge')
    raw = f'{work}/raw/{key}.raw'
    whole.tofile(raw)
    picture = f'{pack}/pictures/{name}'
    os.makedirs(os.path.dirname(picture), exist_ok=True)
    if np.ptp(small[..., 3]):
        Image.fromarray(big).save(picture, compress_level=1)
    else:
        Image.fromarray(big[..., :3]).save(picture[:-4] + '.jpg', quality=92)
    return f'{whole.shape[1]} {whole.shape[0]} {1 if bc1 else 3} {raw}|{pack}/textures/{key}.dds\n'


def main(pack, folders):
    jobs, seen, names = [], set(), {}
    for folder in folders:
        values = set()  # what a material uses as normal or specular map
        for line in open(folder + '/materials.tsv'):
            values |= set(line.rstrip('\n').split('\t')[1:3])
        for line in open(folder + '/images.tsv'):
            key, name, *_ = line.rstrip('\n').split('\t')
            name = re.sub(r'[<>:"|?*\\]', '_', name).lower().lstrip('/')
            path = f'{folder}/{key}.dds'
            if key in seen or key in values or VALUES.search(name.split('/')[-1]) or not os.path.exists(path):
                continue
            seen.add(key)
            # Some textures of one name differ between levels.
            names[name] = names.get(name, 0) + 1
            if names[name] > 1:
                name = f'{name[:-4]} ({names[name]}).png'
            if not os.path.exists(f'{pack}/textures/{key}.dds'):
                jobs.append((key, path, name))
    print(f'{len(seen)} textures, {len(jobs)} to make', flush=True)
    os.makedirs(pack + '/textures', exist_ok=True)
    work = pack + '/work'
    for start in range(0, len(jobs), BATCH):
        batch = jobs[start:start + BATCH]
        for sub in ('in', 'out', 'raw'):
            shutil.rmtree(f'{work}/{sub}', ignore_errors=True)
            os.makedirs(f'{work}/{sub}')
        for key, path, _ in batch:
            a = np.asarray(Image.open(path).convert('RGBA'))
            Image.fromarray(pad(a[..., :3])).save(f'{work}/in/{key}c.png', compress_level=1)
            if np.ptp(a[..., 3]):
                Image.fromarray(pad(a[..., 3])).convert('RGB').save(f'{work}/in/{key}a.png', compress_level=1)
        upscale(work)
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            lines = list(pool.map(lambda job: finish(job, work, pack), batch))

            def compress(part):
                return subprocess.run([HERE + '/to_dds.exe'], input=''.join(part), text=True).returncode
            if any(pool.map(compress, [lines[i::8] for i in range(8)])):
                raise SystemExit('to_dds failed')
        print(f'{start + len(batch)} of {len(jobs)}', flush=True)
    shutil.rmtree(work, ignore_errors=True)


def test():
    stripes = np.tile(np.sin(np.arange(64) / 64 * 2 * np.pi) * 100 + 128, (64, 1))
    ramp = np.tile(np.arange(64) * 3.0, (64, 1))
    assert np.allclose(pad(stripes)[PAD, :PAD], stripes[0, -PAD:]) and (pad(ramp)[PAD, :PAD] == 0).all()
    small = np.random.default_rng(1).integers(60, 200, (32, 48, 3))
    big = small.repeat(4, 0).repeat(4, 1) + 20.0  # a model that makes everything 20 brighter
    assert np.abs(own_colours(big, small).reshape(32, 4, 48, 4, 3).mean((1, 3)) - small).max() < 1
    assert all(VALUES.search(n) for n in ('rock_nrm.png', 'goiantair_normal.png', 'specrim_eye.png', 'metal_redb_spec.png'))
    assert not any(VALUES.search(n) for n in ('rocks_top.png', 'golden.png', 'trimming.png', 'lantern.png'))
    print('ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        test()
    elif len(sys.argv) > 2:
        main(sys.argv[1].rstrip('/\\'), sys.argv[2:])
    else:
        raise SystemExit(__doc__)
