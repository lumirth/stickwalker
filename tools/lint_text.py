#!/usr/bin/env python3
"""Check the Connect plan and keep commit references out of code comments."""
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
CODE = {".c", ".h", ".S", ".rs", ".py", ".sh"}


def comments(path: Path, text: str) -> list[tuple[int, str]]:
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


def problems(path: Path, rel: str) -> list[str]:
    text = path.read_text(errors="replace")
    found = []
    if rel == "TASKS.md":
        for match in re.finditer(r"\brestor(?:e|ing)\s+Connect\b", text, re.I):
            line = text.count("\n", 0, match.start()) + 1
            found.append(f"{rel}:{line}: Describe the Connect experience players should have, "
                         "such as easy aiming or safe recovery after interruption.")
        return found
    for line, chunk in comments(path, text):
        for m in re.finditer(r"\b(?=[0-9a-f]*[a-f])(?=[0-9a-f]*[0-9])[0-9a-f]{7,12}\b", chunk):
            if is_commit(m[0]):
                found.append(f"{rel}:{line}: commit {m[0]}. Explain the reason in the comment "
                             "and put commit references in Git.")
    return found


def main(argv: list[str]) -> int:
    if argv:
        paths = [Path(a).resolve() for a in argv]
    else:
        files = subprocess.check_output(["git", "ls-files", "-z"], cwd=ROOT, text=True)
        paths = [ROOT / p for p in files.split("\0") if p and not p.startswith("pokewalker/upstream/")]
    found = []
    for path in paths:
        if path.suffix in CODE or path == ROOT / "TASKS.md":
            found.extend(problems(path, str(path.relative_to(ROOT))))
    for message in found:
        print(message)
    return int(bool(found))


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
