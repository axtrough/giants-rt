"""Writes the logo: .github/images/logo.svg (the mark), giants-rt.svg (mark and name) and their pictures, social.png (the card GitHub shows
for a shared link: repository Settings > Social preview), name.svg and name-light.svg (the name alone, for dark and light
pages), and src/giants_rt.ico.

A portal of eight stones, one in the colour of each element as in the menu (src/menu/look.cpp); a ray of light comes in,
meets a cut gem and leaves in all eight colours. The name is in the letters of the game's text, as outlines: no font file.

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


# How wide, and the outline, about -8 at the top to 88: the capitals of the game's own text (Linotype Markin), traced.
LETTERS = {
    'G': (70, 'M30.0 2.0Q21.5 4.8 18.0 7.1L18.0 7.1Q14.5 9.3 11.6 12.4L11.6 12.4Q8.6 15.5 5.3 22.5L5.3 22.5Q1.9 29.4 1.0 38.4L1.0 38.5Q0.0 47.4 0.8 52.4L0.8 52.4Q1.6 57.4 2.8 60.6L2.8 60.6Q4.1 63.9 8.5 69.2L8.5 69.2Q12.8 74.6 16.9 77.1L16.9 77.1Q21.0 79.6 25.4 81.2L25.4 81.2Q29.9 82.8 38.8 84.3L51.5 86.4L52.0 89.3Q52.6 92.1 53.3 92.7L53.3 92.7Q54.0 93.4 61.6 93.8L69.1 94.1L69.8 50.1L54.1 49.5L53.7 62.7Q53.4 71.7 52.5 72.5L51.6 73.4L43.6 71.7Q35.5 70.1 31.0 67.5L31.0 67.5Q26.4 65.0 22.8 59.9L22.8 59.9Q19.2 54.9 18.4 50.4L18.4 50.4Q17.5 46.0 18.1 39.2L18.1 39.2Q18.7 32.4 21.8 27.0L21.8 27.0Q25.0 21.5 28.5 18.6L28.5 18.6Q32.0 15.8 36.5 14.0L36.5 14.0Q40.9 12.2 45.5 11.2L45.5 11.2Q50.2 10.2 56.9 10.0L63.7 9.8L64.1 8.4Q64.6 7.1 63.8 2.5L63.0 -2.1L59.6 -2.6Q56.2 -3.1 47.8 -2.1L47.8 -2.1Q39.5 -1.0 30.9 1.8Z'),
    'I': (19, 'M3.4 -4.9L2.6 -4.0Q1.9 -3.2 1.9 5.8L1.8 32.9Q1.8 41.9 1.4 50.9L0.4 74.2Q0.0 83.2 0.7 84.0L0.7 84.0Q1.4 84.8 8.6 85.5L15.8 86.2L16.4 85.5Q17.0 84.8 17.2 75.8L18.8 6.4Q19.0 -2.6 18.3 -3.3L18.3 -3.3Q17.6 -4.0 10.5 -4.5Z'),
    'A': (77, 'M34.2 -3.0L19.0 36.5Q15.7 44.9 12.2 46.5L8.6 48.2L9.4 53.7Q10.2 59.3 6.9 67.7L0.1 85.2L14.8 87.6L25.7 56.7L28.4 55.6Q31.1 54.5 39.5 53.2L47.9 51.9L49.0 53.4Q50.0 54.9 52.2 63.6L58.2 87.3L59.4 87.6Q60.6 88.0 68.2 87.0L75.7 86.1L76.1 83.9Q76.6 81.8 74.1 73.1L55.5 9.3Q53.0 0.6 51.4 -1.0L51.4 -1.0Q49.7 -2.6 41.9 -2.8ZM39.8 15.9L45.5 40.5L31.3 43.5L31.1 42.2Q31.0 40.8 34.0 32.4Z'),
    'N': (69, 'M67.7 -3.7L59.7 -4.3Q51.7 -5.0 49.9 -4.5L48.1 -3.9L48.1 47.3Q48.1 56.3 47.6 57.5L47.2 58.7L25.1 5.6Q21.6 -2.7 20.7 -3.4L20.7 -3.4Q19.8 -4.0 10.8 -4.1L0.2 -4.2L0.6 86.1L8.0 86.6Q15.5 87.0 16.2 86.5L16.9 86.0L17.4 25.5L46.8 89.7L48.4 90.1Q49.9 90.5 57.4 88.3L64.8 86.1L65.7 77.5Q66.6 68.9 66.9 59.9L68.2 21.5Q68.5 12.5 68.1 4.4Z'),
    'T': (63, 'M62.3 -4.9L15.6 -4.2Q6.6 -4.0 3.4 -3.1L0.1 -2.1L0.6 8.7L11.2 8.4Q20.2 8.1 21.0 8.7L21.8 9.3L21.2 74.4Q21.1 83.4 21.7 84.2L21.7 84.2Q22.2 84.9 29.0 85.7L29.0 85.7Q35.9 86.4 37.0 85.8L38.2 85.1L39.8 8.9L41.9 8.1Q43.9 7.2 52.9 7.0L62.6 6.8Z'),
    'S': (53, 'M46.1 -4.4L37.0 -4.2Q28.0 -3.9 21.1 -2.3L21.1 -2.3Q14.3 -0.7 10.7 1.6L10.7 1.6Q7.2 3.9 4.5 7.7L4.5 7.7Q1.8 11.4 1.0 17.4L1.0 17.4Q0.1 23.3 2.2 27.8L2.2 27.8Q4.2 32.2 8.4 36.1L8.4 36.1Q12.6 40.0 20.0 45.1L23.6 47.5Q31.1 52.6 33.5 55.8L33.5 55.8Q36.0 59.0 35.5 62.4L35.5 62.4Q34.9 65.9 31.9 68.7L31.9 68.7Q28.8 71.4 23.3 73.4L23.3 73.4Q17.9 75.4 9.2 76.4L0.5 77.3L0.2 78.4Q0.0 79.5 1.6 85.4L3.2 91.2L9.0 90.5Q14.8 89.7 23.0 87.2L23.0 87.2Q31.3 84.6 37.9 80.6L37.9 80.6Q44.5 76.5 47.9 72.0L47.9 72.0Q51.2 67.6 52.1 65.0L52.1 65.0Q53.0 62.3 53.1 58.1L53.1 58.1Q53.2 53.9 51.7 50.9L51.7 50.9Q50.2 47.8 45.8 43.7L45.8 43.7Q41.5 39.6 34.1 34.6L31.2 32.6Q23.8 27.5 21.5 25.2L21.5 25.2Q19.2 23.0 18.4 20.8L18.4 20.8Q17.5 18.6 18.4 15.6L18.4 15.6Q19.3 12.6 22.3 10.9L22.3 10.9Q25.3 9.2 27.9 8.6L27.9 8.6Q30.5 8.1 38.2 8.6L46.0 9.2L46.6 4.4Q47.2 -0.4 46.6 -2.4Z'),
    'R': (67, 'M0.8 -4.6L0.4 85.5L17.3 86.7L18.4 47.4L49.0 88.2L50.3 88.3Q51.7 88.4 59.5 84.9L67.3 81.5L67.3 80.4Q67.3 79.2 61.9 72.1L38.5 41.6L38.9 40.8Q39.2 40.0 45.2 36.3L45.2 36.3Q51.2 32.7 53.8 28.8L53.8 28.8Q56.4 25.0 57.1 19.9L57.1 19.9Q57.8 14.8 56.3 10.7L56.3 10.7Q54.8 6.5 51.7 3.8L51.7 3.8Q48.6 1.1 43.0 -0.9L43.0 -0.9Q37.4 -3.0 29.9 -4.0L29.9 -4.0Q22.4 -5.0 13.4 -4.9ZM32.0 9.5Q35.5 10.7 37.4 12.5L37.4 12.5Q39.4 14.2 39.8 15.8L39.8 15.8Q40.3 17.3 40.1 20.2L40.1 20.2Q39.8 23.1 38.6 25.3L38.6 25.3Q37.4 27.5 33.5 30.3L33.5 30.3Q29.5 33.2 24.2 34.0L18.8 34.8L19.1 8.2L23.8 8.3Q28.4 8.3 32.0 9.5Z'),
}


# Cut like the gem of the mark: each letter in two flat tones, the edge between them at a slant.
FACETS = {'white': ('#ffffff', '#c9d3f7'), 'fire': ('#ffa04a', '#ff7420'), 'night': ('#2b3050', '#12131f')}


def word(text, x, y, scale, colour):
    top, bottom = FACETS[colour]
    out = [f'<linearGradient id="{colour}" gradientUnits="userSpaceOnUse" x1="0" y1="-8" x2="26" y2="88"><stop offset=".56" stop-color="{top}"/>'
           f'<stop offset=".56" stop-color="{bottom}"/></linearGradient>']
    for c in text:
        width, outline = LETTERS[c]
        out.append(f'<path transform="translate({x:.1f} {y}) scale({scale})" d="{outline}" fill="url(#{colour})" fill-rule="evenodd" '
                   f'stroke="url(#{colour})" stroke-width="4" stroke-linejoin="round"/>')
        x += (width + 13) * scale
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
    giants, x = word('GIANTS', 548, 180, 1.8, 'white')
    rt, x = word('RT', x + 36, 180, 1.8, 'fire')
    rays = ''.join(f'<path d="M256 256L{256 + 2600 * math.cos(a):.0f} {256 + 2600 * math.sin(a):.0f}L{256 + 2600 * math.cos(a + .045):.0f} '
                   f'{256 + 2600 * math.sin(a + .045):.0f}Z" fill="{c}" opacity=".07"/>'
                   for c, a in zip(COLOURS, (-.62, -.44, -.28, -.12, .05, .2, .37, .55)))
    width = 1720
    banner = svg(width, 512, f'<rect width="{width}" height="512" rx="28" fill="#12131f"/>{rays}<g transform="translate(20 20) scale(.92)">{mark()}</g>{giants}{rt}')
    (IMAGES / 'logo.svg').write_text(logo, 'utf8')
    (IMAGES / 'giants-rt.svg').write_text(banner, 'utf8')
    picture(logo, 512, 512, IMAGES / 'logo.png')
    picture(banner, width, 512, IMAGES / 'giants-rt.png')
    title, end = word('GIANTS', 0, 0, 1.25, 'white')
    more, end = word('RT', end + 26, 0, 1.25, 'fire')
    title, left = title + more, (1280 - end + 16) / 2
    card = svg(1280, 640, f'<rect width="1280" height="640" fill="#12131f"/><g transform="translate(384 -30)">{rays}</g>'
                          f'<g transform="translate(435 40) scale(.8)">{mark()}</g><g transform="translate({left:.0f} 490)">{title}</g>')
    picture(card, 1280, 640, IMAGES / 'social.png')
    for name, colour in (('name', 'white'), ('name-light', 'night')):  # the name alone, for dark and for light pages
        first, end = word('GIANTS', 14, 30, 2, colour)
        second, end = word('RT', end + 40, 30, 2, 'fire')
        alone = svg(round(end) - 12, 236, first + second)
        (IMAGES / f'{name}.svg').write_text(alone, 'utf8')
        picture(alone, round(end) - 12, 236, IMAGES / f'{name}.png')
    with tempfile.TemporaryDirectory() as own:
        fine, coarse = pathlib.Path(own) / 'fine.png', pathlib.Path(own) / 'coarse.png'
        picture(logo, 512, 512, fine)
        picture(small, 512, 512, coarse)
        sizes = [16, 24, 32, 48, 64, 128, 256]
        pictures = [Image.open(coarse if s <= 48 else fine).convert('RGBA').resize((s, s), Image.LANCZOS) for s in sizes]
    pictures[-1].save(ROOT / 'src' / 'giants_rt.ico', sizes=[(s, s) for s in sizes], append_images=pictures[:-1])


if __name__ == '__main__':
    main()
