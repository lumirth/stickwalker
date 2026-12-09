"""Refuse to run on binaries older than their sources.

build/, e2e/target and build/esp32sim hold whatever was built last, from any
tree. A run on a stale binary reports on code that is not the code under test,
so the harnesses check before they start. STICK_ALLOW_STALE=1 runs anyway.
"""

import os
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FIRMWARE_SOURCES = ("main", "components", "CMakeLists.txt", "sdkconfig.defaults", "partitions.csv")
SOURCE_SUFFIXES = {".c", ".h", ".S", ".s", ".cpp", ".txt", ".cmake", ".defaults", ".csv", ".rs", ".toml"}


def _newest(paths) -> tuple[float, Path | None]:
    newest, which = 0.0, None
    for path in paths:
        path = Path(path)
        if not path.exists():
            continue
        files = [path] if path.is_file() else (p for p in path.rglob("*") if p.is_file())
        for f in files:
            if f.suffix not in SOURCE_SUFFIXES and f.name not in ("CMakeLists.txt",):
                continue
            m = f.stat().st_mtime
            if m > newest:
                newest, which = m, f
    return newest, which


def require_fresh(binary: Path, sources, what: str, root: Path = ROOT) -> None:
    """Exit if binary is missing or older than the newest of sources (relative to root)."""
    if os.environ.get("STICK_ALLOW_STALE") == "1":
        return
    binary = Path(binary)
    if not binary.exists():
        raise SystemExit(f"{what}: {binary} is missing; build it first")
    newest, which = _newest(root / s for s in sources)
    if which is not None and newest > binary.stat().st_mtime:
        raise SystemExit(
            f"{what}: {binary} is older than {which.relative_to(root)}; rebuild it "
            f"(or STICK_ALLOW_STALE=1 to run anyway)")


def require_fresh_firmware(firmware_dir: Path, root: Path = ROOT) -> None:
    require_fresh(Path(firmware_dir) / "stickwalker.elf", FIRMWARE_SOURCES, "firmware", root)
