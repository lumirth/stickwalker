"""Refuse to run on binaries older than their sources.

build/, e2e/target and build/esp32sim hold whatever was built last, from any
tree. A run on a stale binary reports on code that is not the code under test,
so the harnesses check before they start. What builds each binary is listed
once, in e2e/sources.txt, which ir_verify reads too. STICK_ALLOW_STALE=1 runs
anyway.
"""

import os
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LIST = Path(__file__).resolve().parent / "sources.txt"


def sources(group: str) -> tuple[list[str], set[str]]:
    """The paths in group, and the suffixes that count, from e2e/sources.txt."""
    groups: dict[str, list[str]] = {}
    current = None
    for line in LIST.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            current = groups.setdefault(line[1:-1], [])
        elif current is not None:
            current.extend(line.split())
    if group not in groups:
        raise SystemExit(f"e2e/sources.txt has no [{group}] group")
    return groups[group], set(groups["suffixes"])


def _newest(paths, suffixes) -> tuple[float, Path | None]:
    newest, which = 0.0, None
    for path in paths:
        path = Path(path)
        if not path.exists():
            continue
        files = [path] if path.is_file() else (p for p in path.rglob("*") if p.is_file())
        for f in files:
            if f.suffix not in suffixes:
                continue
            m = f.stat().st_mtime
            if m > newest:
                newest, which = m, f
    return newest, which


def require_fresh(binary: Path, group: str, what: str, root: Path = ROOT) -> None:
    """Exit if binary is missing or older than the newest source of group (relative to root)."""
    if os.environ.get("STICK_ALLOW_STALE") == "1":
        return
    binary = Path(binary)
    if not binary.exists():
        raise SystemExit(f"{what}: {binary} is missing; build it first")
    paths, suffixes = sources(group)
    newest, which = _newest((root / s for s in paths), suffixes)
    if which is not None and newest > binary.stat().st_mtime:
        raise SystemExit(
            f"{what}: {binary} is older than {which.relative_to(root)}; rebuild it "
            f"(or STICK_ALLOW_STALE=1 to run anyway)")


def unlisted_firmware_inputs(firmware_dir: Path, root: Path = ROOT) -> list[str]:
    """Repo files and include folders the firmware build compiled that no
    [firmware] path covers, from the build's own compile_commands.json."""
    import json
    import shlex
    commands = Path(firmware_dir) / "compile_commands.json"
    if not commands.exists():
        return []
    root = root.resolve()
    used = set()
    for entry in json.loads(commands.read_text()):
        args = shlex.split(entry["command"])
        used.add(entry["file"])
        used.update(a[2:] for a in args if a.startswith("-I") and len(a) > 2)
    listed = [(root / p).resolve() for p in sources("firmware")[0]]
    unlisted = set()
    for path in used:
        path = Path(path).resolve()
        if not path.is_relative_to(root) or path.is_relative_to(root / "build") \
                or path.is_relative_to(root / ".deps"):
            continue
        if not any(path == p or path.is_relative_to(p) for p in listed):
            unlisted.add(str(path.relative_to(root)))
    return sorted(unlisted)


def require_fresh_firmware(firmware_dir: Path, root: Path = ROOT) -> None:
    unlisted = unlisted_firmware_inputs(firmware_dir, root)
    if unlisted:
        raise SystemExit(
            f"firmware: the build compiles {', '.join(unlisted[:3])} but no [firmware] path in "
            f"e2e/sources.txt covers it; add it there, or edits to it never make the firmware stale")
    require_fresh(Path(firmware_dir) / "stickwalker.elf", "firmware", "firmware", root)
