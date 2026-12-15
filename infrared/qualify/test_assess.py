"""Give correct-looking endings to the wrong participants and to the wrong attempts."""

import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import patch

from .assess import assess, gaps, verdict
from .plan import Trial, studies
from .evidence import Batch
from .review import action, combine

MEETING = {
    "trial": "601",
    "mode": "00",
    "side": "0",
    "role": "3",
    "original": "1",
    "accepted": "1",
    "local": "0",
    "remote": "15",
    "original_extra": "0",
    "invalid": "0",
    "wrong": "0",
    "probes": "2",
    "request_ms": "5",
    "original_request_ms": "4",
    "reply_us": "1250",
    "elapsed_ms": "625",
    "original_ms": "628",
}


class Score(unittest.TestCase):
    def test_handshake_from_the_players_side(self):
        # The first player is already listening when the second probes.
        self.assertEqual(action("field", MEETING), "Stick sends FA")
        later = MEETING | {"side": "1", "role": "4"}
        self.assertEqual(action("field", later), "Stick receives FA")
        self.assertEqual(action("field", later | {"mode": "32"}), "card refusal")
        self.assertEqual(action("trips", later | {"mode": "32"}), "first stroll")

    def test_first_try(self):
        self.assertEqual(verdict("field", MEETING), (True, True, True))
        for change in (
            {"probes": "3"},
            {"invalid": "1"},
            {"wrong": "1"},
            {"side": "1"},
            {"accepted": "0"},
        ):
            self.assertEqual(verdict("field", MEETING | change), (True, False, True))
        cartridge = MEETING | {
            "mode": "32",
            "probes": "1",
            "role": "0",
            "local": "3",
            "remote": "4",
        }
        with self.assertRaisesRegex(ValueError, "Check both participants"):
            verdict("field", MEETING | {"remote": "1"})
        with self.assertRaisesRegex(ValueError, "Check both participants"):
            verdict("trips", cartridge)
        with self.assertRaisesRegex(ValueError, "Check both participants"):
            verdict("field", cartridge | {"local": "0", "remote": "15"})
        self.assertEqual(verdict("field", cartridge), (True, True, True))
        self.assertEqual(
            verdict("field", cartridge | {"probes": "2"}), (True, False, True)
        )
        summary, errors = assess(
            Trial("field"), 601, [MEETING | {"original_extra": "2"}]
        )
        self.assertIn("Stick only 1", summary)
        self.assertIn("original controls", errors[0])

    def test_aim(self):
        miss = MEETING | {"accepted": "0"}
        for study in ("tilt", "dome"):
            with self.subTest(study=study):
                summary, errors = assess(Trial(study), 601, [miss])
                self.assertIn("original only 1", summary)
                self.assertTrue(
                    errors, "Require first-try matches when players aim at the diode"
                )

    def test_both_players(self):
        pair = MEETING | {
            "stagger": "1000",
            "left": "1",
            "right": "1",
            "missed": "0",
            "tx_left": "27",
            "tx_right": "27",
            "rx_left": "27",
            "rx_right": "26",
        }
        self.assertTrue(verdict("visits", pair)[1])
        for change in (
            {"right": "0"},
            {"tx_right": "26"},
            {"rx_left": "26"},
            {"missed": "1"},
            {"stagger": "-1000"},
        ):
            self.assertFalse(verdict("visits", pair | change)[1])

    def test_both_sides_of_a_limit(self):
        for field, name, limit, outside in (
            ("cm", "distance", 10, 11.25),
            ("yaw", "bearing", -15, -17.5),
            ("source_mw_sr", "weak", 0.9, 0.45),
        ):
            self.assertTrue(verdict(name, MEETING | {field: str(limit)})[2])
            self.assertFalse(verdict(name, MEETING | {field: str(outside)})[2])
        rows = [MEETING | {"source_mw_sr": str(p)} for p in (1.8, 0.9, 0.45, 0.225)]
        rows[2]["accepted"] = "0"
        rows[3]["original"] = "0"
        report, errors = assess(Trial("weak"), 601, rows)
        self.assertIn("==-+", report)
        self.assertIn("gap at source_mw_sr=0.45", report)
        self.assertFalse(errors)
        rows[1]["wrong"] = "1"
        report, errors = assess(Trial("weak"), 601, rows)
        self.assertIn("=--+", report)
        self.assertIn("source_mw_sr=0.9", errors[0])
        self.assertIn("1/2 required", report)

    def test_interior_gaps(self):
        def find(profile):
            return list(gaps(profile, range(len(profile))))

        self.assertEqual(find("--==--=+-+--"), ["4…5", "8"])
        self.assertEqual(find("++-.-==..."), ["2…4"])
        self.assertEqual(find("===+++.+.."), ["6"])
        self.assertEqual(find("..=--"), [])

    def test_cost_is_part_of_the_comparison(self):
        with self.assertRaisesRegex(ValueError, "Run field-heavy"):
            assess(Trial("field", clock="heavy"), 601, [MEETING | {"price": "grid"}])

    def test_saves_beyond_first_attempt(self):
        rows = [
            MEETING | {"probes": "4"},
            MEETING | {"trial": "602", "accepted": "0", "local": "2"},
            MEETING
            | {
                "trial": "603",
                "mode": "32",
                "probes": "1",
                "local": "3",
                "remote": "4",
            },
        ]
        summary, errors = assess(Trial("fringe", 3), 601, rows)
        self.assertFalse(errors)
        self.assertIn("correct after extra or imperfect reads 1", summary)
        self.assertIn("unfinished 1  one-sided saves 1", summary)

    def test_card_coverage(self):
        rows = [
            MEETING
            | {
                "case": "card",
                "point": str(p),
                "mode": mode,
                "probes": str(1 + (mode == "00")),
            }
            for p in range(12)
            for mode in ("32", "00", "60", "40", "52")
        ]
        self.assertFalse(assess(Trial("cards"), 601, rows)[1])
        rows[1] = rows[2]
        with self.assertRaisesRegex(ValueError, "mode"):
            assess(Trial("cards"), 601, rows)

    def test_incomplete(self):
        for rows in ([], [MEETING, MEETING], [MEETING, MEETING | {"invalid": None}]):
            with self.assertRaises(ValueError):
                assess(Trial("field", 2), 601, rows)

    def test_all_bytes(self):
        rows = [
            {
                "trial": "601",
                "peak": str(p),
                "out": "136",
                "lost": "0",
                "extra": "0",
                "correct": "1",
            }
            for p in (144, 36, 24, 18, 12, 9, 6, 4.5)
        ]
        rows[1]["lost"] = "1"
        rows[3]["correct"] = "0"
        report, errors = assess(Trial("diversity"), 601, rows)
        self.assertIn("18=0/1", report)
        self.assertEqual(errors, ["601 at 36 µW/cm²"])

    def test_search_keeps_every_selection(self):
        trial = Trial("field", stagger_ms=-450, turn_ms=500)
        row = MEETING | {"probes": "10", "original": "0", "wrong": "1"}
        self.assertFalse(verdict("field", row)[1])
        self.assertFalse(assess(trial, 601, [row])[1])
        self.assertTrue(
            assess(trial, 601, [row | {"accepted": "0"}])[1],
            "Count failures during alignment even if both originals missed",
        )

    def test_simultaneous_is_a_real_time(self):
        random = Trial("field")
        zero = Trial("field", stagger_ms=0, turn_ms=0, edge_fc=50, step_mv=4)
        self.assertEqual(random.command("peers", 17)[-2:], ["draw", "still"])
        self.assertEqual(zero.command("peers", 17)[-4:], ["50", "4", "0", "0"])
        self.assertIn("--stagger-ms 0 --turn-ms 0", zero.repeat(17))
        self.assertNotEqual(random.label(), zero.label())

    def test_reseat_the_same_pair(self):
        raised = Trial("dome", count=2)
        seated = Trial("dome", count=2, tip_mm=8.6)
        self.assertEqual(
            seated.command("peers", 17), [*raised.command("peers", 17), "8.6"],
            "Change only the projection when comparing the same two grips",
        )
        self.assertIn("--tip-mm 8.6", seated.repeat(17))
        self.assertNotEqual(raised.label(), seated.label())

    def test_parallel_outputs(self):
        for full in (True, False):
            labels = [trial.label() for trial in studies(full)]
            self.assertEqual(len(labels), len(set(labels)))
            self.assertIn(
                "dome-grid", labels, "Check the aim taught in the player guide"
            )


class Studies(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.binary = self.root / "peers"
        for name in ("peers", "game.so", "other.so"):
            (self.root / name).write_bytes(name.encode())
        self.trial = Trial("field")
        self.args = SimpleNamespace(first=601, full=True, resume=True)

    def run_study(self, name="study", trial=None):
        batch = Batch(self.root / name)
        batch.start(self.binary, self.args)
        csv = ",".join(MEETING) + "\n" + ",".join(MEETING.values()) + "\n"
        with patch("subprocess.run") as run:
            run.return_value.returncode = 0
            run.return_value.stdout = csv.encode()
            rows, resumed = batch.rows(trial or self.trial, self.binary)
            self.assertEqual(rows, [MEETING])
            self.assertEqual(run.called, not resumed)
            return resumed

    def test_only_reuse_identical_studies(self):
        self.assertFalse(self.run_study())
        self.assertTrue(self.run_study())
        self.assertFalse(self.run_study(trial=Trial("field", 2)))
        self.args.first += 1
        self.assertFalse(self.run_study())
        for name in ("game.so", "peers", "other.so"):
            (self.root / name).write_bytes(b"changed")
            self.assertFalse(self.run_study())
        self.args.resume = False
        self.assertFalse(self.run_study())

    def test_recompute_and_check_coordinates(self):
        self.run_study()
        self.args.first += 2
        self.run_study("other")
        folder = self.root / "study"
        with patch(f"{__package__}.review.studies", return_value=[self.trial]):
            self.assertEqual(len(list(combine([folder]))), 1)
            with self.assertRaisesRegex(ValueError, "disjoint"):
                list(combine([folder, folder]))
            with self.assertRaisesRegex(ValueError, "trial=603"):
                list(combine([folder, self.root / "other"]))
            self.binary.write_bytes(b"new")
            self.run_study("other")
            with self.assertRaisesRegex(ValueError, "binaries"):
                list(combine([folder, self.root / "other"]))
            (folder / "field-grid.csv").write_bytes(b"partial")
            with self.assertRaisesRegex(ValueError, "resume"):
                list(combine([folder]))
            self.args.first = 601
            self.binary.write_bytes(b"peers")
            self.assertFalse(self.run_study())


if __name__ == "__main__":
    unittest.main()
