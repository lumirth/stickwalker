#!/usr/bin/env python3
"""Reject results in comments and docs: draw numbers, noise streams, joint seeds,
and, in code comments, commit hashes.

A result (what one draw did, what a commit measured) is true of the code it was
measured on. Written beside the code it becomes a rule that outlives its evidence,
so it belongs in the commit message. Comments and docs say why: the cause.

    python3 tools/lint_text.py            # every tracked comment and doc
    python3 tools/lint_text.py FILE...    # just these
"""
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
# upstream is vendored; heldout.txt is the draw list itself.
EXEMPT = ("pokewalker/upstream/", "e2e/heldout.txt")
CODE = {".c", ".h", ".S", ".rs", ".py", ".sh"}


def seeds() -> set[str]:
    return {s.lower() for s in re.findall(r"0x[0-9a-fA-F]{8}", (ROOT / "e2e/heldout.txt").read_text())}


def comments(path: Path, text: str) -> list[tuple[int, str]]:
    """(line, text) of each comment, or of every line of a doc."""
    if path.suffix == ".md":
        return list(enumerate(text.splitlines(), 1))
    out = []
    if path.suffix in (".py", ".sh"):
        for i, line in enumerate(text.splitlines(), 1):
            m = re.search(r"(?:^|\s)#(?![!\[])(.*)", line)
            if m and not re.match(r"\s*(include|define|if|else|endif|pragma)\b", m[1]):
                out.append((i, m[1]))
        for m in re.finditer(r'"""(.*?)"""', text, re.S):
            out.append((text.count("\n", 0, m.start()) + 1, m[1]))
        return out
    for m in re.finditer(r"/\*.*?\*/|//[^\n]*", text, re.S):
        out.append((text.count("\n", 0, m.start()) + 1, m[0]))
    return out


def is_commit(word: str) -> bool:
    return subprocess.run(["git", "cat-file", "-e", word + "^{commit}"], cwd=ROOT,
                          capture_output=True).returncode == 0


def problems(path: Path, rel: str, known_seeds: set[str]) -> list[str]:
    text = path.read_text(errors="replace")
    found = []
    for line, chunk in comments(path, text):
        for m in re.finditer(r"(?<![\w&/])#\d{2,5}\b", chunk):
            found.append(f"{rel}:{line}: draw {m[0]}")
        for m in re.finditer(r"\bstream \d+\b", chunk, re.I):
            found.append(f"{rel}:{line}: noise {m[0]}")
        for m in re.finditer(r"0x[0-9a-fA-F]{8}", chunk):
            if m[0].lower() in known_seeds:
                found.append(f"{rel}:{line}: joint seed {m[0]}")
        if path.suffix in CODE:
            for m in re.finditer(r"\b(?=[0-9a-f]*[a-f])(?=[0-9a-f]*[0-9])[0-9a-f]{7,12}\b", chunk):
                if is_commit(m[0]):
                    found.append(f"{rel}:{line}: commit {m[0]}")
    return found


def main(argv: list[str]) -> int:
    if argv:
        paths = [Path(a).resolve() for a in argv]
    else:
        listed = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True, check=True).stdout
        paths = [ROOT / p for p in listed.split() if not p.startswith(EXEMPT)
                 and Path(p).suffix in CODE | {".md"}]
    known_seeds = seeds()
    found = []
    for path in paths:
        try:
            rel = str(path.relative_to(ROOT))
        except ValueError:
            rel = str(path)
        found += problems(path, rel, known_seeds)
    for f in found:
        print(f)
    if found:
        print(f"\n{len(found)} result(s) in comments or docs. A draw, stream, seed or commit is the evidence "
              "for one change: put it in that commit's message, and leave here only the cause it showed.",
              file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
