#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes the pictures eoh_launcher_art.rc embeds, and the port's icon, from the design folder.

    python make_launcher_art.py DESIGN_FOLDER\\results [chrome-or-edge.exe]

Needs a Chromium browser and Pillow, and only when the design changes: the pictures are in the repository, the
design's own sources are not. Everything is kept at twice the launcher's design size (1280 x 720), so it stays sharp on
scaled screens. home_jojos.jpg shows the game's promotional picture, home_dio.jpg a picture taken in the game with
Photo Mode, and logo.png holds the game's own logo (see README-EoH.txt, Credits).
"""
import io, math, pathlib, re, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
LAUNCHER = HERE.parents[2] / 'launcher'
BROWSERS = [r'C:\Program Files\Google\Chrome\Application\chrome.exe',
            r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe']
# The approved screens the backgrounds come from: all that never changes on them, without what the launcher draws itself.
BACKS = {'home_jojos': 'round-11/launcher-home-play.html', 'home_dio': 'round-13/launcher-home-dio-optA.html',
         'panel_purple': 'round-12/installer-step1-drop.html', 'panel_cyan': 'round-12/installer-step2-picture.html'}
NAV = ('<rect width="1280" height="58" fill="#0d081a" fill-opacity="0.94"/><rect width="1280" height="58" fill="url(#navHarlequin)" opacity="0.46"/>')
CORNER = ('<g transform="translate({}) scale({})" opacity="0.88"><path d="M0 26 V8 Q0 0 8 0 H26" fill="none" stroke="#e8c254" stroke-width="2.4"/>'
          '<path d="M6 18.7 V12 Q6 6 12 6 H18.7" fill="none" stroke="#e8c254" stroke-width="1.1" opacity="0.72"/>'
          '<polygon points="10,4 12,8 16,10 12,12 10,16 8,12 4,10 8,8" fill="#fff3b4"/></g>')
# From results/final/launcher: our name, its name there, and the width it is kept at (0: as it is).
PARTS = [('logo', 'logo', 0), ('cursor', 'cursor_arrow', 152), ('clock', 'icon_clock_v2', 0), ('trophy', 'icon_trophy_v2', 0),
         ('star', 'icon_star_v2', 0)]
# The golden arrows: our name, and the colour of the star in the tip.
ARROWS = [('arrow', '#5b2496'), ('arrow_online', '#0e76c8'), ('arrow_dio', '#168846')]
# The banners: our name, the design's lettering for it, its thin line's colour, and where the lettering starts.
SEAMS = [('seam_play', 'play', '#f04828', 180), ('seam_online', 'online', '#2eb8ec', 260), ('seam_setup', 'setup', '#e8a830', 120),
         ('seam_dio', 'emerald', '#34c868', 340)]
# On the banner: which, where its middle is (from the banner's top, 468), how large, and turned how far.
CHARMS = [('hearts', 58, 55.5, 40, -10), ('aja', 222, 52.5, 42, 9), ('hand', 386, 49.5, 38, -7), ('peace', 550, 46.5, 40, 11),
          ('ladybug', 714, 43.5, 40, -9), ('butterfly', 878, 40.5, 46, 8), ('horseshoe', 1042, 37.5, 40, -10), ('anchor', 1206, 34.5, 42, 9)]
INK = '#0b0716'
OVER = 4 # drawn this much larger than kept, then averaged: smooth edges and lettering
ICON_SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 256)


def background(design, name, browser, tmp):
    source = design / BACKS[name]
    html = source.read_text(encoding='utf-8')
    floor = html.index('<path d="M0 524 L1280 500 L1280 720')
    floor = html.index('/>', floor) + 2 # the pattern below the banner; after it comes the banner itself
    page = source.with_name(f'_launcher_art_{name}.html') # beside its own pictures
    page.write_text(html[:floor].replace('url(#motifWall)" opacity="0.88"', 'url(#motifWall)"') + NAV + CORNER.format('14 706', '1 -1') + CORNER.format('1266 706', '-1 -1') + '</svg></body>', encoding='utf-8')
    raw = pathlib.Path(tmp) / (name + '.png')
    try:
        subprocess.run([browser, '--headless=new', '--disable-gpu', '--hide-scrollbars', '--allow-file-access-from-files',
                        f'--user-data-dir={tmp}/{name}', '--force-device-scale-factor=2', '--window-size=1280,720',
                        f'--screenshot={raw}', page.as_uri()], check=True, timeout=60, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    finally:
        page.unlink()
    image = Image.open(raw).convert('RGB')
    assert image.size == (2560, 1440), image.size
    image.save(HERE / (name + '.jpg'), quality=93, subsampling=0, optimize=True)


def shot(body, width, height, name, browser, tmp):
    """An SVG's inside as a see-through picture, twice its size."""
    page, raw = pathlib.Path(tmp) / (name + '.html'), pathlib.Path(tmp) / (name + '-raw.png')
    page.write_text('<!DOCTYPE html><meta charset="utf-8"><style>html,body{margin:0;overflow:hidden;background:transparent}svg{display:block}</style>'
                    f'<svg width="{width}" height="{height}" viewBox="0 0 {width} {height}" xmlns="http://www.w3.org/2000/svg">{body}</svg>', encoding='utf-8')
    subprocess.run([browser, '--headless=new', '--disable-gpu', '--hide-scrollbars', '--allow-file-access-from-files', '--default-background-color=00000000',
                    f'--user-data-dir={tmp}/{name}', f'--force-device-scale-factor={2 * OVER}', f'--window-size={width},{height}',
                    f'--screenshot={raw}', page.as_uri()], check=True, timeout=90, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    image = Image.open(raw).convert('RGBA')
    assert image.size == (width * 2 * OVER, height * 2 * OVER), image.size
    image.convert('RGBa').resize((width * 2, height * 2), Image.BOX).convert('RGBA').save(HERE / (name + '.png'), optimize=True)


def seam(final, name, lettering, line, start, browser, tmp):
    """The slanted banner: its lettering, rails and charms. The lettering lies between 0.5 and 23.6 below the upper edge."""
    source = Image.open(final / f'assets/sfx_long_{lettering}.png').convert('RGB')
    width, height, k = 1280, 96, 2 * OVER
    along = 226 / 33 * .6 # of the lettering's pixels per unit, as approved
    length = math.hypot(1320, 24)
    dx, dy = 1320 / length, -24 / length
    span = math.ceil((length * along + start) / source.width) + 1
    tiled = Image.new('RGB', (source.width * span, source.height))
    for i in range(span):
        tiled.paste(source, (source.width * i, 0))
    # From a pixel here to one of the lettering: along the edge that starts at (-20, 57), and away from it.
    down = source.height / 24
    a, b = dx * along, dy * along
    d, e = -dy * down, dx * down
    ribbon = tiled.transform((width * k, height * k), Image.AFFINE,
                             (a / k, b / k, start + 20 * a - 57 * b, d / k, e / k, 20 * d - 57 * e), Image.BICUBIC)
    path = pathlib.Path(tmp) / (name + '-ribbon.png')
    ribbon.save(path, compress_level=1)
    edge = [(-20 + dx * u - dy * v, 57 + dy * u + dx * v) for u, v in ((0, .5), (length, .5), (length, 23.6), (0, 23.6))]
    charms = ''
    for charm, x, y, size, turn in CHARMS:
        art = final / f'assets/charm_{charm}.png'
        w, h = Image.open(art).size
        w, h = w * size / max(w, h), h * size / max(w, h)
        charms += (f'<g filter="url(#c)"><g transform="translate({x} {y}) rotate({turn})">'
                   f'<image href="{art.as_uri()}" x="{-w / 2:.2f}" y="{-h / 2:.2f}" width="{w:.2f}" height="{h:.2f}"/></g></g>')
    shot(f"""<defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#fff5ba"/><stop offset=".32" stop-color="#ecc65c"/>
<stop offset=".72" stop-color="#c8922c"/><stop offset="1" stop-color="#f7de84"/></linearGradient>
<clipPath id="s"><polygon points="{' '.join(f'{x:.2f},{y:.2f}' for x, y in edge)}"/></clipPath>
<filter id="r" filterUnits="userSpaceOnUse" x="-40" y="-20" width="1360" height="136"><feDropShadow dx="2" dy="3" stdDeviation="4" flood-color="#04020a" flood-opacity=".72"/></filter>
<filter id="c" filterUnits="userSpaceOnUse" x="-40" y="-20" width="1360" height="136"><feDropShadow dx="2" dy="4" stdDeviation="3.5" flood-color="#04010a" flood-opacity=".84"/></filter></defs>
<g filter="url(#r)"><g clip-path="url(#s)"><image href="{path.as_uri()}" width="1280" height="96" preserveAspectRatio="none"/></g>
<path d="M-9 56.2 L1289 31.8" stroke="{INK}" stroke-width="8"/><path d="M-9 80.2 L1289 55.8" stroke="{INK}" stroke-width="3.4"/>
<path d="M-9 56.2 L1289 31.8" stroke="url(#g)" stroke-width="3"/><path d="M-9 60.2 L1289 35.8" stroke="{line}" stroke-width="1.3" opacity=".72"/></g>{charms}""",
         width, height, name, browser, tmp)


def arrow(name, star, browser, tmp):
    """The golden arrow, 472 x 76, as approved; 24 and 20 of room around it for its glow."""
    bars = ''.join(f'<polygon points="{x + 10.5},10 {x + w + 10.5},10 {x + w},66 {x},66" fill="url(#g)" stroke="{INK}" stroke-width="3.6"/>'
                   for x, w in ((0, 4.5), (9.5, 7.5), (22, 10.5), (37.5, 13.5)))
    body = '66.5,10 386,10 391,0 472,38 391,76 386,66 56,66'
    shot(f"""<defs><linearGradient id="g" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#fff8c8"/><stop offset=".28" stop-color="#fae186"/>
<stop offset=".74" stop-color="#e8b842"/><stop offset="1" stop-color="#c88d1e"/></linearGradient>
<pattern id="h" width="7" height="7" patternUnits="userSpaceOnUse" patternTransform="rotate(30)"><circle cx="3.5" cy="3.5" r="1.5" fill="#b46b10" opacity=".22"/></pattern>
<linearGradient id="f" x1="0" y1="0" x2="0" y2="1"><stop offset=".52" stop-color="#000"/><stop offset="1" stop-color="#fff"/></linearGradient>
<mask id="m" maskContentUnits="objectBoundingBox"><rect width="1" height="1" fill="url(#f)"/></mask>
<filter id="w" filterUnits="userSpaceOnUse" x="-24" y="-20" width="520" height="120"><feDropShadow dx="0" dy="3" stdDeviation="5.5" flood-color="#f2c444" flood-opacity=".34"/></filter></defs>
<g transform="translate(24 20)" filter="url(#w)"><polygon points="{body}" transform="translate(4 5)" fill="{INK}" opacity=".88"/>{bars}
<polygon points="{body}" fill="url(#g)" stroke="{INK}" stroke-width="4.2"/><polygon points="{body}" fill="url(#h)" mask="url(#m)"/>
<polygon points="70.5,15 390,15 394,7 462,38 394,69 390,61 61,61" fill="none" stroke="#fffbe2" stroke-opacity=".72" stroke-width="1.5"/>
<polygon points="416,28 420,35 427,38 420,41 416,48 412,41 405,38 412,35" fill="{star}" stroke="{INK}" stroke-width="1.4"/></g>""", 520, 120, name, browser, tmp)


def steam_band(final, browser, tmp):
    word = final / 'launcher/words/online.png'
    w, h = Image.open(word).size
    w, h = w * 50 / h, 50
    lines = ''.join(f'<rect y="{y - 2.5}" width="1200" height="5" fill="{INK}"/><rect y="{y - 1.2}" width="1200" height="2.4" fill="url(#g)"/>' for y in (6, 70))
    shot(f"""<defs><linearGradient id="g"><stop offset="0" stop-color="#c8922c"/><stop offset=".5" stop-color="#fff5ba"/><stop offset="1" stop-color="#c8922c"/></linearGradient>
<clipPath id="s"><rect y="6" width="1200" height="64"/></clipPath></defs><rect y="6" width="1200" height="64" fill="#0f152e"/>
<g clip-path="url(#s)"><image href="{(final / 'assets/sfx_long_online.png').as_uri()}" y="4" width="1200" height="68" preserveAspectRatio="xMidYMid slice" opacity=".34"/></g>
{lines}<image href="{word.as_uri()}" x="{600 - w / 2:.2f}" y="13" width="{w:.2f}" height="50"/>""", 1200, 76, 'steam_band', browser, tmp)


def icon(folder):
    """An .ico of the drawn sizes, each as its own PNG."""
    frames = [(size, (folder / f'icon-{size}.png').read_bytes()) for size in ICON_SIZES]
    for size, data in frames:
        assert Image.open(io.BytesIO(data)).size == (size, size)
    head, at = struct.pack('<3H', 0, 1, len(frames)), 6 + 16 * len(frames)
    for size, data in frames:
        head += struct.pack('<4B2H2I', size % 256, size % 256, 0, 0, 1, 32, len(data), at)
        at += len(data)
    (LAUNCHER / 'eoh.ico').write_bytes(head + b''.join(data for _, data in frames))
    (LAUNCHER / 'eoh.png').write_bytes(frames[-1][1])


def main():
    design = pathlib.Path(sys.argv[1]).resolve()
    browser = sys.argv[2] if len(sys.argv) > 2 else next(b for b in BROWSERS if pathlib.Path(b).exists())
    final = design / 'final'
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        with ThreadPoolExecutor(4) as pool: # each its own browser
            jobs = [pool.submit(background, design, name, browser, tmp) for name in BACKS]
            jobs += [pool.submit(seam, final, *one, browser, tmp) for one in SEAMS]
            jobs += [pool.submit(arrow, *one, browser, tmp) for one in ARROWS]
            jobs.append(pool.submit(steam_band, final, browser, tmp))
            for job in jobs:
                job.result()
    parts = [(name, final / 'launcher' / (source + '.png'), width) for name, source, width in PARTS]
    parts += [(p.stem, p, 0) for p in sorted((final / 'launcher/words').glob('*.png'))
              if not re.fullmatch('(.._)?settings', p.stem)] # the same as head_settings
    for name, source, width in parts:
        image = Image.open(source).convert('RGBA')
        if width:
            small = image.convert('RGBa').resize((width, round(image.height * width / image.width)), Image.LANCZOS)
            image = small.convert('RGBA')
        image.save(HERE / (name + '.png'), optimize=True)
    icon(final / 'icons')
    files = [p for p in HERE.iterdir() if p.suffix in ('.png', '.jpg')]
    print(f'{len(files)} pictures, {sum(p.stat().st_size for p in files) / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
