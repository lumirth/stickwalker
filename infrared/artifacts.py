"""Reuse native binaries across studies. Every invocation starts a new world."""

import hashlib
import os
import shutil
import subprocess
import sys
from functools import cache
from pathlib import Path
from tempfile import TemporaryDirectory

LAB = Path(__file__).resolve().parent
ROOT = LAB.parent
CACHE = ROOT / "build/infrared"


@cache
def toolchain():
    cc = shutil.which(os.environ.get("CC", "cc"))
    if not cc:
        raise SystemExit("Set CC to a C11 compiler.")
    settings = (
        "PATH",
        "CPATH",
        "C_INCLUDE_PATH",
        "LIBRARY_PATH",
        "COMPILER_PATH",
        "SDKROOT",
        "DEVELOPER_DIR",
        "MACOSX_DEPLOYMENT_TARGET",
    )
    version = subprocess.check_output([cc, "--version"])
    return (
        cc,
        version,
        os.stat(cc).st_mtime_ns,
        os.uname().machine,
        sys.version,
        *(os.environ.get(s) for s in settings),
    )


def fingerprint(flags, inputs):
    h = hashlib.sha256(repr((toolchain(), flags)).encode())
    for source in inputs:
        if source.is_symlink():
            raise SystemExit(f"Use a regular source at {source}.")
        for path in sorted(source.rglob("*")) if source.is_dir() else [source]:
            if path.is_symlink():
                raise SystemExit(
                    f"Use regular source files in the native build at {path}."
                )
            if path.is_file() and (
                not path.is_relative_to(LAB) or "__pycache__" not in path.parts
            ):
                h.update(bytes(path) + b"\0")
                h.update(hashlib.sha256(path.read_bytes()).digest())
    return h.hexdigest()


def product(output, flags, inputs, build):
    files = [Path(__file__), LAB / "run", LAB / "native.py", *inputs]
    key = fingerprint(flags, files)
    cached = CACHE / f"{output.name}-{key}"
    if cached.is_file():
        shutil.copy(cached, output)
        return
    build()
    if key != fingerprint(flags, files):
        raise SystemExit("Sources changed during compilation. Run the study again.")
    CACHE.mkdir(parents=True, exist_ok=True)
    # Publish a complete file only if this is the first builder to finish.
    # Concurrent linkers can embed different build paths. Qualification
    # compares binary hashes, so all runs must use the winning bytes.
    with TemporaryDirectory(dir=CACHE) as tmp:
        try:
            os.link(shutil.copy(output, tmp), cached)
        except FileExistsError:
            # Each player needs a private inode for an independent dlopen.
            with TemporaryDirectory(dir=output.parent) as local:
                Path(shutil.copy(cached, local)).replace(output)


def lab_inputs(groups):
    # The compiler also sees data tables such as physics/fig5.inc.
    # Only the observer and documentation are independent of the build.
    for group in groups:
        for path in sorted((LAB / group).rglob("*")):
            if path.is_file() and path.suffix not in {".py", ".pyc", ".md"}:
                yield path


def foreground():
    root = ROOT / "pokewalker"
    return [
        root / name
        for name in (
            "upstream",
            "patches",
            "port",
            "include",
            "game.txt",
            "upstream.sha256",
            "port.py",
        )
    ]
