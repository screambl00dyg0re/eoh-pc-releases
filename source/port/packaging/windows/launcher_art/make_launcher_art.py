#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Renders launcher_art.html (the launcher's own drawings) to the pictures eoh_launcher_art.rc embeds.

    python make_launcher_art.py GAME_FOLDER\\sce_sys\\pic0.png [chrome-or-edge.exe] [picture names...]

Needs a Chromium browser and Pillow, and only when the drawings change: the pictures are in the repository.
Everything is drawn at twice the launcher's design size (1280 x 720), so it stays sharp on scaled screens.
scene.jpg and back.png show the game's promotional picture, and logo.png is the game's own logo (see README-EoH.txt, Credits).
"""
import pathlib, subprocess, sys, tempfile, urllib.parse
from concurrent.futures import ThreadPoolExecutor
from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
BROWSERS = [r'C:\Program Files\Google\Chrome\Application\chrome.exe',
            r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe']


def word(name, text, size, flat=''):
    return name, {'part': 'word', 't': text, 'size': size, 'flat': flat}, 1200, 200


# The home menu's words twice: white with ink around them, and flat for the marked one on its yellow plate.
JOBS = [('back', {'part': 'back'}, 1280, 720), ('scene', {'part': 'scene'}, 1280, 720),
        ('steam_band', {'part': 'band', 't': 'ONLINE'}, 1200, 76), word('play', 'PLAY', 44), word('play_on', 'PLAY', 44, '1'),
        word('head_files', 'YOUR GAME', 58), word('head_found', 'FOUND IT', 44), word('head_picture', 'PICTURE', 58),
        word('head_settings', 'SETTINGS', 58), word('done_on', 'DONE', 40, '1')]
for menu in ('ONLINE', 'SETTINGS', 'MODS', 'QUIT'):
    JOBS += [word(menu.lower(), menu, 34), word(menu.lower() + '_on', menu, 34, '1')]

# The other languages (eoh_texts.h's order), in the English word's place. ONLINE and MODS stay where they are the same.
WORDS = {'es': {'play': 'JUGAR', 'settings': 'AJUSTES', 'quit': 'SALIR', 'done': 'LISTO',
                'files': 'TU JUEGO', 'found': 'LISTO', 'picture': 'IMAGEN'},
         'fr': {'play': 'JOUER', 'online': 'EN LIGNE', 'settings': 'RÉGLAGES', 'quit': 'QUITTER', 'done': 'FINI',
                'files': 'VOTRE JEU', 'found': 'TROUVÉ', 'picture': 'IMAGE'},
         'it': {'play': 'GIOCA', 'settings': 'OPZIONI', 'mods': 'MOD', 'quit': 'ESCI', 'done': 'FATTO',
                'files': 'IL TUO GIOCO', 'found': 'TROVATO', 'picture': 'IMMAGINE'}}
for language, words in WORDS.items():
    for name, text in words.items():
        if name in ('play', 'online', 'settings', 'mods', 'quit'):
            size = 44 if name == 'play' else 34
            JOBS += [word(f'{language}_{name}', text, size), word(f'{language}_{name}_on', text, size, '1')]
        if name == 'done':
            JOBS.append(word(f'{language}_done_on', text, 36, '1'))
        if name in ('files', 'found', 'picture', 'settings'):
            JOBS.append(word(f'{language}_head_{name}', text, 44 if name == 'found' else 50 if len(text) > 9 else 58))


def main():
    picture = pathlib.Path(sys.argv[1]).resolve()
    more = sys.argv[2:]
    browser = more.pop(0) if more and more[0].endswith('.exe') else next(b for b in BROWSERS if pathlib.Path(b).exists())
    jobs = [job for job in JOBS if not more or job[0] in more]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        def render(job):
            name, query, w, h = job
            raw = pathlib.Path(tmp) / (name + '.png')
            if query['part'] in ('back', 'scene'):
                query['pic'] = picture.as_uri()
            url = (HERE / 'launcher_art.html').as_uri() + '?' + urllib.parse.urlencode(query, quote_via=urllib.parse.quote)
            # A headless window has a smallest width; the picture is cut to size afterwards.
            subprocess.run([browser, '--headless=new', '--disable-gpu', '--hide-scrollbars', '--allow-file-access-from-files',
                            f'--user-data-dir={tmp}/{name}', '--default-background-color=00000000',
                            '--force-device-scale-factor=2', f'--window-size={w},{max(h, 400)}',
                            f'--screenshot={raw}', url],
                           check=True, timeout=60, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            image = Image.open(raw).convert('RGBA').crop((0, 0, w * 2, h * 2))
            box = image.getbbox()
            assert box, name + ' is empty'
            if query['part'] == 'word':
                assert box[0] > 0 and box[1] > 0 and box[2] < w * 2 and box[3] < h * 2, (name, 'is cut off', box)
                image = image.crop(box)
                image.save(HERE / (name + '.png'), optimize=True)
            elif query['part'] == 'scene':
                image.convert('RGB').save(HERE / (name + '.jpg'), quality=92, subsampling=0, optimize=True)
            else:
                image.convert('RGB').save(HERE / (name + '.png'), optimize=True)
            return name, image.size
        with ThreadPoolExecutor(6) as pool:
            for name, size in pool.map(render, jobs):
                print(name, size)


if __name__ == '__main__':
    main()
