#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Is this zip the one that was tested? python -I tools/check_release_zip.py ZIP out/zip-checks.txt gpu/netshim/spartanport_server_keys.h
tools/online-test/run.sh --zip writes one line per finished check into zip-checks.txt, with the zip's SHA-256. This refuses a zip
  - without server.txt, or with another address in it than the online server the game knows (beta 6 went out without it),
  - that never played and passed a match, and one on a bad connection at 4K (only that one found beta 7's crash),
  - with a check that failed. When a failure was the test's own fault, take its line out by hand, and say so in the notes.
publish_release.sh runs it on the zip it downloaded from GitHub, just before the release is made."""
import hashlib
import re
import sys
import zipfile
from pathlib import Path


def problems(zip_path, checks, keys):
    found = []
    known = re.findall(r'^\s*\{"([^"]+)",\s*(\d+),', keys, re.M)
    with zipfile.ZipFile(zip_path) as z:
        names = [n for n in z.namelist() if re.fullmatch(r"[^/]+/server\.txt", n)]
        lines = z.read(names[0]).decode("utf-8-sig", "replace").split("\n") if names else [""]
    address = lines[0].strip()
    if not address:
        found.append("it has no server.txt, or an empty one: nobody could play online")
    elif address not in [f"{host}:{port}" for host, port in known]:
        found.append(f"its server.txt says {address}, which is not the online server the game knows")
    sha = hashlib.sha256(Path(zip_path).read_bytes()).hexdigest()
    mine = [line for line in checks.splitlines() if f" zip={sha} " in line]
    passed = [line for line in mine if ": PASS - " in line]
    found += [f"a check of it failed: {line}" for line in mine if ": FAIL -" in line]
    if not mine:
        found.append(f"nobody tested this exact file (SHA-256 {sha}): run.sh NAME --zip FILE first")
    else:
        if not any(" net=harsh " not in line for line in passed):
            found.append("it has not passed a match with its own first settings (run.sh NAME --zip FILE)")
        if not any(" net=harsh " in line and " size=3840x2160 " in line for line in passed):
            found.append("it has not passed at 4K on a bad connection (--net harsh, SPARTAN_EOH_RENDER_SIZE=3840x2160)")
    return found


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    checks_file = Path(sys.argv[2])
    bad = problems(sys.argv[1], checks_file.read_text("utf-8", "replace") if checks_file.is_file() else "", Path(sys.argv[3]).read_text("utf-8"))
    for line in bad:
        print(f"This zip must not be published: {line}", file=sys.stderr)
    if bad:
        sys.exit(1)
    print("The zip is the tested one: server.txt, a normal match and 4K on a bad connection.")
