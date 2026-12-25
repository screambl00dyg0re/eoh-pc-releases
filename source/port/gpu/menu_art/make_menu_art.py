#!/usr/bin/env python3
"""Renders menu_art.html (the Eyes of Heaven menu's own drawings) into menu_art.pack, which the overlay embeds.

    python make_menu_art.py GAME_FOLDER\\sce_sys\\pic0.png [chrome-or-edge.exe] [--only=name,name]

--only draws just those and leaves the others in the pack as they are.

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
HEADINGS = ['Game', 'Controls', 'Sound', 'Extras', 'Buttons', 'Mods', 'Cheats', 'Advanced',
            'Trophies', 'Friends', 'Practice', 'Graphics', 'Performance', 'Popups', 'Mouse']

def main():
    only = next((a[7:].split(',') for a in sys.argv if a.startswith('--only=')), None)
    sys.argv = [a for a in sys.argv if not a.startswith('--only=')]
    picture = pathlib.Path(sys.argv[1]).resolve().as_uri()
    browser = sys.argv[2] if len(sys.argv) > 2 else next(b for b in BROWSERS if pathlib.Path(b).exists())
    jobs = [('ribbon_top', 'ribbon=top', 2600, 560), ('ribbon_low', 'ribbon=low', 2600, 560)]
    jobs += [('eyes', 'eyes=' + urllib.parse.quote(picture), 1200, 400)]
    jobs += [('head_' + h, 'heading=' + h, 1700, 560) for h in HEADINGS]
    for kind, count in (('size', 4), ('edge', 6), ('blur', 3), ('dof', 2)):
        jobs += [(f'{kind}_{v}', f'example={kind}&v={v}', 920, 436) for v in range(count)]
    for device, w, h, kinds in (('ps', 680, 545, ' lit'), ('xbox', 680, 545, ' lit'), ('cap', 144, 144, ' lit'), # plain, and all pressed
                                ('mouse', 366, 528, ' lit'), ('board', 1622, 527, ' used lit')):
        jobs += [(f'device_{device}' + (kind and '_' + kind), f'device={device}&{kind}', w, h) for kind in kinds.split(' ')]
    kept = {}
    if only:
        old = (HERE / 'menu_art.pack').read_bytes()
        for i in range(struct.unpack_from('<I', old, 4)[0]):
            name, start, size, x, y = struct.unpack_from('<24sIIii', old, 8 + 40 * i)
            kept[name.rstrip(b'\0').decode()] = (old[start:start + size], (x, y))
        missing = [j[0] for j in jobs if j[0] not in only and j[0] not in kept]
        assert not missing, missing
    names = [j[0] for j in jobs]
    jobs = [j for j in jobs if not only or j[0] in only]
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
    drawn = {name: (data, box) for name, data, box in pictures}
    pictures = [(name, *(drawn.get(name) or kept[name])) for name in names]
    at = 8 + 40 * len(pictures)
    table, body = b'EOHM' + struct.pack('<I', len(pictures)), b''
    for name, data, box in pictures:
        table += struct.pack('<24sIIii', name.encode(), at + len(body), len(data), box[0], box[1])
        body += data
    (HERE / 'menu_art.pack').write_bytes(table + body)
    print('menu_art.pack', len(table + body), 'bytes')

main()
