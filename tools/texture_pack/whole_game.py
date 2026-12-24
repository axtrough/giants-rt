"""Makes the HD textures and material maps of the whole game, the quick way. hd_textures.bat runs it.

Usage: whole_game.py <game's folder> <program's folder> <work folder> [level ...]     (whole_game.py --test: self-check)

Writes <program>/texture_packs/hd and <program>/material_maps; what is there already stays as it is. Run again it goes on
where it stopped. The work folder needs extract.exe and about 4 GB; it is emptied at the end. With names of levels only those.
"""
import concurrent.futures
import glob
import os
import shutil
import struct
import subprocess
import sys

import make_pack

MAPS = os.path.join(make_pack.HERE, '..', 'material_maps', 'make_maps.py')
WORKERS = max(1, (os.cpu_count() or 2) // 4)
LOW = 0x4000 if os.name == 'nt' else 0  # below normal, so that the PC stays usable


def order(archive):
    """What a player meets first comes first: the two tutorials, the ship, the story, figures, then the rest."""
    name = os.path.basename(archive).lower()
    folder = os.path.basename(os.path.dirname(archive)).lower()
    first = ('level_213', 'level_214', 'level_hub', 'level_2', 'level_', '')
    at = next(i for i, start in enumerate(first) if name.startswith(start))
    if at == len(first) - 1:
        at += {'permanent': 0, 'character': 1, 'level': 2}.get(folder, 3)
    return at, name


def each(work, items):
    """work(item) for all, some at once, with how far it is."""
    with concurrent.futures.ThreadPoolExecutor(WORKERS) as pool:
        for i, _ in enumerate(pool.map(work, items), 1):
            if i % 20 == 0 or i == len(items):
                print(f'  {i} of {len(items)}', flush=True)


def once(done, command, folder):
    """Runs a command that fills a folder, unless it has done so before."""
    if os.path.exists(f'{folder}/{done}'):
        return
    os.makedirs(folder, exist_ok=True)
    result = subprocess.run(command, capture_output=True, text=True, errors='replace', creationflags=LOW)
    if result.returncode:
        raise SystemExit(f'{command[-2]}: {(result.stderr or result.stdout)[-500:]}')
    open(f'{folder}/{done}', 'w').close()


def relief(file):
    """How high a material map's relief is."""
    with open(file, 'rb') as f:
        return struct.unpack('<4sIIfI', f.read(20))[3]


def merge(folders, target):
    """Every map that is not there yet. An archive may lack the normal map another has: the one with the most relief."""
    best = {}
    for folder in folders:
        for file in glob.glob(glob.escape(folder) + '/*.gmat'):
            name = os.path.basename(file)
            if name not in best or relief(file) > relief(best[name]):
                best[name] = file
    os.makedirs(target, exist_ok=True)
    for name, file in best.items():
        if not os.path.exists(f'{target}/{name}'):
            shutil.copy(file, f'{target}/{name}.part')
            os.replace(f'{target}/{name}.part', f'{target}/{name}')
    return len(best)


def main(game, program, work, levels):
    archives = sorted(glob.glob(glob.escape(game) + '/*/*.bld'), key=order)
    if levels:
        archives = [a for a in archives if os.path.basename(a)[:-4] in levels]
    if not archives:
        raise SystemExit(f'nothing to do in {game}')
    names = [os.path.basename(a)[:-4] for a in archives]
    textures, maps = ([f'{work}/{kind}/{name}' for name in names] for kind in ('textures', 'maps'))
    print(f'1/3 Unpacking {len(archives)} files of the disc', flush=True)
    each(lambda i: once('done', [os.path.abspath(f'{work}/extract.exe'), archives[i], textures[i]], textures[i]), range(len(archives)))
    print('2/3 Material maps: relief, roughness and metal', flush=True)
    each(lambda i: once('done', [sys.executable, MAPS, textures[i], maps[i]], maps[i]), range(len(archives)))
    merge(maps, f'{program}/material_maps')
    print('3/3 HD textures. You may close this window and go on another time', flush=True)
    make_pack.main(f'{program}/texture_packs/hd', textures, False, fast=True)
    for kind in ('textures', 'maps'):
        shutil.rmtree(f'{work}/{kind}', ignore_errors=True)


def test():
    import tempfile
    files = ['x/level/ChallengeVO.bld', 'x/character/tree.bld', 'x/level/Level_201.bld', 'x/level/Level_Hub_2_Stage_1.bld',
             'x/level/Level_214_Tutotial_2.bld', 'x/level/Level_003_Catapult.bld', 'x/permanent/p.bld', 'x/level/Level_213_Tutotial.bld']
    assert [files.index(f) for f in sorted(files, key=order)] == [7, 4, 3, 2, 5, 6, 1, 0]
    with tempfile.TemporaryDirectory() as t:
        for folder, name, high in (('a', 'k', 1.0), ('b', 'k', 3.0), ('b', 'own', 2.0), ('to', 'own', 9.0)):
            os.makedirs(f'{t}/{folder}', exist_ok=True)
            with open(f'{t}/{folder}/{name}.gmat', 'wb') as f:
                f.write(struct.pack('<4sIIfI', b'GMAT', 1, 1, high, 0))
        assert merge([f'{t}/a', f'{t}/b'], f'{t}/to') == 2
        assert relief(f'{t}/to/k.gmat') == 3 and relief(f'{t}/to/own.gmat') == 9  # what is there stays
    print('ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        test()
    elif len(sys.argv) > 3:
        main(*sys.argv[1:4], sys.argv[4:])
    else:
        raise SystemExit(__doc__)
