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
import ir_replay  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


class ReplayBuild(unittest.TestCase):
    def test_variants_under_one_name_run_their_own_code(self):
        # 2026-12-10: two decoder variants replayed under one binary name; the
        # older variant, replayed again, ran the newer one's binary.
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


if __name__ == "__main__":
    unittest.main()
