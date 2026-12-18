#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Host-only tests using synthetic kernel archives and console records."""
import gzip
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import warnings
from zipfile import ZipFile


CHECKER = Path(__file__).with_name("begonia-pstore.py")
EXPECTED = b"Linux version 5.10.276 (synthetic) #42 SMP test-build-a"
REUSED_NUMBER = b"Linux version 5.10.276 (synthetic) #42 SMP test-build-b"


class PstoreTest(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.before = root / "before"
        self.after = root / "after"
        self.before.mkdir()
        self.after.mkdir()
        self.package = root / "kernel.zip"
        self.payload = gzip.compress(EXPECTED + b"\n", mtime=0) + b"dtb-a"
        with ZipFile(self.package, "w") as archive:
            archive.writestr("Image.gz-dtb", self.payload)
        self.readback = root / "boot.img"

    def write_readback(self, payload, size=None):
        header = bytearray(2048)
        header[:8] = b"ANDROID!"
        struct.pack_into("<I", header, 8, len(payload) if size is None else size)
        struct.pack_into("<II", header, 36, 2048, 2)
        self.readback.write_bytes(header + payload)

    def console(self, directory, file_number, version, tail=b""):
        path = directory / f"console-ramoops-{file_number}"
        path.write_bytes(b"[    0.000000] " + version + b"\n" + tail)

    def check(self, *options):
        return subprocess.run([sys.executable, str(CHECKER), str(self.package),
                               str(self.before), str(self.after), *options],
                              capture_output=True, text=True, check=False)

    def test_reject_reused_number_with_different_full_banner(self):
        self.console(self.after, 2, REUSED_NUMBER)
        result = self.check()
        self.assertEqual(result.returncode, 3)
        self.assertIn("different or ambiguous build", result.stdout)

    def test_reject_unchanged_record_even_in_another_slot(self):
        self.console(self.before, 1, EXPECTED)
        self.console(self.after, 2, EXPECTED)
        result = self.check()
        self.assertEqual(result.returncode, 3)
        self.assertIn("unchanged", result.stdout)

    def test_accept_changed_record_with_the_full_banner(self):
        self.console(self.before, 2, EXPECTED, b"older console")
        self.console(self.after, 2, EXPECTED, b"new console")
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("changed, matching build", result.stdout)

    def test_readback_matches_complete_payload(self):
        self.console(self.after, 2, EXPECTED)
        self.write_readback(self.payload)
        result = self.check("--boot-readback", str(self.readback))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Saved boot readback payload matches ZIP", result.stdout)

    def test_readback_rejects_same_kernel_with_different_dtb(self):
        self.console(self.after, 2, EXPECTED)
        self.write_readback(self.payload[:-1] + b"b")
        legacy = self.check()
        strict = self.check("--boot-readback", str(self.readback))
        self.assertEqual(legacy.returncode, 0, legacy.stderr)
        self.assertEqual(strict.returncode, 1)
        self.assertIn("Image.gz-dtb does not match ZIP", strict.stderr)

    def test_readback_does_not_override_stale_console_check(self):
        self.console(self.before, 1, EXPECTED)
        self.console(self.after, 2, EXPECTED)
        self.write_readback(self.payload)
        result = self.check("--boot-readback", str(self.readback))
        self.assertEqual(result.returncode, 3)
        self.assertIn("unchanged", result.stdout)

    def test_readback_rejects_truncated_payload(self):
        self.console(self.after, 2, EXPECTED)
        self.write_readback(self.payload[:-1], size=len(self.payload))
        result = self.check("--boot-readback", str(self.readback))
        self.assertEqual(result.returncode, 1)
        self.assertIn("Image.gz-dtb does not match ZIP", result.stderr)

    def test_reject_ambiguous_duplicate_zip_members(self):
        self.console(self.after, 2, EXPECTED)
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            with ZipFile(self.package, "a") as archive:
                archive.writestr("Image.gz-dtb", self.payload[:-1] + b"b")
        result = self.check()
        self.assertEqual(result.returncode, 1)
        self.assertIn("exactly one Image.gz-dtb", result.stderr)


if __name__ == "__main__":
    unittest.main()
