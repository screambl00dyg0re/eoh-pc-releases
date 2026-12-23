#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The launcher's translations (packaging/windows/eoh_texts.c): every text in Tr() or Tn() has them, none is left over,
and each has the English one's placeholders, bold marks and edges."""
import pathlib, re, sys

PORT = pathlib.Path(__file__).resolve().parent.parent
WINDOWS = PORT / 'packaging/windows'
LITERAL = r'"(?:[^"\\\n]|\\.)*"'
GROUP = LITERAL + r'(?:\s*L?' + LITERAL + ')*'


def text(group):
    return ''.join(re.findall(r'"((?:[^"\\\n]|\\.)*)"', group))


def read(path):
    return path.read_text(encoding='utf-8')


used = {}
for name in ('eoh_launcher.c', 'eoh_ui.cpp'):
    for m in re.finditer(r'\bT[rn]\(\s*(' + GROUP + r')\s*\)', read(WINDOWS / name)):
        used.setdefault(text(m.group(1)), name)
# Texts that reach the launcher from elsewhere: Steam's answers, the game check's, and what to do for the trophies.
steam = read(WINDOWS / 'eoh_steam.c').replace('APP_NAME_W', '''L"JoJo's Bizarre Adventure: Eyes of Heaven"''')
elsewhere = {text(m.group()) for m in re.finditer(GROUP, steam)}
elsewhere |= {text(m.group()).removeprefix('message: ').removesuffix('\\n') for m in re.finditer(GROUP, read(PORT / 'src/prepare_game.c'))}
trophies = {m.group(1) for m in re.finditer(r'","((?:[^"\\]|\\.)*)"\}', read(PORT / 'src/eoh_trophy_texts.h'))}

table = {}
problems = []
source = read(WINDOWS / 'eoh_texts.c')
for m in re.finditer(r'\{(' + LITERAL + r'),\s*(' + LITERAL + r'),\s*(' + LITERAL + r'),\s*(' + LITERAL + r')\},', source):
    row = [text(g) for g in m.groups()]
    if row[0] in table:
        problems.append('twice: ' + row[0])
    table[row[0]] = row[1:]
for key in list(used) + sorted(trophies):
    if key not in table:
        problems.append('not translated: ' + key)
for key, others in table.items():
    if key not in used and key not in elsewhere and key not in trophies:
        problems.append('nothing uses: ' + key)
    for language, other in zip(('es', 'fr', 'it'), others):
        for what, pattern in (('placeholders', r'%[a-z]+'), ('bold marks', r'\*\*'), ('line ends', r'\\n')):
            if re.findall(pattern, key) != re.findall(pattern, other):
                problems.append(f'{language}, other {what}: {key}')
        if key[:1].isspace() != other[:1].isspace() or key[-1:].isspace() != other[-1:].isspace():
            problems.append(f'{language}, other edges: {key}')
for p in problems:
    print('FAIL:', p)
if not problems:
    print(f'PASS: launcher translations ({len(table)} texts in 3 languages)')
sys.exit(bool(problems))
