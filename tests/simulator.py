"""Check sim/run's timing inputs and completion records without booting a chip."""

import hashlib
import io
import os
import runpy
import subprocess
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

commands = runpy.run_path(str(Path(__file__).resolve().parents[1] / "sim/run"))
scenarios = commands["scenarios"]
measure = commands["measure"]


class TimingTests(unittest.TestCase):
    def test_separate_symbols_need_a_function_to_time(self):
        error = io.StringIO()
        with patch("sys.argv", ["sim/run", "--elf", "separate.elf"]), redirect_stderr(error):
            with self.assertRaises(SystemExit) as stopped:
                commands["main"]()
        self.assertEqual(stopped.exception.code, 2)
        self.assertIn("Use --elf with --time FUNCTION", error.getvalue())

    def test_symbols_must_belong_to_the_booted_application(self):
        with TemporaryDirectory() as tmp, patch.dict(os.environ, IDF_TOOLS_PATH=tmp):
            elf = Path(tmp) / "stickwalker.elf"
            elf.write_bytes(b"this build")
            app = bytes(176) + hashlib.sha256(elf.read_bytes()).digest()
            nm = Path(tmp) / "tools/xtensa-esp-elf/v1/core/bin/xtensa-esp32s3-elf-nm"
            nm.parent.mkdir(parents=True)
            nm.touch()
            with patch("subprocess.check_output", return_value="4000 T ir_decode") as dump:
                self.assertEqual(measure(elf, app, ["ir_decode"]), "ir_decode=16384")
                elf.write_bytes(b"another build")
                with self.assertRaisesRegex(SystemExit, "stickwalker.elf"):
                    measure(elf, app, ["ir_decode"])
                dump.assert_called_once()


class ResumeTests(unittest.TestCase):
    def test_only_intact_successes_on_the_same_machine_are_reused(self):
        with TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            root = Path(tmp)
            runner, rom, flash = (root / f for f in ("runner", "rom", "flash"))
            for f in (runner, rom, flash):
                f.write_bytes(b"first build")
            env = {"STICK_SIM_ROM": str(rom), "STICK_SIM_IMAGE": str(flash)}
            cases = ["lead", "journey"]

            def play(*, resume=True, fail=None):
                ran = []

                def boot(cmd, env, stdout, **kwargs):
                    case = cmd[-1]
                    ran.append(case)
                    stdout.write(b"booted")
                    (Path(env["STICK_SIM_OUT"]) / "play.swir").write_text(case)
                    return subprocess.CompletedProcess(cmd, int(case == fail))

                with patch("subprocess.run", side_effect=boot):
                    scenarios(runner, root, cases, 1, env, io.StringIO(), resume=resume)
                return ran

            self.assertEqual(play(), cases)
            self.assertEqual(play(), [])
            (root / "journey/play.swir").write_text("truncated")
            self.assertEqual(play(), ["journey"])
            (root / "lead/run.log").unlink()
            self.assertEqual(play(), ["lead"])
            for f in (runner, rom, flash):
                f.write_bytes(b"next build")
                self.assertEqual(play(), cases)
            env["STICK_SIM_CPI"] = "2"
            self.assertEqual(play(), cases)
            # Even byte-identical output cannot rescue a failed rerun.
            with self.assertRaisesRegex(SystemExit, "journey"):
                play(resume=False, fail="journey")
            self.assertEqual(play(), ["journey"])


if __name__ == "__main__":
    unittest.main()
