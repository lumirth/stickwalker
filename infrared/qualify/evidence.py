"""Keep completed native observations through an interruption or a change of observer."""

import csv
import hashlib
import io
import json
import os
import subprocess
from threading import Lock


def digest(data):
    return hashlib.sha256(data).hexdigest()


class Batch:
    def __init__(self, folder):
        self.folder = folder
        self.index = folder / "run.json"
        self.lock = Lock()
        record = json.loads(self.index.read_text()) if self.index.is_file() else {}
        self.setup = record.get("setup")
        self.measured = record.get("measured", {})

    def start(self, binary, args):
        self.folder.mkdir(parents=True, exist_ok=True)
        setup = {
            "first": args.first,
            "full": args.full,
            "check_reads": "STICK_CHECK_READS" in os.environ,
            "binaries": {
                name: digest((binary.parent / name).read_bytes())
                for name in (binary.name, "game.so", "other.so")
            },
        }
        if not args.resume or setup != self.setup:
            self.measured = {}
        self.setup = setup
        self.save()

    def save(self):
        temp = self.index.with_suffix(".tmp")
        temp.write_text(
            json.dumps(
                {"setup": self.setup, "measured": self.measured},
                indent=2,
                sort_keys=True,
            )
            + "\n"
        )
        temp.replace(self.index)

    def rows(self, trial, binary=None):
        """Replay only the observer. Match the executable, arguments and exact CSV bytes."""
        key = trial.label()
        path = self.folder / f"{key}.csv"
        command = trial.command("peers", self.setup["first"])
        with self.lock:
            expected = self.measured.get(key)
        if expected and path.is_file():
            data = path.read_bytes()
            if expected == [command, digest(data)]:
                return list(csv.DictReader(io.StringIO(data.decode()))), True
        if binary is None:
            raise ValueError(
                f"{path} changed or incomplete. Resume the same qualification with --resume."
            )
        result = subprocess.run(
            [binary, *command[1:]], cwd=binary.parent, capture_output=True, check=False
        )
        if result.returncode:
            raise ValueError(
                f"bench exited {result.returncode}  {result.stderr.decode().strip()}"
            )
        temp = path.with_suffix(".tmp")
        temp.write_bytes(result.stdout)
        temp.replace(path)
        with self.lock:
            self.measured[key] = [command, digest(result.stdout)]
            self.save()
        return list(csv.DictReader(io.StringIO(result.stdout.decode()))), False
