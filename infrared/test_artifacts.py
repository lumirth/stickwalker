import os
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch

import artifacts


class Rebuild(unittest.TestCase):
    def test_curve_is_a_build_input(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            physics = root / "physics"
            physics.mkdir()
            curve = physics / "fig5.inc"
            curve.write_bytes(b"10.5")

            def key():
                return artifacts.fingerprint([], artifacts.lab_inputs(["physics"]))

            with patch.object(artifacts, "LAB", root):
                first = key()
                (physics / "README.md").write_text("Why capacitance varies")
                self.assertEqual(first, key())
                curve.write_bytes(b"11")
                self.assertNotEqual(first, key(), "Rebuild when the diode curve changes")

    def test_source_and_options(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "headers"
            source.mkdir()
            h = source / "clock.h"
            h.write_bytes(b"8")
            changed = h.stat().st_mtime_ns
            binary = root / "bench"
            build = Mock(side_effect=lambda: binary.write_bytes(h.read_bytes()))
            with patch.object(artifacts, "CACHE", root / "cache"):
                artifacts.product(binary, ["-O3"], [source], build)
                binary.write_bytes(b"local")
                artifacts.product(binary, ["-O3"], [source], build)
                self.assertEqual(binary.read_bytes(), b"8")
                build.assert_called_once()
                h.write_bytes(b"9")
                os.utime(h, ns=(changed, changed))
                artifacts.product(binary, ["-O3"], [source], build)
                self.assertEqual(binary.read_bytes(), b"9")
                artifacts.product(binary, ["-O1"], [source], build)
                self.assertEqual(build.call_count, 3)

    def test_interrupted_build(self):
        with TemporaryDirectory() as temp, patch.object(artifacts, "CACHE", Path(temp)):
            binary = Path(temp) / "game.so"

            def fail():
                binary.write_bytes(b"unfinished")
                raise RuntimeError

            with self.assertRaises(RuntimeError):
                artifacts.product(binary, [], [], fail)
            artifacts.product(binary, [], [], lambda: binary.write_bytes(b"rebuilt"))
            self.assertEqual(binary.read_bytes(), b"rebuilt")

    def test_simultaneous_builds_use_the_same_binary_on_distinct_inodes(self):
        # The second build finishes first. Different temporary paths can
        # make two valid link products differ even with identical sources.
        with TemporaryDirectory() as temp:
            root = Path(temp)
            first, second = (root / name / "game.so" for name in ("a", "b"))
            first.parent.mkdir()
            second.parent.mkdir()

            def delayed():
                artifacts.product(second, [], [], lambda: second.write_bytes(b"winner"))
                first.write_bytes(b"late")

            with patch.object(artifacts, "CACHE", root / "cache"):
                artifacts.product(first, [], [], delayed)
                self.assertEqual(
                    first.read_bytes(),
                    second.read_bytes(),
                    "Use the first published binary in every concurrent qualification",
                )
                self.assertFalse(
                    first.samefile(second), "Each player needs independent game state"
                )
                second.write_bytes(b"changed")
                artifacts.product(first, [], [], self.fail)
                self.assertEqual(first.read_bytes(), b"winner")
