"""Makes a pack of textures four times as wide and high as the game's, with networks made for that.

Usage: make_pack.py [--interface] <pack folder> <extracted folder>...     (make_pack.py --test: self-check)

--interface: only what is made for the interface, with Upscayl; without it all else, with PBRify.

The extracted folders come from ../material_maps/extract.cpp. Writes
  <pack>/textures/<key>.dds             what the native renderer shows (native_renderer_upscaled)
  <pack>/normals/<key>.dds              normal maps for paint the game has none for, made from the paint
  <pack>/pictures/<path in the game>    the same to look at, as .jpg, or .png with see-through parts
Run again it goes on where it stopped. Normal and specular maps have no pictures. Left at the game's size: ramps and the
blurred pictures that stand for what surfaces mirror, where more texels show nothing more, and textures of 16 texels.
"""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import threading

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
UPSCAYL = 'C:/Program Files/Upscayl/resources'
# Compared on the game's textures, by eye and by how well each brings shrunken ones back: PBRify V4 is made for old games'
# textures and gives stone, wood and dirt their grain; V3 is truest, for maps where nothing may be made up. Of Upscayl's
# seven, standard has the smoothest edges, for the interface; digital-art outlines what has no
# outline and smears stone, high-fidelity stays soft, the others sharpen the squares of the texture compression.
MODEL = 'upscayl-standard-4x'
ALPHA = 'pbrify_v3'
NETWORKS = {'paint': 'pbrify_v4', 'normal': ALPHA, 'specular': ALPHA}  # models/<name>.onnx, see README.md
SCREEN = re.compile(r'ui_|/ui/|cardgame|font')  # in the path of what is made for the interface
TILE, OVERLAP = 192, 8  # texels; the networks take tiles of this size
RELIEF, RELIEF_TILE = 'pbrify_normal', 256
ONE_AT_A_TIME = threading.Lock()  # the networks on the graphics card: two at once crash it
PAD = 16  # texels around a texture, so that its edges are made from what lies beyond them
BATCH = 48
NORMAL = re.compile(r'(_nrm|_n|normal\w*)\.png$|normalmap')
SPECULAR = re.compile(r'(_spec\w*|specular\w*|spec)\.png$')
LEFT = re.compile(r'(_warp|warp|_env\w*|env)\.png$|^(spec|rim|env|matcap)|rimshader|specrim')


def kind_of(name, used_as):
    """'normal', 'specular', 'paint' or None: left alone. used_as: what materials use it as."""
    if 'normal' in used_as or NORMAL.search(name):
        return 'normal'
    if LEFT.search(name) and 'paint' not in used_as and 'specular' not in used_as:
        return None
    return 'specular' if 'specular' in used_as or SPECULAR.search(name) else 'paint'


def directions(a):
    """A normal map's texels, x in alpha and y in green, as the picture of directions the model has a chance to know."""
    x, y = a[..., 3] / 127.5 - 1, a[..., 1] / 127.5 - 1
    return np.clip(np.stack((x, y, np.sqrt(np.clip(1 - x * x - y * y, 0, 1))), -1) * 127.5 + 127.5, 0, 255).round().astype(np.uint8)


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


def enlarge(network, a, times=4, size=TILE):
    """A picture that many times the size, tile by tile through one of the networks."""
    h, w = a.shape[:2]
    out = np.zeros((h * times, w * times, 3), np.uint8)
    step = size - 2 * OVERLAP
    for y in range(0, max(h - 2 * OVERLAP, 1), step):
        for x in range(0, max(w - 2 * OVERLAP, 1), step):
            tile = a[y:y + size, x:x + size]
            th, tw = tile.shape[:2]
            whole = np.pad(tile, ((0, size - th), (0, size - tw), (0, 0)), 'symmetric')
            big = network(whole.astype(np.float32).transpose(2, 0, 1)[None] / 255)[0].transpose(1, 2, 0)
            if not np.isfinite(big).all():
                raise SystemExit('the network gave bad numbers')
            big = (big.clip(0, 1) * 255).round().astype(np.uint8)[:th * times, :tw * times]
            top, left = OVERLAP * times if y else 0, OVERLAP * times if x else 0
            out[y * times + top:(y + th) * times, x * times + left:(x + tw) * times] = big[top:, left:]
    return out


def load(name):
    import onnxruntime
    options = onnxruntime.SessionOptions()
    options.log_severity_level = 3
    # shortcut: the first graphics card; name another here where that is the slow one inside the processor.
    with ONE_AT_A_TIME:
        session = onnxruntime.InferenceSession(f'{HERE}/models/{name}.onnx', options,
                                               providers=[('DmlExecutionProvider', {'device_id': '0'})])

    def run(x):
        with ONE_AT_A_TIME:
            return session.run(None, {'x': x})[0]
    return run


def upscale(work):
    """Every .png of work/in, four times the size, into work/out."""
    result = subprocess.run([UPSCAYL + '/bin/upscayl-bin.exe', '-i', work + '/in', '-o', work + '/out', '-m',
                             UPSCAYL + '/models', '-n', MODEL, '-f', 'png'], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit('Upscayl failed: ' + result.stderr[-500:])


def finish(job, work, pack, relief):
    """Its lines for to_dds. relief: the network that makes normal maps, or None where the game has one."""
    key, path, name, kind = job
    small = np.asarray(Image.open(path).convert('RGBA'))
    if kind == 'normal':
        small = np.dstack((directions(small), small[..., 3] * 0 + 255))
    bc1 = open(path, 'rb').read(88)[84:] == b'DXT1'
    parts = []
    for part in ('c', 'a'):
        file = f'{work}/out/{key}{part}.png'
        if part == 'a' and not os.path.exists(file):
            parts.append(np.full(parts[0].shape[:2] + (1,), small[0, 0, 3], float))
            continue
        big = np.asarray(Image.open(file).convert('RGB')).astype(float)
        big = own_colours(big, pad(small[..., :3] if part == 'c' else small[..., 3:].repeat(3, 2)))
        big = big[PAD * 4:-PAD * 4, PAD * 4:-PAD * 4]
        parts.append(big if part == 'c' else big[..., :1])
    big = np.concatenate(parts, -1).round().astype(np.uint8)
    if kind == 'normal':
        big = big[..., [1, 1, 1, 0]]
    # Whole blocks: the renderer shows textures of other sizes with the rest of their last blocks.
    h, w = big.shape[:2]
    whole = np.pad(big, ((0, -(-h // 16) * 16 - h), (0, -(-w // 16) * 16 - w), (0, 0)), 'edge')
    lines = ''
    if relief:
        n = enlarge(relief, pad(big[..., :3]), 1, RELIEF_TILE)[PAD:-PAD, PAD:-PAD]
        y = 255 - n[..., 1]  # the network's points down the picture, the game's up
        n = np.pad(np.dstack((y, y, y, n[..., 0])), ((0, -(-h // 16) * 16 - h), (0, -(-w // 16) * 16 - w), (0, 0)), 'edge')
        n.tofile(f'{work}/raw/{key}n.raw')
        lines = f'{n.shape[1]} {n.shape[0]} 3 {work}/raw/{key}n.raw|{pack}/normals/{key}.dds\n'
    raw = f'{work}/raw/{key}.raw'
    whole.tofile(raw)
    if kind == 'paint':
        picture = f'{pack}/pictures/{name}'
        os.makedirs(os.path.dirname(picture), exist_ok=True)
        if np.ptp(small[..., 3]):
            Image.fromarray(big).save(picture, compress_level=1)
        else:
            Image.fromarray(big[..., :3]).save(picture[:-4] + '.jpg', quality=92)
    return lines + f'{whole.shape[1]} {whole.shape[0]} {1 if bc1 else 3} {raw}|{pack}/textures/{key}.dds\n'


def main(pack, folders, interface):
    jobs, left, seen, names, used, relieved = [], 0, set(), {}, {}, set()
    for folder in folders:
        for line in open(folder + '/materials.tsv'):
            if line.split('\t')[1]:
                relieved.add(line.split('\t')[0])
            for key, use in zip(line.rstrip('\n').split('\t'), ('paint', 'normal', 'specular')):
                used.setdefault(key, set()).add(use)
    for folder in folders:
        for line in open(folder + '/images.tsv'):
            key, name, *_ = line.rstrip('\n').split('\t')
            name = re.sub(r'[<>:"|?*\\]', '_', name).lower().lstrip('/')
            path = f'{folder}/{key}.dds'
            kind = kind_of(name.split('/')[-1], used.get(key, ()))
            if key in seen or not kind or not os.path.exists(path):
                continue
            seen.add(key)
            # Some textures of one name differ between levels.
            names[name] = names.get(name, 0) + 1
            if names[name] > 1:
                name = f'{name[:-4]} ({names[name]}).png'
            if os.path.exists(f'{pack}/textures/{key}.dds'):
                continue
            if (kind == 'paint' and SCREEN.search(name) is not None) == interface:
                jobs.append((key, path, name, kind))
            else:
                left += 1
    print(f'{len(seen)} textures, {len(jobs)} to make, {left} left for {"without" if interface else "with"} --interface', flush=True)
    for sub in ('textures', 'normals'):
        os.makedirs(f'{pack}/{sub}', exist_ok=True)
    networks = {RELIEF: load(RELIEF)}

    def network(name):
        if name not in networks:
            networks[name] = load(name)
        return networks[name]

    def complete(batch, work, done):
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            def one(job):
                bare = job[3] == 'paint' and job[0] not in relieved and not interface
                return finish(job, work, pack, networks[RELIEF] if bare else None)
            lines = list(pool.map(one, batch))

            def compress(part):
                return subprocess.run([HERE + '/to_dds.exe'], input=''.join(part), text=True).returncode
            if any(pool.map(compress, [lines[i::8] for i in range(8)])):
                raise SystemExit('to_dds failed')
        print(f'{done} of {len(jobs)}', flush=True)

    # One batch is written while the graphics card works on the next.
    before = None
    with concurrent.futures.ThreadPoolExecutor(1) as behind:
        for start in range(0, len(jobs), BATCH):
            batch = jobs[start:start + BATCH]
            work = f'{pack}/work/{start // BATCH % 3}'
            for sub in ('in', 'out', 'raw'):
                shutil.rmtree(f'{work}/{sub}', ignore_errors=True)
                os.makedirs(f'{work}/{sub}')
            for key, path, name, kind in batch:
                a = np.asarray(Image.open(path).convert('RGBA'))
                if kind == 'normal':
                    a = np.dstack((directions(a), a[..., 3] * 0 + 255))
                parts = [('c', a[..., :3])] + ([('a', a[..., 3:].repeat(3, 2))] if np.ptp(a[..., 3]) else [])
                for part, texels in parts:
                    if interface:
                        Image.fromarray(pad(texels)).save(f'{work}/in/{key}{part}.png', compress_level=1)
                    else:
                        big = enlarge(network(ALPHA if part == 'a' else NETWORKS[kind]), pad(texels))
                        Image.fromarray(big).save(f'{work}/out/{key}{part}.png', compress_level=1)
            if interface:
                upscale(work)
            if before:
                before.result()
            before = behind.submit(complete, batch, work, start + len(batch))
        if before:
            before.result()
    shutil.rmtree(pack + '/work', ignore_errors=True)


def test():
    stripes = np.tile(np.sin(np.arange(64) / 64 * 2 * np.pi) * 100 + 128, (64, 1))
    ramp = np.tile(np.arange(64) * 3.0, (64, 1))
    assert np.allclose(pad(stripes)[PAD, :PAD], stripes[0, -PAD:]) and (pad(ramp)[PAD, :PAD] == 0).all()
    noise = np.random.default_rng(1).integers(0, 255, (300, 420, 3), np.uint8)
    same = enlarge(lambda x: x.repeat(4, 2).repeat(4, 3), noise)
    assert (same == noise.repeat(4, 0).repeat(4, 1)).all()
    assert (enlarge(lambda x: x, noise, 1, RELIEF_TILE) == noise).all()
    small = np.random.default_rng(1).integers(60, 200, (32, 48, 3))
    big = small.repeat(4, 0).repeat(4, 1) + 20.0  # a model that makes everything 20 brighter
    assert np.abs(own_colours(big, small).reshape(32, 4, 48, 4, 3).mean((1, 3)) - small).max() < 1
    assert [kind_of(n, ()) for n in ('rock_nrm.png', 'metal_redb_spec.png', 'specrim_eye.png', 'golden.png', 'lantern.png')] == \
        ['normal', 'specular', None, 'paint', 'paint']
    assert kind_of('odd.png', {'normal'}) == 'normal' and kind_of('spec_box.png', {'paint'}) == 'paint'
    assert (directions(np.full((1, 1, 4), 128, np.uint8))[0, 0] >= (127, 127, 254)).all()
    print('ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        test()
    elif len(sys.argv) > 2:
        interface = sys.argv[1] == '--interface'
        folders = sys.argv[1 + interface:]
        main(folders[0].rstrip('/\\'), folders[1:], interface)
    else:
        raise SystemExit(__doc__)
