"""Compile the same verified H8 foreground for the optical lab and K150."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

LAB = Path(__file__).resolve().parent
ROOT = LAB.parent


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
    return [*flags, link, *(tree / f.with_suffix(".o").name for f in sources)]


def archive(folder):
    tree = (folder / "peer").resolve()
    if tree.exists():
        shutil.rmtree(tree)
    tree.mkdir()
    flags = ["-O3", "-fPIC"]
    args = native(tree, flags)
    sources = [
        "physics/program", "physics/pad", "physics/node", "physics/light", "physics/linear", "physics/specimen", "physics/voltage",
        "peers/peer", "peers/serial", "peers/hgss", "peers/walker", "peers/storage",
        "bench/console_data", "bench/outcome", "bench/session", "bench/observer", "bench/instrument", "bench/port", "bench/path",
        "instrument/bank", "instrument/placement", "reader/listen", "reader/clock_fit",
        "reader/stream", "reader/receive", "reader/headroom",
    ]
    includes = sorted(set(str((LAB / path).parent) for path in sources))
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=c11", *flags,
        *(a for a in args if not str(a).startswith("-Wl") and not str(a).endswith(".o")),
        *(f"-I{d}" for d in includes),
        "-c", *(LAB / f"{path}.c" for path in sources),
    ], check=True, cwd=tree)
    subprocess.run([os.environ.get("AR", "ar"), "rcs", folder / "liboptical.a",
                    *sorted(tree.glob("*.o"))], check=True, cwd=tree)


if __name__ == "__main__":
    archive(Path(sys.argv[1]).resolve())
