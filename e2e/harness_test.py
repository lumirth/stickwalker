#!/usr/bin/env python3
"""Checks on the harnesses themselves: a run must measure the code under test.

    python3 e2e/harness_test.py
"""

import os
import shutil
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import freshness  # noqa: E402
import ir_replay  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


class ReplayBuild(unittest.TestCase):
    def test_variants_under_one_name_run_their_own_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp, "a"), Path(tmp, "b")
            shutil.copytree(ROOT / "main/infrared", a)
            shutil.copytree(ROOT / "main/infrared", b)
            first_a = ir_replay.build(str(a), "harness_test")
            bytes_a = Path(first_a).read_bytes()
            time.sleep(0.01)
            with open(b / "infrared_decoder.c", "a") as fh:
                fh.write("\nint harness_test_variant_b = 1;\n")
            built_b = ir_replay.build(str(b), "harness_test")
            again_a = ir_replay.build(str(a), "harness_test")
            self.assertNotEqual(built_b, again_a)
            self.assertEqual(Path(again_a).read_bytes(), bytes_a)
            self.assertIn(b"harness_test_variant_b", Path(built_b).read_bytes())


class Freshness(unittest.TestCase):
    def test_firmware_built_before_a_decoder_edit_is_refused(self):
        decoder = ROOT / "main/infrared/infrared_decoder.c"
        with tempfile.TemporaryDirectory() as tmp:
            elf = Path(tmp, "stickwalker.elf")
            elf.write_bytes(b"")
            edited = decoder.stat().st_mtime
            os.utime(elf, (edited - 1, edited - 1))
            with self.assertRaises(SystemExit) as refused:
                freshness.require_fresh(elf, "firmware", "firmware")
            self.assertIn("rebuild it", str(refused.exception))
            os.utime(elf, (edited + 1, edited + 1))
            freshness.require_fresh(elf, "firmware", "firmware")

    def test_groups_are_listed(self):
        for group in ("firmware", "ir_verify"):
            self.assertTrue(freshness.sources(group)[0], group)


class TextLint(unittest.TestCase):
    def run_lint(self, name: str, text: str) -> int:
        import subprocess
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / name
            path.write_text(text)
            return subprocess.run([sys.executable, str(ROOT / "tools/lint_text.py"), str(path)],
                                  capture_output=True).returncode

    def test_a_result_in_a_comment_is_refused(self):
        self.assertEqual(self.run_lint("a.c", "/* A start split by the dead time (#198) */\nint x;\n"), 1)
        self.assertEqual(self.run_lint("b.rs", "// failed on stream 24\nfn f() {}\n"), 1)
        self.assertEqual(self.run_lint("c.md", "Joint seed 0x2545f491 failed twice.\n"), 1)

    def test_a_cause_passes(self):
        self.assertEqual(self.run_lint("a.c", "#define X 1\n/* A tail only falls. */\nint a[2]; // see streams 0-3\n"), 0)


if __name__ == "__main__":
    unittest.main()
