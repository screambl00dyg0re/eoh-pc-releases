#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Adds the missing NID#library -> name entries of a prepared game to src/import_names.inc.

The runtime finds its functions by symbol name (runtime_lookup), so an import whose NID is not in
import_names.inc never reaches an implementation that exists. This reads the imports left to the
host runtime (out/link.json, from link_modules.py) and the public PS4 symbol list shadPS4 ships
(src/core/aerolib/aerolib.inl), and appends one line per import that is missing. Entries already in
the file are never changed. libScePosix imports are listed under libkernel, as runtime.c looks
them up.

    python tools/import_names.py OUT_DIR AEROLIB_INL [--check]
"""
import argparse
import json
from pathlib import Path
import re
import sys

INC = Path(__file__).resolve().parent.parent / 'src' / 'import_names.inc'


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('out', type=Path, help='output folder of link_modules.py (holds link.json)')
    parser.add_argument('aerolib', type=Path, help="shadPS4's src/core/aerolib/aerolib.inl")
    parser.add_argument('--check', action='store_true', help='only report, do not write')
    args = parser.parse_args()
    imports = json.loads((args.out / 'link.json').read_text(encoding='utf-8'))['unresolved_imports']
    names = dict(re.findall(r'STUB\("([^"]+)",\s*([A-Za-z0-9_]+)\)', args.aerolib.read_text(encoding='utf-8')))
    text = INC.read_text(encoding='utf-8')
    known = set(re.findall(r'\{"([^"]+)","', text))
    added, unnamed = [], []
    for name in imports:
        nid, _, library = name.partition('#')
        key = f'{nid}#libkernel' if library == 'libScePosix' else name
        if key in known:
            continue
        known.add(key)
        if nid in names:
            added.append(f'{{"{key}","{names[nid]}"}},')
        else:
            unnamed.append(key)
    print(f'{len(imports)} host imports; {len(added)} names added; {len(unnamed)} without a public name')
    for key in unnamed:
        print(f'  no name: {key}')
    if added and not args.check:
        if not text.endswith('\n'):
            text += '\n'
        INC.write_text(text + '\n'.join(added) + '\n', encoding='utf-8', newline='\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
