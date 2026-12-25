"""Tests for tools/check_release_zip.py: only the zip that was tested, with the right server.txt, may be published."""
import hashlib
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from check_release_zip import problems  # noqa: E402

KEYS = (ROOT / "gpu/netshim/spartanport_server_keys.h").read_text("utf-8")
GOOD = "161.35.189.165:31313\r\n"


class ReleaseZip(unittest.TestCase):
    def check(self, server, lines):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "a.zip"
            with zipfile.ZipFile(path, "w") as z:
                z.writestr("eyes-of-heaven-windows/README.txt", "x")
                if server is not None:
                    z.writestr("eyes-of-heaven-windows/server.txt", server)
            sha = hashlib.sha256(path.read_bytes()).hexdigest()
            return " ".join(problems(path, "\n".join(line.replace("SHA", sha) for line in lines), KEYS))

    NORMAL = "2026-12-25 10:00:00 zip=SHA net=clean size=2560x1440 VERDICT a: PASS - 2 players"
    FOUR_K = "2026-12-25 10:10:00 zip=SHA net=harsh size=3840x2160 VERDICT b: PASS - 2 players"
    CRASH = "2026-12-25 10:20:00 zip=SHA net=harsh size=3840x2160 VERDICT c: FAIL - copy A had 1 faults;"

    def test_the_tested_zip(self):
        self.assertEqual(self.check(GOOD, [self.NORMAL, self.FOUR_K]), "")

    def test_no_or_wrong_server(self):
        self.assertIn("no server.txt", self.check(None, [self.NORMAL, self.FOUR_K]))
        self.assertIn("no server.txt", self.check("\r\n", [self.NORMAL, self.FOUR_K]))
        self.assertIn("not the online server", self.check("127.0.0.1:31313", [self.NORMAL, self.FOUR_K]))

    def test_another_zip_was_tested(self):
        other = [line.replace("SHA", "0" * 64) for line in (self.NORMAL, self.FOUR_K)]
        self.assertIn("nobody tested", self.check(GOOD, other))
        self.assertIn("nobody tested", self.check(GOOD, []))

    def test_half_tested_or_failed(self):
        self.assertIn("4K", self.check(GOOD, [self.NORMAL]))
        self.assertIn("4K", self.check(GOOD, [self.NORMAL, self.FOUR_K.replace("3840x2160", "1920x1080")]))
        self.assertIn("first settings", self.check(GOOD, [self.FOUR_K]))
        self.assertIn("failed", self.check(GOOD, [self.NORMAL, self.FOUR_K, self.CRASH]))


if __name__ == "__main__":
    unittest.main()
