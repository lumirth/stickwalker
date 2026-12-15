"""Compile the same verified H8 foreground for the optical lab and K150."""

import os
import shutil
import subprocess
import sys
from pathlib import Path

LAB = Path(__file__).resolve().parent
ROOT = LAB.parent

# Everything needed to place an original peer in front of either simulator.
WORLD = ("physics", "peers", "bench")


def sources(groups):
    return [src for group in groups for src in sorted((LAB / group).glob("*.c"))]


def includes(groups):
    return [f"-I{LAB / group}" for group in groups]


def native(tree, options):
    """Only the original foreground needs the verified pw tree and host ABI."""
    sys.path.insert(0, str(ROOT / "pokewalker"))
    import port

    files = port.apply(port.verify(), port.files(port.PATCHES))
    ir = Path("src/support/ir.c")
    patch = LAB / "peers/ir.c.patch"
    files.update(
        port.apply(
            {ir: (port.UPSTREAM / ir).read_bytes()},
            {Path(str(ir) + ".patch"): patch.read_bytes()},
        )
    )
    port.prepare(tree, files)
    flags = [
        "-fno-strict-aliasing",
        "-fwrapv",
        "-Wno-pointer-to-int-cast",
        "-Wno-int-to-pointer-cast",
        "-Wno-unknown-pragmas",
        "-ffunction-sections",
        "-fdata-sections",
        "-I",
        ROOT / "pokewalker/include",
        "-I",
        ROOT / "pokewalker/port/include",
        "-I",
        tree / "include",
        "-I",
        ROOT / "pokewalker/port",
        "-I",
        tree,
    ]
    sources = [
        ROOT / "pokewalker/port/drivers/pw_eeprom_m95512_io.c",
        ROOT / "pokewalker/port/drivers/boot.c",
        tree / "src/startup/h8_resetprg.c",
        tree / "src/globals.c",
        tree / "src/application/pw_friend.c",
        tree / "src/application/pw_storage.c",
        tree / "src/application/pw_diary.c",
        tree / "src/support/lib_common.c",
        tree / "src/support/lib_clear.c",
    ]
    # Only game translation units use the H8 layout. In particular, passing
    # a double array from a packed host struct violates its alignment.
    subprocess.run(
        [
            os.environ.get("CC", "cc"),
            "-std=c11",
            *options,
            *flags,
            "-fpack-struct=2",
            "-c",
            *sources,
        ],
        cwd=tree,
        check=True,
    )
    link = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
    return flags, [link, *(tree / f.with_suffix(".o").name for f in sources)]


def archive(folder):
    tree = (folder / "peer").resolve()
    if tree.exists():
        shutil.rmtree(tree)
    tree.mkdir()
    flags = ["-O3", "-fPIC"]
    peer_flags, _ = native(tree, flags)
    subprocess.run(
        [
            os.environ.get("CC", "cc"),
            "-std=c11",
            *flags,
            *peer_flags,
            *includes(WORLD),
            "-c",
            *sources(WORLD),
        ],
        check=True,
        cwd=tree,
    )
    lib = folder / "liboptical.a"
    lib.unlink(missing_ok=True)
    subprocess.run(
        [os.environ.get("AR", "ar"), "rcs", lib, *sorted(tree.glob("*.o"))],
        check=True,
        cwd=tree,
    )


if __name__ == "__main__":
    archive(Path(sys.argv[1]).resolve())
