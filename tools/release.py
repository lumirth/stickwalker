#!/usr/bin/env python3
"""Publish a reviewed draft, or import Apple credentials on an ephemeral CI runner."""

import argparse
import base64
from datetime import date
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import tempfile

from package import (
    APPCAST_NAME,
    APP_ID,
    FIRMWARE_IMAGES,
    RELEASE_URL,
    check_firmware,
    desktop_version,
    root,
    update_key,
    write_swfw,
)

CATALOG_NAME = "versions.json"
_SEMVER_RE = re.compile(
    r"^(?P<major>0|[1-9]\d*)\.(?P<minor>0|[1-9]\d*)\.(?P<patch>0|[1-9]\d*)"
    r"(?:-(?P<pre>[0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$"
)


def parse_semver_key(version: str):
    match = _SEMVER_RE.match(version)
    if not match:
        raise ValueError(f"Invalid semantic version: {version}")
    major, minor, patch = int(match["major"]), int(match["minor"]), int(match["patch"])
    pre = match["pre"]
    if pre is None:
        return (major, minor, patch, 1, ())
    parts = tuple((0, int(p)) if p.isdigit() else (1, p) for p in pre.split("."))
    return (major, minor, patch, 0, parts)


def load_catalog(path: Path | None) -> dict:
    if path is None or not path.is_file():
        return {"schema": 1, "latest": "", "versions": []}
    catalog = json.loads(path.read_text(encoding="utf-8"))
    if catalog.get("schema") != 1 or not isinstance(catalog.get("versions"), list):
        raise SystemExit(f"Invalid {CATALOG_NAME} format.")
    return catalog


def upsert_catalog_entry(
    catalog: dict,
    *,
    version: str,
    storage: str,
    file_name: str,
    sha256: str,
    released: str,
    notes: str | None = None,
    set_latest: bool = True,
) -> dict:
    parse_semver_key(version)
    if len(sha256) != 64 or any(c not in "0123456789abcdefABCDEF" for c in sha256):
        raise ValueError(f"Invalid sha256 digest: {sha256}")
    entry = {
        "version": version,
        "storage": storage,
        "file": file_name,
        "sha256": sha256.lower(),
        "released": released,
        "yanked": False,
    }
    if notes:
        entry["notes"] = notes
    versions = [e for e in catalog.get("versions", []) if e.get("version") != version]
    versions.append(entry)
    versions.sort(key=lambda e: parse_semver_key(e["version"]), reverse=True)
    latest = version if (set_latest or not catalog.get("latest")) else catalog["latest"]
    if not any(e["version"] == latest and not e.get("yanked", False) for e in versions):
        raise SystemExit(f"Catalog latest version {latest!r} is missing or yanked.")
    return {"schema": 1, "latest": latest, "versions": versions}


def set_catalog_latest(catalog: dict, version: str) -> dict:
    parse_semver_key(version)
    versions = list(catalog.get("versions", []))
    match = next((e for e in versions if e.get("version") == version), None)
    if match is None:
        raise SystemExit(f"Version {version} is not in {CATALOG_NAME}.")
    if match.get("yanked", False):
        raise SystemExit(f"Cannot set yanked version {version} as latest.")
    versions.sort(key=lambda e: parse_semver_key(e["version"]), reverse=True)
    return {"schema": 1, "latest": version, "versions": versions}


def yank_catalog_version(catalog: dict, version: str) -> dict:
    parse_semver_key(version)
    if catalog.get("latest") == version:
        raise SystemExit(
            f"Cannot yank current latest version {version}. Run set-latest for another version first."
        )
    updated = []
    found = False
    for entry in catalog.get("versions", []):
        copy = dict(entry)
        if copy.get("version") == version:
            copy["yanked"] = True
            found = True
        updated.append(copy)
    if not found:
        raise SystemExit(f"Version {version} is not in {CATALOG_NAME}.")
    updated.sort(key=lambda e: parse_semver_key(e["version"]), reverse=True)
    return {"schema": 1, "latest": catalog["latest"], "versions": updated}


def format_catalog(catalog: dict) -> str:
    return json.dumps(catalog, indent=2) + "\n"


def run(*args):
    subprocess.run(args, cwd=root, check=True)


def desktop_assets(version):
    return [
        f"Stickwalker-{version}-{platform}"
        for platform in ("macos-arm64.dmg", "windows-x86_64.exe", "linux-x86_64.tar.gz")
    ]


def make_feeds(artifacts, out):
    version = desktop_version()
    for name in desktop_assets(version):
        path = artifacts / name
        if not path.is_file() or path.stat().st_size == 0:
            raise SystemExit(f"Missing desktop installer: {name}")
    # The release library verifies each generated signature with this public key.
    signing_env = {**os.environ, "SPARKLE_PUBLIC_KEY": update_key()}
    if not os.environ.get("SPARKLE_PRIVATE_KEY"):
        raise SystemExit("Set SPARKLE_PRIVATE_KEY from the release signing key.")
    out.mkdir(parents=True, exist_ok=True)
    layout = [
        "--base-url",
        RELEASE_URL,
        "--appcast-name", APPCAST_NAME,
        "--release-dir",
        "desktop-v{version}",
        "--channel-dir",
        "desktop-feed",
        "--tag",
        "v" + version,
        "--dist",
        str(artifacts),
    ]
    subprocess.run(
        [
            "gpui-updater-release",
            "manifest",
            *layout,
            "--out",
            str(out / "latest.json"),
            "--app-id",
            APP_ID,
            "--signatures",
            "ignore",
            "--require", "macos",
            "--require", "windows",
            "--require", "linux",
            "--ed25519-key-env",
            "SPARKLE_PRIVATE_KEY",
        ],
        env=signing_env,
        check=True,
    )
    subprocess.run(
        [
            "gpui-updater-release",
            "appcast",
            *layout,
            "--out-dir",
            str(out),
            "--title",
            "Stickwalker",
            "--minimum-system-version",
            "12.0",
            "--no-deltas",
        ],
        env=signing_env,
        check=True,
    )
    for archive in artifacts.glob("Stickwalker-*-macos-*.dmg"):
        arch = archive.stem.rsplit("-", 1)[1]
        feed = out / APPCAST_NAME.format(arch=arch)
        if not feed.is_file() or archive.name not in feed.read_text():
            raise SystemExit(f"Missing Sparkle feed for {archive.name}.")
    print(out)


def credentials():
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        certificate = folder / "developer-id.p12"
        certificate.write_bytes(base64.b64decode(os.environ["APPLE_CERTIFICATE_P12"]))
        key = folder / "AuthKey.p8"
        key.write_text(os.environ["APPLE_API_KEY"])
        keychain = str(Path(os.environ["RUNNER_TEMP"]) / "stickwalker.keychain-db")
        password = secrets.token_urlsafe(32)
        run("security", "create-keychain", "-p", password, keychain)
        run("security", "set-keychain-settings", "-lut", "21600", keychain)
        run("security", "unlock-keychain", "-p", password, keychain)
        run(
            "security",
            "import",
            str(certificate),
            "-P",
            os.environ["APPLE_CERTIFICATE_PASSWORD"],
            "-k",
            keychain,
            "-T",
            "/usr/bin/codesign",
        )
        run(
            "security",
            "set-key-partition-list",
            "-S",
            "apple-tool:,apple:,codesign:",
            "-s",
            "-k",
            password,
            keychain,
        )
        run("security", "list-keychains", "-d", "user", "-s", keychain)
        run("security", "default-keychain", "-d", "user", "-s", keychain)
        run(
            "xcrun",
            "notarytool",
            "store-credentials",
            "stickwalker-release",
            "--keychain", keychain,
            "--key",
            str(key),
            "--key-id",
            os.environ["APPLE_API_KEY_ID"],
            "--issuer",
            os.environ["APPLE_API_ISSUER_ID"],
        )
        with Path(os.environ["GITHUB_ENV"]).open("a") as env:
            env.write(f"STICKWALKER_NOTARY_KEYCHAIN={keychain}\n")


def publish(tag):
    with tempfile.TemporaryDirectory(prefix="stickwalker-release-") as temp:
        folder = Path(temp)
        if tag.startswith("desktop-v"):
            version = desktop_version()
            if tag != "desktop-v" + version:
                raise SystemExit("Check out the desktop release tag before publishing.")
            assets, feeds = folder / "assets", folder / "feeds"
            patterns = [arg for name in desktop_assets(version) for arg in ("--pattern", name)]
            run("gh", "release", "download", tag, "--dir", str(assets), *patterns)
            make_feeds(assets, feeds)
            run("gh", "release", "upload", tag, *map(str, feeds.iterdir()), "--clobber")
            # The feed must point to public installers before we advertise it.
            draft = subprocess.check_output(
                ["gh", "release", "view", tag, "--json", "isDraft", "--jq", ".isDraft"],
                cwd=root, text=True,
            ).strip()
            if draft == "true":
                run("gh", "release", "edit", tag, "--draft=false", "--latest=false")
            exists = (
                subprocess.run(
                    ["gh", "release", "view", "desktop-feed"],
                    cwd=root,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                ).returncode
                == 0
            )
            if exists:
                run(
                    "gh",
                    "release",
                    "upload",
                    "desktop-feed",
                    *map(str, feeds.iterdir()),
                    "--clobber",
                )
            else:
                run(
                    "gh",
                    "release",
                    "create",
                    "desktop-feed",
                    *map(str, feeds.iterdir()),
                    "--prerelease",
                    "--latest=false",
                    "--title",
                    "Desktop update feeds",
                    "--notes",
                    "Stable desktop update metadata. Download the versioned desktop release to install.",
                )
            run("gh", "release", "edit", tag, "--latest")
        elif tag == "firmware-v" + (root / "VERSION").read_text().strip():
            version = (root / "VERSION").read_text().strip()
            assets = folder / "firmware"
            swfw_name = f"stickwalker-{version}.swfw"
            patterns = [arg for name in ("firmware.json", *FIRMWARE_IMAGES) for arg in ("--pattern", name)]
            run("gh", "release", "download", tag, "--dir", str(assets), *patterns)
            swfw_download = subprocess.run(
                ["gh", "release", "download", tag, "--dir", str(assets), "--pattern", swfw_name],
                cwd=root,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            swfw_path = assets / swfw_name
            if swfw_download.returncode != 0 or not swfw_path.is_file():
                payload_files = {
                    name: (assets / name).read_bytes()
                    for name in ("firmware.json", *FIRMWARE_IMAGES)
                }
                write_swfw(swfw_path, payload_files)
                run("gh", "release", "upload", tag, str(swfw_path), "--clobber")
            manifest = check_firmware(assets, release=True)
            swfw_sha256 = hashlib.sha256(swfw_path.read_bytes()).hexdigest()
            run("gh", "release", "edit", tag, "--draft=false", "--latest=false")
            exists = subprocess.run(
                ["gh", "release", "view", "firmware-feed"],
                cwd=root,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            ).returncode == 0
            catalog_path = folder / CATALOG_NAME
            if not exists:
                run(
                    "gh", "release", "create", "firmware-feed",
                    "--prerelease", "--latest=false",
                    "--title", "Firmware update feed",
                    "--notes", "Latest Stickwalker firmware manifest and version catalog.",
                )
            else:
                subprocess.run(
                    ["gh", "release", "download", "firmware-feed", "--dir", str(folder), "--pattern", CATALOG_NAME],
                    cwd=root,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
            catalog = upsert_catalog_entry(
                load_catalog(catalog_path),
                version=version,
                storage=manifest["storage"],
                file_name=swfw_name,
                sha256=swfw_sha256,
                released=date.today().isoformat(),
            )
            catalog_path.write_text(format_catalog(catalog), encoding="utf-8")
            # Payloads live in the immutable versioned release; advertise both legacy and catalog feeds.
            run(
                "gh", "release", "upload", "firmware-feed",
                str(assets / "firmware.json"),
                str(catalog_path),
                "--clobber",
            )
        else:
            raise SystemExit(
                "Use a firmware-v or desktop-v tag matching this checkout."
            )


def set_latest_firmware(version: str):
    parse_semver_key(version)
    with tempfile.TemporaryDirectory(prefix="stickwalker-feed-") as temp:
        folder = Path(temp)
        run("gh", "release", "download", "firmware-feed", "--dir", str(folder), "--pattern", CATALOG_NAME)
        catalog_path = folder / CATALOG_NAME
        catalog = set_catalog_latest(load_catalog(catalog_path), version)
        catalog_path.write_text(format_catalog(catalog), encoding="utf-8")
        legacy_dir = folder / "legacy"
        run(
            "gh", "release", "download", f"firmware-v{version}",
            "--dir", str(legacy_dir),
            "--pattern", "firmware.json",
        )
        run(
            "gh", "release", "upload", "firmware-feed",
            str(legacy_dir / "firmware.json"),
            str(catalog_path),
            "--clobber",
        )


def yank_firmware(version: str):
    parse_semver_key(version)
    with tempfile.TemporaryDirectory(prefix="stickwalker-feed-") as temp:
        folder = Path(temp)
        run("gh", "release", "download", "firmware-feed", "--dir", str(folder), "--pattern", CATALOG_NAME)
        catalog_path = folder / CATALOG_NAME
        catalog = yank_catalog_version(load_catalog(catalog_path), version)
        catalog_path.write_text(format_catalog(catalog), encoding="utf-8")
        run("gh", "release", "upload", "firmware-feed", str(catalog_path), "--clobber")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("credentials")
    publish_command = commands.add_parser("publish")
    publish_command.add_argument("tag")
    latest_command = commands.add_parser("set-latest", help="point firmware-feed at an existing firmware version")
    latest_command.add_argument("version")
    yank_command = commands.add_parser("yank", help="mark a non-latest firmware version yanked in versions.json")
    yank_command.add_argument("version")
    args = parser.parse_args()
    if args.command == "credentials":
        credentials()
    elif args.command == "publish":
        publish(args.tag)
    elif args.command == "set-latest":
        set_latest_firmware(args.version)
    else:
        yank_firmware(args.version)
