"""Writes the logo: .github/images/logo.svg (the mark), giants-rt.svg (mark and name) and their pictures, social.png (the card GitHub shows
for a shared link: repository Settings > Social preview), and src/giants_rt.ico.

A portal of eight stones, one in the colour of each element as in the menu (src/menu/look.cpp); a ray of light comes in,
meets a cut gem and leaves in all eight colours. Shapes only, the letters too: no font, nothing of the game's art.

    python tools/logo/make_logo.py            needs Chrome or Edge for the pictures, Pillow for the icon
"""
import math
import pathlib
import subprocess
import tempfile

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
IMAGES = ROOT / '.github' / 'images'
COLOURS = ['#c880ff', '#46b2ff', '#a8e8f6', '#68e8be', '#86e054', '#ffc03a', '#ff8030', '#dea460']  # clockwise from the top
DARK = '#0d0f1a'


def at(r, degrees):
    a = math.radians(degrees)
    return f'{256 + r * math.cos(a):.1f} {256 + r * math.sin(a):.1f}'


def mark(small=False):
    """512 x 512. `small`: without what is too fine for an icon."""
    outer, inner, gap = 236, 176 if not small else 160, 3.2 if not small else 5
    out = [f'<circle cx="256" cy="256" r="{outer + 14}" fill="{DARK}"/>']
    for i, colour in enumerate(COLOURS):
        a, b = -90 + 45 * i - 22.5 + gap, -90 + 45 * i + 22.5 - gap
        out.append(f'<path d="M{at(outer, a)}A{outer} {outer} 0 0 1 {at(outer, b)}L{at(inner, b)}A{inner} {inner} 0 0 0 {at(inner, a)}Z" '
                   f'fill="{colour}"/>')
    # The eight colours leave to the right, inside the ring.
    spread = 58
    for i, colour in enumerate(COLOURS):
        a = -spread / 2 + spread * i / 8
        out.append(f'<path d="M286 256L{at(inner - 10, a)}L{at(inner - 10, a + spread / 8 + 0.3)}Z" fill="{colour}"/>')
    # The ray comes in from the lower left, between two stones.
    out.append(f'<path d="M{at(outer + 14, 157.5)}L256 256" stroke="#fff" stroke-width="{12 if not small else 26}"/>')
    # The gem.
    out.append('<path d="M256 156L312 256L256 356L200 256Z" fill="#fff"/>')
    if not small:
        out.append('<path d="M256 156L312 256H256Z" fill="#dfe6ff"/><path d="M256 356L312 256H256Z" fill="#b9c4ee"/>'
                   '<path d="M256 356L200 256H256Z" fill="#e9edff"/>')
    return ''.join(out)


# Centre lines, 50 wide and 80 high.
LETTERS = {
    'G': 'M50 0H14L0 14V66L14 80H50V42H26',
    'I': 'M0 -8V88',
    'A': 'M0 88V14L14 0H50V88M0 50H50',
    'N': 'M0 88V0H36L50 14V88',
    'T': 'M-4 0H54M25 0V88',
    'S': 'M50 0H14L0 14V26L14 40H36L50 54V66L36 80H0',
    'R': 'M0 88V0H36L50 14V30L36 44H0M23 44L42 80V88',
}


def word(text, x, y, scale, colour):
    out = []
    for c in text:
        if c != ' ':
            out.append(f'<path transform="translate({x} {y}) scale({scale})" d="{LETTERS[c]}" fill="none" stroke="{colour}" stroke-width="16"/>')
        x += {'I': 30, ' ': 34}.get(c, 82) * scale
    return ''.join(out), x


def svg(width, height, inside):
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="{width}" height="{height}">{inside}</svg>\n'


def picture(source, width, height, target):
    browser = next(p for p in (r'C:\Program Files\Google\Chrome\Application\chrome.exe',
                               r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe') if pathlib.Path(p).exists())
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as own:
        page = pathlib.Path(own) / 'page.html'
        page.write_text(f'<body style="margin:0"><style>svg{{display:block;width:{width}px;height:{height}px}}</style>{source}', 'utf8')
        subprocess.run([browser, '--headless=new', f'--user-data-dir={own}/profile', '--hide-scrollbars', '--force-device-scale-factor=1',
                        '--default-background-color=00000000', f'--window-size={width},{height}', f'--screenshot={target}', page.as_uri()],
                       check=True, capture_output=True, timeout=60)
    assert Image.open(target).size == (width, height)


def main():
    logo, small = svg(512, 512, mark()), svg(512, 512, mark(small=True))
    giants, x = word('GIANTS', 548, 186, 1.74, '#ffffff')
    rt, x = word('RT', x + 40, 186, 1.74, '#ff8030')
    rays = ''.join(f'<path d="M256 256L{256 + 2600 * math.cos(a):.0f} {256 + 2600 * math.sin(a):.0f}L{256 + 2600 * math.cos(a + .045):.0f} '
                   f'{256 + 2600 * math.sin(a + .045):.0f}Z" fill="{c}" opacity=".07"/>'
                   for c, a in zip(COLOURS, (-.62, -.44, -.28, -.12, .05, .2, .37, .55)))
    width = 1720
    banner = svg(width, 512, f'<rect width="{width}" height="512" rx="28" fill="#12131f"/>{rays}<g transform="translate(20 20) scale(.92)">{mark()}</g>{giants}{rt}')
    (IMAGES / 'logo.svg').write_text(logo, 'utf8')
    (IMAGES / 'giants-rt.svg').write_text(banner, 'utf8')
    picture(logo, 512, 512, IMAGES / 'logo.png')
    picture(banner, width, 512, IMAGES / 'giants-rt.png')
    title, end = word('GIANTS', 0, 0, 1.1, '#ffffff')
    title += word('RT', end + 25, 0, 1.1, '#ff8030')[0]
    card = svg(1280, 640, f'<rect width="1280" height="640" fill="#12131f"/><g transform="translate(384 -30)">{rays}</g>'
                          f'<g transform="translate(435 40) scale(.8)">{mark()}</g><g transform="translate(300 500)">{title}</g>')
    picture(card, 1280, 640, IMAGES / 'social.png')
    with tempfile.TemporaryDirectory() as own:
        fine, coarse = pathlib.Path(own) / 'fine.png', pathlib.Path(own) / 'coarse.png'
        picture(logo, 512, 512, fine)
        picture(small, 512, 512, coarse)
        sizes = [16, 24, 32, 48, 64, 128, 256]
        pictures = [Image.open(coarse if s <= 48 else fine).convert('RGBA').resize((s, s), Image.LANCZOS) for s in sizes]
    pictures[-1].save(ROOT / 'src' / 'giants_rt.ico', sizes=[(s, s) for s in sizes], append_images=pictures[:-1])


if __name__ == '__main__':
    main()
