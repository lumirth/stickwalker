"""Validate the public catalog and exercise downloads without a network or archive."""

import hashlib
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools import lint_text, sources


class ReferenceTests(unittest.TestCase):
    def test_trim_drawing(self):
        """Measure the two lead profiles in mm before the illustration is scaled."""
        path = sources.ROOT / "crates/sw-desktop/assets/diode-trim.svg"
        parts = {node.get("id"): node for node in ET.parse(path).iter()}
        fix = "Use nominal BPV10NF dimensions from Vishay 81503 p. 4, including the asymmetric anode shoulder"
        for lead, length, shoulder, center in (
            ("cathode", 34.9 - 1.5, 1.0, -1.27),
            ("anode", 34.9, 0.8, 1.27),
        ):
            points = [tuple(map(float, xy.split(","))) for xy in parts[lead].get("points").split()]
            xs, ys = zip(*points)
            self.assertAlmostEqual(min(xs), 8.6, msg=fix)
            self.assertAlmostEqual(max(xs), length, msg=fix)
            tip = [y for x, y in points if x == max(xs)]
            self.assertAlmostEqual(max(tip) - min(tip), 0.63, msg=fix)
            self.assertAlmostEqual((max(tip) + min(tip)) / 2, center, msg=fix)
            self.assertAlmostEqual(max(ys) - min(ys), shoulder, msg=fix)
            if lead == "anode":
                self.assertAlmostEqual(max(ys), max(tip), msg=fix)

        band = parts["first-cut"]
        start = float(band.get("x")) - 8.6
        end = start + float(band.get("width"))
        fix = "Shade the full 6–7 mm first-cut range measured from the rim"
        self.assertAlmostEqual(start, 6, msg=fix)
        self.assertAlmostEqual(end, 7, msg=fix)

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
