#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""tools/server/eoh-backup.py: runs ON the server as /usr/local/sbin/eoh-backup. Writes a copy of the accounts (taken
safely while shadNet runs, and checked) and its settings to standard output as a .tar.gz. The backup key on the owner's
PC can start this and nothing else (backup-setup.sh). It never changes anything."""
import io, os, sqlite3, sys, tarfile, tempfile

LIVE = "/opt/shadnet"
with tempfile.TemporaryDirectory(dir="/root") as d:
    copy = os.path.join(d, "shadnet.db")
    source, target = sqlite3.connect("file:%s/db/shadnet.db?mode=ro" % LIVE, uri=True), sqlite3.connect(copy)
    source.backup(target)
    ok = target.execute("PRAGMA integrity_check").fetchone()[0]
    accounts = target.execute("SELECT COUNT(*) FROM account").fetchone()[0]
    source.close(), target.close()
    if ok != "ok":
        sys.exit("the copy of the accounts is damaged: %s" % ok)
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz") as tar:
        tar.add(copy, "db/shadnet.db")
        for name in ("shadnet.cfg", "worlds.cfg", "scoreboards.cfg", "clientversions.cfg"):
            tar.add(os.path.join(LIVE, name), name)
    sys.stdout.buffer.write(out.getvalue())
    print("%d accounts, checked" % accounts, file=sys.stderr)
