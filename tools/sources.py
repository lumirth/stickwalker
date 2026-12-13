#!/usr/bin/env python3
"""Fetch or check the optional hardware references, independently of the build."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / ".sources"


def inventory():
    guide = (ROOT / "SOURCES.md").read_text()
    urls = {}
    for name, url in re.findall(r"^\[([^\]]+)\]: (https?://\S+)$", guide, re.M):
        if not re.fullmatch(r"[a-z0-9-]+/[a-z0-9][a-z0-9_.-]+", name) or name in urls:
            sys.exit(f"Use a unique group/filename in SOURCES.md for {name!r}.")
        urls[name] = url
    cited = set(re.findall(r"\]\[([^\]]+)\]", guide))
    if cited != urls.keys():
        sys.exit("Link each archived source in SOURCES.md using its filename. "
                 f"Check {sorted(cited ^ urls.keys())}.")
    hashes = {}
    for line in (ROOT / "docs/hardware/SHA256SUMS").read_text().splitlines():
        digest, _, name = line.partition("  ")
        if name in hashes or not re.fullmatch("[0-9a-f]{64}", digest):
            sys.exit(f"Use one SHA-256 per file in docs/hardware/SHA256SUMS: {line!r}")
        hashes[name] = digest
    if not hashes or hashes.keys() != urls.keys():
        sys.exit("Match the reference links in SOURCES.md to docs/hardware/SHA256SUMS. "
                 f"Check {sorted(urls.keys() ^ hashes.keys())}.")
    return [(ARCHIVE / name, urls[name], digest) for name, digest in hashes.items()]


def check_file(path, url, digest, fetch):
    def verify(file):
        actual = hashlib.sha256(file.read_bytes()).hexdigest()
        if actual != digest:
            raise ValueError(f"got {actual}, expected {digest}. Check the document revision "
                             f"at {url} and restore the pinned copy before retrying.")

    try:
        if path.exists():
            verify(path)
        elif fetch:
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=path.parent) as temp:
                tmp = Path(temp) / path.name
                subprocess.run(["curl", "--disable", "--fail", "--silent", "--show-error", "--location",
                                "--proto", "=http,https", "--retry", "2", "--max-time", "90",
                                "--output", tmp, url], check=True)
                verify(tmp)
                path.hardlink_to(tmp)
        else:
            raise ValueError("missing. Run python3 tools/sources.py fetch.")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        return f"{path}: {error}"
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("check", "fetch"))
    parser.add_argument("references", nargs="*", metavar="group/filename",
                        help="limit to these entries in SOURCES.md (default: all)")
    args = parser.parse_args()
    files = inventory()
    if args.references:
        selected = set(args.references)
        available = {row[0].relative_to(ARCHIVE).as_posix(): row for row in files}
        if missing := selected - available.keys():
            parser.error(f"Choose references listed in SOURCES.md. Unknown: {sorted(missing)}")
        files = [available[name] for name in sorted(selected)]
    with ThreadPoolExecutor(max_workers=4) as pool:
        errors = list(filter(None, pool.map(lambda row: check_file(*row, args.action == "fetch"), files)))
    for error in errors:
        print(error, file=sys.stderr)
    print(f"Verified {len(files) - len(errors)}/{len(files)} references in {ARCHIVE}")
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
