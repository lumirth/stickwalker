import os
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch

import artifacts


class Rebuild(unittest.TestCase):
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
