"""Validate the public catalog and exercise downloads without a network or archive."""
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools import sources


class ReferenceTests(unittest.TestCase):
    def test_catalog(self):
        self.assertTrue(sources.inventory())

    def test_missing_citation(self):
        with tempfile.TemporaryDirectory() as directory, patch.object(sources, "ROOT", Path(directory)):
            (sources.ROOT / "SOURCES.md").write_text("[board/pin.pdf]: https://example.org/pin.pdf\n")
            with self.assertRaisesRegex(SystemExit, "Link each archived source"):
                sources.inventory()

    def test_changed_download_and_local_copy(self):
        expected = hashlib.sha256(b"reviewed").hexdigest()
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "board/pin.pdf"
            args = path, "https://example.org/pin.pdf", expected
            self.assertIn("tools/sources.py fetch", sources.check_file(*args, False))

            def download(cmd, check):
                cmd[cmd.index("--output") + 1].write_bytes(body)

            with patch.object(sources.subprocess, "run", side_effect=download) as curl:
                body = b"new edition"
                self.assertIn("restore the pinned copy", sources.check_file(*args, True))
                self.assertFalse(path.exists())
                body = b"reviewed"
                self.assertIsNone(sources.check_file(*args, True))
                self.assertIsNone(sources.check_file(*args, False))
                path.write_bytes(b"local copy")
                self.assertIn("restore the pinned copy", sources.check_file(*args, True))
                self.assertEqual(path.read_bytes(), b"local copy")
                self.assertEqual(curl.call_count, 2)


if __name__ == "__main__":
    unittest.main()
