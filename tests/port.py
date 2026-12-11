#!/usr/bin/env python3
"""Exercise the real port workflow in an isolated checkout."""
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

source = Path(__file__).resolve().parents[1] / "pokewalker"


def run(*args, error=None):
    result = subprocess.run([sys.executable, root / "port.py", *args], capture_output=True, text=True)
    if error:
        assert result.returncode and error in result.stderr, result.stderr
    else:
        assert result.returncode == 0, result.stderr
    return result.stdout


def snapshot():
    return {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}


with TemporaryDirectory() as temp:
    root = Path(temp) / "pokewalker"
    root.mkdir()
    for directory in ("upstream", "patches"):
        shutil.copytree(source / directory, root / directory)
    for name in ("port.py", "upstream.sha256", "game.txt"):
        shutil.copyfile(source / name, root / name)
    initial = snapshot()
    edit = root.parent / "build/pw-edit"
    target = Path("src/globals.c")
    patch = root / "patches/src/globals.c.patch"
    output = root.parent / "native"

    run("edit")
    skipped = Path("src/support/ir.c")
    assert not (edit / skipped).exists()
    assert (root / "upstream" / skipped).is_file()
    assert run("save") == ""
    run("prepare", root / "upstream", error="separate build directory")
    run("prepare", edit, error="separate build directory")
    original = (edit / target).read_bytes()
    changed = b"/* A native change. */\n" + original
    (edit / target).write_bytes(changed)
    assert "+/* A native change. */" in run("diff")
    run("prepare", output, error="port.py save")
    run("edit", error="port.py save")
    assert run("save").strip() == "src/globals.c.patch"
    assert snapshot() == {**initial, patch.relative_to(root): patch.read_bytes()}
    run("prepare", output)
    run("check", output)
    assert (output / target).read_bytes() == changed
    (output / target).write_bytes(original)
    run("check", output, error="reconfigure")
    (edit / target).write_bytes(original)
    run("save")
    assert snapshot() == initial

    # A clean edit tree can follow a branch switch. A dirty one must survive.
    (edit / target).write_bytes(changed)
    run("save")
    saved = patch.read_bytes()
    patch.unlink()
    run("edit")
    assert (edit / target).read_bytes() == original
    (edit / target).write_bytes(changed + b"/* more */\n")
    patch.write_bytes(saved)
    run("save", error="stale")
    run("edit", error="Stale edits")
    assert (edit / target).read_bytes() == changed + b"/* more */\n"
    assert patch.read_bytes() == saved
    patch.unlink()
    (edit / target).write_bytes(original)

    renamed = root / "patches/src/other.c.patch"
    renamed.write_bytes(saved)
    run("check", error="scope or context")
    renamed.unlink()
    (root / "upstream" / skipped).write_bytes(changed)
    run("check", error="Restore the pinned tree")
    print("Verified pw source pin, exact patch scope, edit round trip and stale edit protection")
