# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads the zip made by eoh-report-test.exe with Python's zip reader and checks its contents.
Usage: python -I tests/eoh_report_check.py WORK_DIR"""
import os
import sys
import zipfile
from pathlib import Path

work = Path(sys.argv[1])
name = Path(os.environ["USERPROFILE"]).name
failures = 0


def check(label, ok):
    global failures
    print(("PASS: " if ok else "FAIL: ") + label)
    failures += not ok


with zipfile.ZipFile(work / "report.zip") as z:
    check("zip reads back without CRC errors", z.testzip() is None)
    names = sorted(z.namelist())
    check(f"holds the expected files {names}",
          names == ["last-run.txt", "launcher.ini", "pc-info.txt", "spartanport.ini"])
    texts = {n: z.read(n).decode("utf-8", "replace") for n in names}
    log = texts["last-run.txt"]
    check("log keeps its end", log.rstrip().endswith("\\<user>\\Saved"))
    check("no player's address in the log", "203.0.113" not in log and "relay: server <ip1>:31316" in log)
    check("log over 8 MB is cut to 8 MB",
          8 * 1024 * 1024 - 4096 <= len(log) <= 8 * 1024 * 1024 + 64 and "FIRST LINE" not in log)
    check("no half of an online message at the cut", "cb 00 71 07" not in log)
    check("pc-info notes the cut", "last-run.txt: only its last 8 MB are included" in texts["pc-info.txt"])
    for n, text in texts.items():
        check(f"no user name in {n}", f"\\{name}\\" not in text and f"\\{name}\n" not in text
              and f"Users\\{name}" not in text)
    check("settings kept", texts["spartanport.ini"] == "antialiasing=fsr3\n")
    packed = (work / "report.zip").stat().st_size
    check(f"compressed ({packed} bytes)", packed < 1024 * 1024)
sys.exit(1 if failures else 0)
