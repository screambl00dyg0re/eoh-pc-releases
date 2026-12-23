# SPDX-License-Identifier: GPL-2.0-or-later
"""Zips a folder for release with standard zip paths (forward slashes; Windows PowerShell 5.1's
Compress-Archive writes backslashes, which 7-Zip warns about and Linux unzip turns into file names).
Usage: python -I make_zip.py FOLDER OUT.zip   (the folder's name becomes the top folder in the zip)"""
import sys
import zipfile
from pathlib import Path

folder, out = Path(sys.argv[1]), Path(sys.argv[2])
files = sorted(p for p in folder.rglob("*") if p.is_file())
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for path in files:
        z.write(path, f"{folder.name}/{path.relative_to(folder).as_posix()}")
with zipfile.ZipFile(out) as z:
    names = z.namelist()
    bad = [n for n in names if "\\" in n or n.startswith("/") or ".." in n.split("/")]
    if bad or len(names) != len(files) or z.testzip() is not None:
        sys.exit(f"make_zip: bad zip {out}: {bad[:5]}")
print(f"{out}: {len(files)} files")
