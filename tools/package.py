#!/usr/bin/env python3
"""Build firmware or desktop packages locally; CI calls these same commands."""

import argparse
import base64
import binascii
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import tomllib
import zipfile

root = Path(__file__).resolve().parents[1]


APP_ID = (root / "crates/sw-desktop/app-id").read_text().strip()
APPCAST_NAME = "appcast-{arch}.xml"
RELEASE_URL = "https://github.com/lumirth/stickwalker/releases/download"
DESKTOP_ENTRY = f"{APP_ID}.desktop"
FIRMWARE_IMAGES = {
    "bootloader.bin": "bootloader",
    "partition-table.bin": "partitions",
    "stickwalker.bin": "application",
}

def required(name):
    value = os.environ.get(name, "").strip()
    if not value:
        raise SystemExit(f"Set {name} before packaging a release.")
    return value


def update_key():
    key = required("STICKWALKER_UPDATE_KEY")
    try:
        if len(base64.b64decode(key, validate=True)) == 32:
            return key
    except (ValueError, binascii.Error):
        pass
    raise SystemExit("STICKWALKER_UPDATE_KEY must be a base64 Ed25519 public key.")


def signing_identity():
    identity = required("STICKWALKER_SIGN_IDENTITY")
    if not identity.startswith("Developer ID Application: "):
        raise SystemExit("Distribution requires a Developer ID Application identity.")
    return identity


def desktop_version():
    return tomllib.loads((root / "crates/sw-desktop/Cargo.toml").read_text())["package"]["version"]


def check_desktop_release(tag):
    if tag != "desktop-v" + desktop_version():
        raise SystemExit("The desktop release tag does not match the package version.")
    update_key()
    if sys.platform == "darwin":
        signing_identity()


def partitions():
    with (root / "partitions.csv").open() as f:
        rows = csv.reader(line for line in f if line.strip() and not line.lstrip().startswith("#"))
        return {row[0].strip(): dict(offset=int(row[3], 0), size=int(row[4], 0)) for row in rows}


def submit_notarization(path):
    args = ["xcrun", "notarytool", "submit", str(path),
            "--keychain-profile", required("STICKWALKER_NOTARY_PROFILE")]
    if keychain := os.environ.get("STICKWALKER_NOTARY_KEYCHAIN"):
        args.extend(["--keychain", keychain])
    subprocess.run([*args, "--wait"], check=True)


SWFW_ZIP_DATE = (1980, 1, 1, 0, 0, 0)
SWFW_ZIP_ATTR = 0o100644 << 16
FLASH_LIMIT = 8 << 20
MANIFEST_LIMIT = 64 * 1024


def firmware_artwork(build: Path) -> str:
    built = build / "esp-idf/pokewalker/artwork/rom_assets.h"
    placeholder = root / "pokewalker/port/include/rom_assets.h"
    if built.is_file() and placeholder.is_file() and built.read_bytes() != placeholder.read_bytes():
        return "rom"
    return "placeholder"


def write_swfw(path: Path, files: dict[str, bytes]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", dir=path.parent, prefix=f".{path.name}.", delete=False
        ) as stream:
            temporary = Path(stream.name)
            with zipfile.ZipFile(stream, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
                for name in sorted(files):
                    info = zipfile.ZipInfo(filename=name, date_time=SWFW_ZIP_DATE)
                    info.compress_type = zipfile.ZIP_DEFLATED
                    info.create_system = 3
                    info.external_attr = SWFW_ZIP_ATTR
                    zf.writestr(info, files[name], compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
            stream.flush()
            os.fsync(stream.fileno())
        os.chmod(temporary, 0o644)
        os.replace(temporary, path)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()


def firmware(keep_loose: bool = False):
    build = root / "build/firmware"
    out = root / "dist/firmware"
    if out.exists():
        for entry in out.iterdir():
            if entry.is_dir():
                shutil.rmtree(entry)
            else:
                entry.unlink()
    out.mkdir(parents=True, exist_ok=True)
    images = []
    payload_files: dict[str, bytes] = {}
    layout = partitions()
    flash = json.loads((build / "flasher_args.json").read_bytes())
    for kind, key in [("bootloader", "bootloader"), ("partitions", "partition-table"), ("application", "app")]:
        source = flash[key]["file"]
        offset = int(flash[key]["offset"], 0)
        name = Path(source).name
        content = (build / source).read_bytes()
        payload_files[name] = content
        images.append(
            dict(
                kind=kind,
                offset=offset,
                file=name,
                sha256=hashlib.sha256(content).hexdigest(),
            )
        )
    version = json.loads((build / "project_description.json").read_bytes())["project_version"]
    manifest_bytes = (
        json.dumps(
            dict(
                schema=1,
                product="StickS3",
                version=version,
                storage="SWK6",
                artwork=firmware_artwork(build),
                state=layout["walker2"],
                settings=layout["nvs"],
                images=images,
            ),
            indent=2,
        )
        + "\n"
    ).encode("utf-8")
    payload_files["firmware.json"] = manifest_bytes
    bundle = out / f"stickwalker-{version}.swfw"
    write_swfw(bundle, payload_files)
    if keep_loose:
        for name, data in payload_files.items():
            (out / name).write_bytes(data)
    check_firmware(bundle)
    if keep_loose:
        check_firmware(out)
    print(bundle)


def _read_swfw_entries(bundle: Path) -> dict[str, bytes]:
    expected_names = {"firmware.json", *FIRMWARE_IMAGES}
    entries: dict[str, bytes] = {}
    try:
        with zipfile.ZipFile(bundle, "r") as zf:
            infos = zf.infolist()
            if len(infos) != len(expected_names):
                raise SystemExit(f"Invalid .swfw entry count in {bundle.name}.")
            for info in infos:
                name = info.filename
                if name in entries or name not in expected_names:
                    raise SystemExit(f"Unexpected or duplicate .swfw entry: {name}")
                mode = (info.external_attr >> 16) & 0o170000
                if mode == 0o120000 or info.is_dir():
                    raise SystemExit(f"Disallowed .swfw entry type: {name}")
                if info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                    raise SystemExit(f"Unsupported compression method for {name}")
                limit = MANIFEST_LIMIT if name == "firmware.json" else FLASH_LIMIT
                if info.file_size > limit:
                    raise SystemExit(f"{name} exceeds size limit in {bundle.name}.")
                data = zf.read(info)
                if len(data) != info.file_size or len(data) > limit:
                    raise SystemExit(f"Size mismatch for {name} in {bundle.name}.")
                entries[name] = data
    except zipfile.BadZipFile as error:
        raise SystemExit(f"Invalid .swfw archive {bundle}: {error}")
    if set(entries) != expected_names:
        raise SystemExit(f"Incomplete .swfw archive: {bundle.name}")
    return entries


def _validate_firmware_payload(files: dict[str, bytes], release: bool = False) -> dict:
    manifest = json.loads(files["firmware.json"])
    if (manifest.get("schema"), manifest.get("product"), manifest.get("storage")) != (1, "StickS3", "SWK6"):
        raise SystemExit("Invalid Stickwalker firmware manifest.")
    artwork = manifest.get("artwork")
    if artwork is not None and artwork not in ("placeholder", "rom"):
        raise SystemExit(f"Invalid artwork value in firmware manifest: {artwork}")
    expected = (root / "VERSION").read_text().strip()
    if manifest["version"] != expected and (release or not manifest["version"].startswith(expected + "-dev")):
        raise SystemExit(f"Firmware version {manifest['version']} does not match {expected}.")
    images = manifest["images"]
    if (len(images) != len(FIRMWARE_IMAGES)
            or {image["file"]: image["kind"] for image in images} != FIRMWARE_IMAGES):
        raise SystemExit("The firmware package must include the bootloader, partition table, and application.")
    layout = partitions()
    regions = {"bootloader": (0, 0x8000), "partitions": (0x8000, 0x1000),
               "application": (layout["factory"]["offset"], layout["factory"]["size"])}
    for image in images:
        name = image["file"]
        data = files.get(name)
        if not data:
            raise SystemExit(f"Missing or empty firmware image: {name}")
        kind = image["kind"]
        offset, capacity = regions[kind]
        if image["offset"] != offset or len(data) > capacity:
            raise SystemExit(f"{name} does not fit its flash region.")
        if hashlib.sha256(data).hexdigest() != image["sha256"].lower():
            raise SystemExit(f"Checksum mismatch for firmware image: {name}")
        if kind == "application":
            if len(data) < 208 or data[0] != 0xe9 or struct.unpack_from("<I", data, 32)[0] != 0xabcd5432:
                raise SystemExit("Invalid ESP application descriptor in stickwalker.bin.")
            if data[48:80].rstrip(b"\0") != manifest["version"].encode("ascii"):
                raise SystemExit("The version in stickwalker.bin does not match firmware.json.")

    table = files["partition-table.bin"]
    actual = {}
    for at in range(0, len(table) - 31, 32):
        magic, _, _, offset, size, label, _ = struct.unpack_from("<HBBII16sI", table, at)
        if magic != 0x50AA:
            break
        actual[label.rstrip(b"\0").decode("ascii")] = dict(offset=offset, size=size)
    if (actual != layout or manifest["state"] != layout["walker2"]
            or manifest["settings"] != layout["nvs"]):
        raise SystemExit("The firmware package and partition table disagree.")
    return manifest


def firmware_bundle(path: Path, release=False):
    """Read the exact bootloader, table and app that passed package validation."""
    files = _read_swfw_entries(path)
    return _validate_firmware_payload(files, release=release), files


def check_firmware(firmware_target=None, release=False):
    target = Path(firmware_target) if firmware_target is not None else (root / "dist/firmware")
    if target.is_file():
        if target.read_bytes()[:4] == b"PK\x03\x04":
            return firmware_bundle(target, release)[0]
        target = target.parent
    if not target.is_dir():
        raise SystemExit(f"Missing firmware package: {target}")
    bundles = sorted(target.glob("*.swfw"))
    manifest_file = target / "firmware.json"
    result = None
    if bundles:
        if len(bundles) != 1:
            raise SystemExit(f"Expected a single .swfw bundle in {target}, found {len(bundles)}.")
        result = firmware_bundle(bundles[0], release)[0]
    if manifest_file.is_file():
        files = {"firmware.json": manifest_file.read_bytes()}
        for name in FIRMWARE_IMAGES:
            path = target / name
            if not path.is_file() or path.stat().st_size == 0:
                raise SystemExit(f"Missing or empty firmware image: {name}")
            files[name] = path.read_bytes()
        result = _validate_firmware_payload(files, release=release)
    if result is None:
        raise SystemExit(f"Missing firmware bundle or manifest in {target}")
    return result


def desktop(a):
    target = Path(os.environ.get("CARGO_TARGET_DIR", root / "target"))
    if sys.platform == "darwin":
        import dmgbuild

    mode = "debug" if a.debug else "release"
    if not a.no_build:
        subprocess.run(
            [
                "cargo",
                "build",
                "--locked",
                "-p",
                "sw-desktop",
                *([] if a.debug else ["--release"]),
            ],
            cwd=root,
            check=True,
        )
    version = desktop_version()
    out = root / "dist/desktop"
    out.mkdir(parents=True, exist_ok=True)
    if sys.platform == "darwin":
        app = out / "Stickwalker.app"
        if app.exists():
            shutil.rmtree(app)
        (app / "Contents/MacOS").mkdir(parents=True)
        shutil.copy2(
            target / mode / "stickwalker", app / "Contents/MacOS/stickwalker"
        )
        (app / "Contents/Resources").mkdir()
        shutil.copy2(root / "crates/sw-desktop/assets/icon.icns", app / "Contents/Resources/icon.icns")
        info = dict(
            CFBundleIconFile="icon.icns",
            CFBundleName="Stickwalker",
            CFBundleDisplayName="Stickwalker",
            CFBundleIdentifier=APP_ID,
            CFBundleExecutable="stickwalker",
            CFBundlePackageType="APPL",
            CFBundleVersion=version,
            CFBundleShortVersionString=version,
            NSHighResolutionCapable=True,
            LSMinimumSystemVersion="12.0",
        )
        (app / "Contents/Info.plist").write_bytes(plistlib.dumps(info))
        if a.sign:
            identity = signing_identity()
            key = update_key()
            arch = os.uname().machine
            feed = os.environ.get(
                "STICKWALKER_APPCAST",
                f"{RELEASE_URL}/desktop-feed/{APPCAST_NAME.format(arch=arch)}",
            )
            subprocess.run(
                [
                    "gpui-updater-release",
                    "sparkle",
                    "embed",
                    "--app",
                    str(app),
                    "--feed-url",
                    feed,
                    "--public-key",
                    key,
                    "--automatic-checks",
                    "false",
                ],
                check=True,
            )
            embedded = plistlib.loads((app / "Contents/Info.plist").read_bytes())
            if embedded.get("SUFeedURL") != feed or embedded.get("SUPublicEDKey") != key:
                raise SystemExit("Sparkle embedded a different update feed or signing key.")
            subprocess.run(
                [
                    "gpui-updater-release",
                    "sparkle",
                    "codesign",
                    "--app",
                    str(app),
                    "--identity",
                    identity,
                ],
                check=True,
            )
            subprocess.run(
                [
                    "codesign",
                    "--force",
                    "--options",
                    "runtime",
                    "--timestamp",
                    "--sign",
                    identity,
                    str(app),
                ],
                check=True,
            )
            subprocess.run(
                ["codesign", "--verify", "--deep", "--strict", str(app)], check=True
            )
            archive = out / "notarize.zip"
            subprocess.run(
                ["ditto", "-c", "-k", "--keepParent", str(app), str(archive)],
                check=True,
            )
            submit_notarization(archive)
            subprocess.run(["xcrun", "stapler", "staple", str(app)], check=True)
            subprocess.run(
                ["spctl", "--assess", "--type", "execute", "--verbose", str(app)],
                check=True,
            )
            archive.unlink()
        else:
            subprocess.run(["codesign", "--force", "--sign", "-", str(app)], check=True)
        dmg = out / f"Stickwalker-{version}-macos-{os.uname().machine}.dmg"
        assets = root / "crates/sw-desktop/assets"
        dmgbuild.build_dmg(
            str(dmg), "Stickwalker",
            settings={
                "format": "UDZO",
                "files": [str(app)],
                "symlinks": {"Applications": "/Applications"},
                "icon": str(assets / "icon.icns"),
                "background": str(assets / "dmg/background.png"),
                "window_rect": ((200, 200), (640, 420)),
                "icon_locations": {app.name: (166, 220), "Applications": (474, 220)},
                "icon_size": 112,
                "text_size": 14,
            },
        )
        if a.sign:
            subprocess.run(
                ["codesign", "--timestamp", "--sign", identity, str(dmg)], check=True
            )
            submit_notarization(dmg)
            subprocess.run(["xcrun", "stapler", "staple", str(dmg)], check=True)
        print(dmg)
        print(app)
    elif sys.platform == "win32":
        dest = out / f"Stickwalker-{version}-windows-x86_64.exe"
        shutil.copy2(target / mode / "stickwalker.exe", dest)
        print(dest)
    else:
        archive = out / f"Stickwalker-{version}-linux-{os.uname().machine}.tar.gz"
        with tarfile.open(archive, "w:gz") as tar:
            tar.add(
                target / mode / "stickwalker",
                arcname="Stickwalker/stickwalker",
            )
            tar.add(root / "crates/sw-desktop/assets/icon.png", arcname="Stickwalker/icon.png")
            template = (root / "crates/sw-desktop/stickwalker.desktop").read_text()
            entry = template.replace("@APP_ID@", APP_ID).encode()
            info = tarfile.TarInfo(f"Stickwalker/{DESKTOP_ENTRY}")
            info.size = len(entry)
            tar.addfile(info, io.BytesIO(entry))
            tar.add(root / "crates/sw-desktop/install-launcher.py", arcname="Stickwalker/install-launcher.py")
            tar.add(
                root / "crates/sw-desktop/60-stickwalker.rules",
                arcname="Stickwalker/60-stickwalker.rules",
            )
        print(archive)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    fw = commands.add_parser("firmware", help="package the existing ESP-IDF build as .swfw")
    fw.add_argument("--keep-loose", action="store_true", help="also keep loose firmware.json and .bin files")
    check = commands.add_parser("check-firmware", help="verify the firmware version and image checksums")
    check.add_argument("path", nargs="?", type=Path, help="optional .swfw bundle or firmware directory")
    check.add_argument("--release", action="store_true", help="require the exact VERSION")
    release = commands.add_parser("check-desktop-release", help="verify inputs for a desktop release")
    release.add_argument("tag")
    app = commands.add_parser("desktop", help="build and package the native app")
    app.add_argument("--debug", action="store_true")
    app.add_argument("--no-build", action="store_true")
    app.add_argument(
        "--sign", action="store_true", help="require Developer ID and notarization"
    )
    args = parser.parse_args()
    if args.command == "firmware":
        firmware(keep_loose=args.keep_loose)
    elif args.command == "check-desktop-release":
        check_desktop_release(args.tag)
    elif args.command == "check-firmware":
        check_firmware(args.path, release=args.release)
    else:
        desktop(args)
