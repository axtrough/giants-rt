"""Makes a pack of textures four times as wide and high as the game's, with networks made for that.

Usage: make_pack.py [--interface | --fast] <pack folder> <extracted folder>...     (make_pack.py --test: self-check)

--interface: only what is made for the interface, with HDcube and Upscayl; without it all else, with PBRify.
--fast: PBRify V3 alone, and no pictures. V4, ten times as slow, gives stone, wood and dirt a little more grain.

The extracted folders come from ../material_maps/extract.cpp. Writes
  <pack>/textures/<key>.dds             what the native renderer shows (native_renderer_upscaled)
  <pack>/normals/<key>.dds              normal maps for paint the game has none for, made from the paint
  <pack>/pictures/<path in the game>    the same to look at, as .jpg, or .png with see-through parts
Run again it goes on where it stopped. Normal and specular maps have no pictures. Left at the game's size: ramps and the
blurred pictures that stand for what surfaces mirror, where more texels show nothing more, and textures of 16 texels.
"""
import concurrent.futures
import contextlib
import functools
import io
import os
import re
import shutil
import subprocess
import sys
import threading
import time

import numpy as np
from PIL import Image, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
UPSCAYL = 'C:/Program Files/Upscayl/resources'
# Compared on the game's textures, by eye and by how well each brings shrunken ones back: PBRify V4 is made for old games'
# textures and gives stone, wood and dirt their grain; V3 is truest, for maps where nothing may be made up. For the
# interface HDcube has the smoothest edges, but leaves soft pictures soft; Upscayl's standard model does not. UltraSharp
# is truest for see-through parts, but in colours it sharpens the squares of the texture compression.
MODEL = 'upscayl-standard-4x'
# On smooth paint, such as skies, V4 makes up a weave and cracks, so V3 is shown there. How much fine detail the game's
# paint needs for that to end and for V4 alone; by eye.
SMOOTH, GRAINY = 0.6, 1.2
DRAWN, DRAWN_ALPHA = 'hdcube4', 'ultrasharp2'
SOFT = 1.2  # how much steeper Upscayl's edges must be for its picture to be taken; by eye, from 100 textures
ALPHA = 'pbrify_v3'
NETWORKS = {'paint': 'pbrify_v4', 'normal': ALPHA, 'specular': ALPHA}  # models/<name>.onnx, see README.md
SCREEN = re.compile(r'ui_|/ui/|cardgame|font')  # in the path of what is made for the interface
# Smoke and clouds have no edges to find: every network takes the squares of the texture compression in them for grain and
# scratches. These are only made softer.
SMOKE = re.compile(r'(smoke(?!_?stack)|cloud|fog|(?<!che)mist|haze|steam(?!punk))(?!\w*_diffuse)[^/]*$')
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


def gentle(a):
    """Four times the size without a network."""
    return np.asarray(Image.fromarray(a).filter(ImageFilter.GaussianBlur(0.8)).resize((a.shape[1] * 4, a.shape[0] * 4), Image.BICUBIC))


def session_on(card, name):
    import onnxruntime
    options = onnxruntime.SessionOptions()
    options.log_severity_level = 3
    return onnxruntime.InferenceSession(f'{HERE}/models/{name}.onnx', options, providers=[('DmlExecutionProvider', {'device_id': str(card)})])


@functools.cache
def fastest_card():
    """Its number. Windows' own choice may be the slow one inside the processor."""
    times = {}
    for card in range(4):
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                session = session_on(card, RELIEF)
            if session.get_providers()[0] != 'DmlExecutionProvider':  # no such card: it took the processor
                break
            given = {session.get_inputs()[0].name: np.zeros((1, 3, RELIEF_TILE, RELIEF_TILE), np.float32)}
            session.run(None, given)
            start = time.perf_counter()
            session.run(None, given)
            times[card] = time.perf_counter() - start
        except Exception:  # one that cannot do it
            continue
    if not times:
        raise SystemExit('no graphics card with DirectX 12 found')
    return min(times, key=times.get)


def load(name):
    with ONE_AT_A_TIME:
        session = session_on(fastest_card(), name)

    given = session.get_inputs()[0].name

    def run(x):
        with ONE_AT_A_TIME:
            return session.run(None, {given: x})[0]
    return run


def upscale(work):
    """Every .png of work/in, four times the size, into work/out."""
    result = subprocess.run([UPSCAYL + '/bin/upscayl-bin.exe', '-i', work + '/in', '-o', work + '/out', '-m',
                             UPSCAYL + '/models', '-n', MODEL, '-f', 'png'], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit('Upscayl failed: ' + result.stderr[-500:])


def around(a, radius):
    """The mean around each texel; the picture goes on at the other side."""
    for axis in (0, 1):
        a = sum(np.roll(a, by, axis) for by in range(-radius, radius + 1)) / (2 * radius + 1)
    return a


def grain(a):
    """How much V4 is to show, 0 to 1, at each texel of the game's paint."""
    grey = a.astype(float).mean(2)
    fine = np.sqrt(around((grey - around(grey, 1)) ** 2, 2))
    # The least of what is near: one edge in smooth paint is no grain.
    fine = np.min([np.roll(fine, (y, x), (0, 1)) for y in (-4, 0, 4) for x in (-4, 0, 4)], 0)
    return np.clip((fine - SMOOTH) / (GRAINY - SMOOTH), 0, 1)


def mixed(grainy, smooth, a):
    share = np.asarray(Image.fromarray(grain(a).astype(np.float32)).resize(grainy.shape[1::-1], Image.BILINEAR))[..., None]
    return (own_colours(grainy.astype(float), a) * share + own_colours(smooth.astype(float), a) * (1 - share)).round().clip(0, 255).astype(np.uint8)


def edges(a, seen):
    """How steep the steepest edges are in what is seen of a picture."""
    grey = a.astype(float).mean(2) * seen
    return np.percentile(np.hypot(np.diff(grey, axis=0)[:, :-1], np.diff(grey, axis=1)[:-1]), 97)


def finish(job, work, pack, relief, pictures):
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
    if kind == 'paint' and pictures:
        picture = f'{pack}/pictures/{name}'
        os.makedirs(os.path.dirname(picture), exist_ok=True)
        if np.ptp(small[..., 3]):
            Image.fromarray(big).save(picture, compress_level=1)
        else:
            Image.fromarray(big[..., :3]).save(picture[:-4] + '.jpg', quality=92)
    return lines + f'{whole.shape[1]} {whole.shape[0]} {1 if bc1 else 3} {raw}|{pack}/textures/{key}.dds\n'


def main(pack, folders, interface, fast=False):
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
    networks = {}

    def network(name):
        if name not in networks:
            networks[name] = load(name)
        return networks[name]

    def bare(job):  # paint the game has no normal map for
        return job[3] == 'paint' and job[0] not in relieved and not interface and not SMOKE.search(job[2])

    def complete(batch, work, done):
        if any(map(bare, batch)):
            network(RELIEF)
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            def one(job):
                return finish(job, work, pack, networks[RELIEF] if bare(job) else None, not fast)
            lines = list(pool.map(one, batch))

            def compress(part):
                return subprocess.run([HERE + '/to_dds.exe'], input=''.join(part), text=True).returncode
            if any(pool.map(compress, [lines[i::8] for i in range(8)])):
                raise SystemExit('to_dds failed')
        done = min(done, len(jobs))
        print(f'{done} of {len(jobs)}, about {(time.time() - began) / done * (len(jobs) - done) / 60:.0f} minutes left', flush=True)

    # One batch is written while the graphics card works on the next.
    before, soft, began = None, 0, time.time()
    with concurrent.futures.ThreadPoolExecutor(1) as behind:
        for start in range(0, len(jobs), BATCH):
            batch = jobs[start:start + BATCH]
            work = f'{pack}/work/{start // BATCH % 3}'
            for sub in ('in', 'out', 'raw'):
                shutil.rmtree(f'{work}/{sub}', ignore_errors=True)
                os.makedirs(f'{work}/{sub}')
            drawn = {}
            for key, path, name, kind in batch:
                a = np.asarray(Image.open(path).convert('RGBA'))
                if kind == 'normal':
                    a = np.dstack((directions(a), a[..., 3] * 0 + 255))
                parts = [('c', a[..., :3])] + ([('a', a[..., 3:].repeat(3, 2))] if np.ptp(a[..., 3]) else [])
                for part, texels in parts:
                    if interface and part == 'c':
                        Image.fromarray(pad(texels)).save(f'{work}/in/{key}c.png', compress_level=1)
                        drawn[key] = enlarge(network(DRAWN), pad(texels)), pad(a[..., 3])
                    elif kind == 'paint' and SMOKE.search(name):
                        Image.fromarray(gentle(pad(texels))).save(f'{work}/out/{key}{part}.png', compress_level=1)
                    else:
                        big = enlarge(network((DRAWN_ALPHA if interface else ALPHA) if part == 'a' or fast else NETWORKS[kind]), pad(texels))
                        if kind == 'paint' and part == 'c' and not fast:
                            big = mixed(big, enlarge(network(ALPHA), pad(texels)), pad(texels))
                        Image.fromarray(big).save(f'{work}/out/{key}{part}.png', compress_level=1)
            if interface:
                upscale(work)
            for key, (big, seen) in drawn.items():
                file = f'{work}/out/{key}c.png'
                seen = seen.repeat(4, 0).repeat(4, 1) / 255
                if edges(np.asarray(Image.open(file).convert('RGB')), seen) > SOFT * (edges(big, seen) + 0.5):
                    soft += 1
                else:
                    Image.fromarray(big).save(file, compress_level=1)
            if before:
                before.result()
            before = behind.submit(complete, batch, work, start + len(batch))
        if before:
            before.result()
    if interface:
        print(f'{soft} with Upscayl, the others with HDcube')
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
    assert SMOKE.search('fx/cloud_01.png') and not any(map(SMOKE.search, ('cloud_level/rock.png', 'alchemist.png', 'smoke_stack_bricks.png', 'steampunk_diffuse.png'))) and gentle(noise).shape == (1200, 1680, 3)
    assert (directions(np.full((1, 1, 4), 128, np.uint8))[0, 0] >= (127, 127, 254)).all()
    step = np.zeros((8, 8, 3)); step[:, 4:] = 200
    assert edges(step, np.ones((8, 8))) > 1.2 * edges(np.asarray(Image.fromarray(step.astype(np.uint8)).resize((4, 4)).resize((8, 8), 2)), np.ones((8, 8)))
    assert edges(step, np.zeros((8, 8))) == 0
    speckles = np.random.default_rng(1).integers(90, 110, (32, 32, 1)).repeat(3, 2)
    assert grain(speckles).min() > 0.9 and grain(ramp[..., None].repeat(3, 2))[:, 8:-8].max() == 0 and grain(step.repeat(4, 0).repeat(4, 1)).max() == 0
    print('ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        test()
    elif len(sys.argv) > 2:
        interface, fast = sys.argv[1] == '--interface', sys.argv[1] == '--fast'
        folders = sys.argv[1 + (interface or fast):]
        main(folders[0].rstrip('/\\'), folders[1:], interface, fast)
    else:
        raise SystemExit(__doc__)
