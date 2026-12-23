#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Refuses to let private details out: python -I tools/check_private.py ZIP | TEXT_FILE | FOLDER_OF_A_GIT_REPOSITORY ...
Looks in every text file for internet addresses that are not example addresses or on the list below (beta 5's source
zip had a real home address in its tests), private keys and access tokens, and this PC's Windows user name in a path.
In programs and pictures only the last two: four numbers with dots are mostly versions there.
Prints file and line, never the secret itself. publish_release.sh runs it on both zips and the notes before anything goes out."""
import ipaddress
import os
import re
import subprocess
import sys
import zipfile
from pathlib import Path

# Public on purpose: our game server and well-known resolvers, or not addresses at all (versions, near-miss tests).
KNOWN = {"161.35.189.165", "1.1.1.1", "8.8.8.8", "1.2.3.4", "1.0.0.0", "6.0.0.0", "172.15.0.1", "172.32.0.1",
         "192.169.0.1", "1.3.6.1", "8.8.3.2", "2.2.2.6"}
ADDRESS = re.compile(rb"(?<![\d.])(?:\d{1,3}\.){3}\d{1,3}(?!\.?\d)")
SECRET = re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----\s+[A-Za-z0-9+/]{20}|gh[opsu]_[A-Za-z0-9]{30}|"
                    rb"github_pat_\w{30}|dop_v1_[0-9a-f]{30}|AKIA[0-9A-Z]{16}")

# In programs: Amazon's form is also in word lists (libunistring), and GnuTLS carries published keys to test itself with.
IN_PROGRAMS = re.compile(SECRET.pattern.replace(rb"|AKIA[0-9A-Z]{16}", b""))
TEST_KEYS = "libgnutls-30.dll"


def files(where):
    if where.is_file() and not zipfile.is_zipfile(where):
        yield where.name, where.read_bytes()
    elif where.is_file():
        with zipfile.ZipFile(where) as z:
            for name in z.namelist():
                yield name, z.read(name)
    else:
        listed = subprocess.run(["git", "-C", str(where), "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                                capture_output=True, check=True).stdout
        for name in listed.decode().split("\0"):
            if name and (where / name).is_file():
                yield name, (where / name).read_bytes()


def private_address(text):
    try:
        a = ipaddress.ip_address(text)
    except ValueError:  # a part above 255, or 01.002: not an address
        return False
    if a in ipaddress.ip_network("100.64.0.0/10"):  # Tailscale gives every PC its own; 100.64.0.x is our example
        return a not in ipaddress.ip_network("100.64.0.0/24")
    return a.is_global and not a.is_multicast and text not in KNOWN


user = os.environ.get("USERNAME", "")
path = re.compile(rb"users[\\/]+" + re.escape(user.encode()) + rb"(?!\w)", re.I) if len(user) > 2 else None
wide = re.compile(re.escape("users\\".encode("utf-16-le")) + re.escape(user.encode("utf-16-le")), re.I) if path else None
found = count = programs = 0
for name, data in (pair for where in sys.argv[1:] for pair in files(Path(where))):
    if b"\0" in data[:8192]:
        programs += 1
        hits = ["a key or token"] * any(m[0][:1] != b"-" or not name.endswith(TEST_KEYS) for m in IN_PROGRAMS.finditer(data))
        hits += ["the Windows user name"] * bool(path and (path.search(data) or wide.search(data)))
        for what in hits:
            print(f"PRIVATE? {name}: {what}")
        found += len(hits)
        continue
    count += 1
    hits = [(m.start(), "an internet address") for m in ADDRESS.finditer(data) if private_address(m[0].decode())]
    hits += [(m.start(), "a key or token") for m in SECRET.finditer(data)]
    hits += [(m.start(), "the Windows user name") for m in path.finditer(data)] if path else []
    for at, what in hits:
        print(f"PRIVATE? {name}:{data.count(b'\n', 0, at) + 1}: {what}")
    found += len(hits)
print(f"{count} text files and {programs} others, {found} private details" if count else "nothing to check")
sys.exit(1 if found or not count else 0)
