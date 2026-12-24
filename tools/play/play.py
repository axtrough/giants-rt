"""Plays the game step by step: start it, press something, look, press the next thing.

    play.py start [game options]     copies the saves, figures and settings, starts the game on the copies, without sound
    play.py start in=Level_206       the same, but the first save's level is that one (any .bld of rom/level)
    play.py level <name>             from the title into the first save, with that Skylander (Flynn's talk begins 9 s later, y skips it)
    play.py do "<lines>" [seconds]   sends script lines (';' between them), waits until they are done, takes a picture
    play.py film <seconds> ["<lines>"]  one picture a second on one sheet, with the lines sent at its start
    play.py figure <name> [seconds]  puts that Skylander on the portal in place of the one there
    play.py look [name] [x0 y0 x1 y1]  only the picture; with numbers, that part of it at full size
    play.py log [words]              the last lines of the game's log, or those with these words
    play.py stop                     ends the game that start began, and only that

Lines are those of --input_script (thirdparty/skylanders-portal/src/dev/input_script.h): tap a; stick 0 1 1500; wait 1;
key K; place 0 <file>; set native_renderer_view 3. The copies live in out/play and are kept between starts:
"start fresh" makes new ones. The player's own saves, figures and settings are read once and never written.
"""
import ctypes as C, json, os, re, shutil, subprocess, sys, time
from ctypes import wintypes as W
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXE = ROOT / 'out/build/win-amd64-release/giantsrecompiled.exe'
PLAY = ROOT / 'out/play'
DATA = PLAY / 'Skylanders'
SCRIPT, STATE, LOG = PLAY / 'input.txt', PLAY / 'state.json', PLAY / 'game.log'
LIVE = Path(str(SCRIPT) + '.live')
PICTURE = PLAY / 'now.jpg'
SAVED = 'Level_Hub_2_Stage_1'  # the level the player's first save is in


def length(lines):
    """Seconds until the last of these lines is done. The timeline: each line begins when the one before ends."""
    total = 0.0
    for line in re.split(r'[;\n]', lines):
        w = line.split('#')[0].split()
        if not w: continue
        if w[0] in ('wait', 'fps'): total += float(w[1])
        elif w[0] == 'tap': total += 0.12
        elif w[0] in ('hold', 'stick', 'rstick', 'pad'): total += float(w[-1]) / 1000
    return total


def running():
    """The process that start began; None if it has ended (its number may belong to another program by now)."""
    if not STATE.exists(): return None
    pid = json.loads(STATE.read_text())['pid']
    out = subprocess.run(['tasklist', '/FI', f'PID eq {pid}', '/FO', 'CSV', '/NH'], capture_output=True, text=True).stdout
    return pid if EXE.name.lower() in out.lower() else None


def picture(pid):
    """The game's own window, also when another one covers it."""
    from PIL import Image
    user, gdi = C.WinDLL('user32'), C.WinDLL('gdi32')
    user.SetProcessDpiAwarenessContext(C.c_void_p(-4))
    for f in (user.GetDC, gdi.CreateCompatibleDC, gdi.CreateCompatibleBitmap, gdi.SelectObject): f.restype = C.c_void_p
    found, largest = None, 0

    @C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def each(h, _):
        nonlocal found, largest
        owner, r = W.DWORD(), W.RECT()
        user.GetWindowThreadProcessId(h, C.byref(owner))
        if owner.value == pid and user.IsWindowVisible(h):
            if user.IsIconic(h): user.ShowWindow(h, 4); time.sleep(0.5)  # back, without taking the keyboard: minimised it has no picture
            user.GetClientRect(h, C.byref(r))
            if r.right * r.bottom > largest: found, largest = h, r.right * r.bottom
        return True
    user.EnumWindows(each, 0)
    if not found: sys.exit('the game has no window yet')
    r = W.RECT(); user.GetClientRect(W.HWND(found), C.byref(r)); w, h = r.right, r.bottom
    screen = user.GetDC(None); dc = gdi.CreateCompatibleDC(C.c_void_p(screen))
    bitmap = gdi.CreateCompatibleBitmap(C.c_void_p(screen), w, h); gdi.SelectObject(C.c_void_p(dc), C.c_void_p(bitmap))
    user.PrintWindow(W.HWND(found), C.c_void_p(dc), 3)  # the client area, as the compositor has it
    head = (C.c_uint32 * 10)(40, w, 2**32 - h, 1 | 32 << 16)  # top row first, 32 bits
    data = C.create_string_buffer(w * h * 4)
    gdi.GetDIBits(C.c_void_p(dc), C.c_void_p(bitmap), 0, h, data, head, 0)
    gdi.DeleteObject(C.c_void_p(bitmap)); gdi.DeleteDC(C.c_void_p(dc)); user.ReleaseDC(None, C.c_void_p(screen))
    return Image.frombuffer('RGB', (w, h), data, 'raw', 'BGRX', 0, 1).copy()


def look(pid, name='', area=()):
    im = picture(pid)
    if name: im.save(PLAY / f'{name}.png')
    if area: im = im.crop(tuple(area))
    if im.width > 1280: im = im.resize((1280, im.height * 1280 // im.width))
    im.save(PICTURE, quality=88)
    print(PICTURE)


def send(lines):
    with LIVE.open('a', newline='') as f: f.write(';'.join(l for l in re.split(r'[;\n]', lines) if l.strip()) + '\n')


def wait_for(words, seconds):
    """Until the log has these words; tells whether it does."""
    end = time.time() + seconds
    while time.time() < end and running():
        if LOG.exists() and re.search(words, LOG.read_text(encoding='utf8', errors='replace')): return True
        time.sleep(0.5)
    return False


def place(name):
    files = sorted((DATA / 'Figures').rglob(name + '*.dump'))
    if not files: sys.exit('no such figure; there are: ' + ', '.join(f.stem for f in (DATA / 'Figures').rglob('*.dump')))
    return f'remove 0; wait 1.5; place 0 {files[0].as_posix()}'


def copies(fresh):
    if DATA.exists() and not fresh: return
    if DATA.exists(): shutil.rmtree(DATA)
    mine = Path.home() / 'Documents/Skylanders'
    for folder in ('Giants', 'Figures'):
        if (mine / folder).exists(): shutil.copytree(mine / folder, DATA / folder)


def other_level(name):
    """A game folder of links to the game's files, in which that level has the name of the one the first save is in."""
    rom, links = EXE.parent / 'rom', PLAY / 'rom'
    if not (rom / 'level' / f'{name}.bld').exists(): sys.exit('no such level')
    if links.exists(): shutil.rmtree(links)  # removes the links, not what they lead to
    for folder, _, files in os.walk(rom):
        to = links / Path(folder).relative_to(rom)
        to.mkdir(parents=True)
        for file in files:
            stem, end = os.path.splitext(file)
            os.link(Path(folder) / (name + end if stem == SAVED else file), to / file)
    return links


def start(options):
    if running(): sys.exit('already running')
    # Two games at once share the graphics card, and one is the player's.
    if EXE.name.lower() in subprocess.run(['tasklist'], capture_output=True, text=True).stdout.lower():
        sys.exit('the player has the game open: not now')
    PLAY.mkdir(parents=True, exist_ok=True)
    copies('fresh' in options)
    settings = PLAY / 'giantsrecomp.toml'
    if not settings.exists() or 'fresh' in options: shutil.copy(EXE.with_name('giantsrecomp.toml'), settings)
    SCRIPT.write_text('wait 0.1\ntap up\n')  # one press, so that the game sees this controller
    LIVE.write_text('')
    LOG.unlink(missing_ok=True)
    level = next((o[3:] for o in options if o.startswith('in=')), '')
    rom = other_level(level) if level else EXE.parent / 'rom'
    game = subprocess.Popen([str(EXE), f'--user_data_root={DATA / "Giants"}', f'--config_file={settings}', f'--log_file={LOG}',
                             f'--input_script={SCRIPT}', '--audio_mute=true', f'--game_data_root={rom}', '--portal_mode=software', '--resolution=2560x1440',
                             *(o for o in options if o.startswith('--'))], cwd=PLAY,  # where F7 leaves its scenes
                            creationflags=subprocess.DETACHED_PROCESS, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    STATE.write_text(json.dumps({'pid': game.pid}))
    print('started', game.pid)


def main(args):
    if not args: return print(__doc__)
    what, rest = args[0], args[1:]
    if what == 'start': return start(rest)
    if what == 'log':
        lines = LOG.read_text(encoding='utf8', errors='replace').splitlines()
        return print('\n'.join(l[:260] for l in [l for l in lines if not rest or re.search(' '.join(rest), l)][-30:]))
    pid = running()
    if not pid: sys.exit('the game is not running')
    if what == 'stop':
        subprocess.run(['taskkill', '/PID', str(pid), '/F'])
        while running(): time.sleep(0.3)
        STATE.unlink()
    elif what == 'look': look(pid, rest[0] if rest else '', [int(v) for v in rest[1:5]])
    elif what == 'film':
        from PIL import Image, ImageDraw
        count = min(int(float(rest[0])), 24)
        across = 4 if count > 6 else 3
        sheet = Image.new('RGB', (across * 480, (count + across - 1) // across * 270))
        if len(rest) > 1: send(rest[1])
        begin = time.time()
        for i in range(count):
            time.sleep(max(0, begin + i + 1 - time.time()))
            if not running(): sys.exit('the game has ended: see play.py log')
            im = picture(pid).resize((480, 270)); ImageDraw.Draw(im).text((230, 4), f'{i + 1} s', fill='white')
            sheet.paste(im, (i % across * 480, i // across * 270))
        sheet.save(PICTURE, quality=88); print(PICTURE)
    elif what == 'level':
        if not wait_for('Where: Title', 60): sys.exit('no title yet')
        time.sleep(3)  # the title listens a little after it shows
        send('tap a; wait 2.5; tap a; wait 2; tap a; wait 2; tap a')
        if not wait_for('Where: Level', 60): sys.exit('no level: see play.py look')
        time.sleep(3); send(place(rest[0]))
    elif what in ('do', 'figure'):
        if what == 'figure': rest = [place(rest[0]), *(rest[1:] or ['8'])]
        send(rest[0])
        time.sleep(0.3 + length(rest[0]) + (float(rest[1]) if len(rest) > 1 else 0.3))
        if not running(): sys.exit('the game has ended: see play.py log')
        look(pid)
    else: sys.exit(__doc__)


if __name__ == '__main__':
    assert abs(length('tap a; wait 2; stick 0 1 1500\npad a+b 0 1 500 # a comment') - 4.12) < 1e-9
    main(sys.argv[1:])
