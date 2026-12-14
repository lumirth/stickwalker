"""Validate the public catalog and exercise downloads without a network or archive."""

import hashlib
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools import lint_text, sources


class ReferenceTests(unittest.TestCase):
    def test_local_links(self):
        with tempfile.TemporaryDirectory() as directory:
            guide = Path(directory) / "guide.md"
            guide.write_text(
                "# How much light?\n[one](#how-much-light) [two](guide.md#old) "
                "[three](missing.c) [four](https://example.org)\n"
            )
            problems = lint_text.problems(guide, guide.name)
            self.assertEqual(len(problems), 2)
            self.assertIn(
                "Update the local path or heading in guide.md#old", problems[0]
            )
            self.assertIn("missing.c", problems[1])

    def test_connect_goal(self):
        with tempfile.TemporaryDirectory() as directory:
            plan = Path(directory) / "plan.md"
            plan.write_text(
                "# Restore Connect\n\n## Restore Connect settings from a backup\n"
            )
            problems = lint_text.problems(plan, plan.name)
            self.assertEqual(len(problems), 1)
            self.assertIn("Describe the Connect experience", problems[0])

    def test_catalog(self):
        self.assertTrue(sources.inventory())

    def test_missing_citation(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            patch.object(sources, "ROOT", Path(directory)),
        ):
            (sources.ROOT / "SOURCES.md").write_text(
                "[board/pin.pdf]: https://example.org/pin.pdf\n"
            )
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
                self.assertIn(
                    "restore the pinned copy", sources.check_file(*args, True)
                )
                self.assertFalse(path.exists())
                body = b"reviewed"
                self.assertIsNone(sources.check_file(*args, True))
                self.assertIsNone(sources.check_file(*args, False))
                path.write_bytes(b"local copy")
                self.assertIn(
                    "restore the pinned copy", sources.check_file(*args, True)
                )
                self.assertEqual(path.read_bytes(), b"local copy")
                self.assertEqual(curl.call_count, 2)


if __name__ == "__main__":
    unittest.main()
