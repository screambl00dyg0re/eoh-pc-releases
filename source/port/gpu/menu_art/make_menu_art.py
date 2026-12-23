#!/usr/bin/env python3
"""Renders menu_art.html (the Eyes of Heaven menu's own drawings) into menu_art.pack, which the overlay embeds.

    python make_menu_art.py GAME_FOLDER\\sce_sys\\pic0.png [chrome-or-edge.exe]

Needs a Chromium browser and Pillow; only when the drawings change (the pack is in the repository).
Pack: 'EOHM', u32 count, then per picture: name[24], u32 offset, u32 size, i32 x, i32 y (little endian); then the
PNG files. Pictures are cut to what is drawn; x, y is where the cut starts in the full picture.
"""
import io, pathlib, struct, subprocess, sys, tempfile, urllib.parse
from concurrent.futures import ThreadPoolExecutor
from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
BROWSERS = [r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
            r'C:\Program Files\Google\Chrome\Application\chrome.exe']
HEADINGS = ['Game', 'Picture', 'Controls', 'Sound', 'Extras', 'Buttons', 'Mods', 'Cheats', 'Speed', 'Advanced',
            'Trophies', 'Notices', 'Friends']

def main():
    picture = pathlib.Path(sys.argv[1]).resolve().as_uri()
    browser = sys.argv[2] if len(sys.argv) > 2 else next(b for b in BROWSERS if pathlib.Path(b).exists())
    jobs = [('ribbon_top', 'ribbon=top', 2600, 560), ('ribbon_low', 'ribbon=low', 2600, 560)]
    jobs += [('eyes', 'eyes=' + urllib.parse.quote(picture), 1200, 400)]
    jobs += [('head_' + h, 'heading=' + h, 1700, 560) for h in HEADINGS]
    for kind, count in (('size', 4), ('edge', 6), ('blur', 3), ('dof', 2)):
        jobs += [(f'{kind}_{v}', f'example={kind}&v={v}', 920, 436) for v in range(count)]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        def render(job):
            name, query, w, h = job
            out = pathlib.Path(tmp) / (name + '.png')
            subprocess.run([browser, '--headless=new', '--disable-gpu', '--hide-scrollbars', '--allow-file-access-from-files',
                            f'--user-data-dir={tmp}/{name}', '--default-background-color=00000000',
                            '--force-device-scale-factor=1', f'--window-size={w},{h}', f'--screenshot={out}',
                            (HERE / 'menu_art.html').as_uri() + '?' + query],
                           check=True, timeout=60, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            image = Image.open(out).convert('RGBA')
            assert image.size == (w, h), (name, image.size)
            box = image.getbbox()
            assert box, name + ' is empty'
            if name.startswith('head_'):
                assert box[1] > 0 and box[2] < w and box[3] <= 2 * 220, (name, 'is cut off or goes under the frame', box)
            data = io.BytesIO()
            image.crop(box).save(data, 'PNG', optimize=True)
            return name, data.getvalue(), box
        with ThreadPoolExecutor(6) as pool: # six browsers at a time
            pictures = list(pool.map(render, jobs))
    for name, data, box in pictures:
        print(name, box, len(data))
    at = 8 + 40 * len(pictures)
    table, body = b'EOHM' + struct.pack('<I', len(pictures)), b''
    for name, data, box in pictures:
        table += struct.pack('<24sIIii', name.encode(), at + len(body), len(data), box[0], box[1])
        body += data
    (HERE / 'menu_art.pack').write_bytes(table + body)
    print('menu_art.pack', len(table + body), 'bytes')

main()
