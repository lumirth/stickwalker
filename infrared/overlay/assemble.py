"""Build just the US HGSS link routines at their listed Thumb addresses."""

import re
import subprocess
import sys
from pathlib import Path

from elftools.elf.elffile import ELFFile

ROOT = Path(__file__).resolve().parents[2]
BASE = 0x021E5900
SERVICES = 0x021E7668
CLANG = ["clang", "-target", "armv5te-none-eabi", "-mthumb"]
LABEL = r"(?:ov112)?_(02[0-9A-F]{6})"


def sources():
    sys.path.insert(0, str(ROOT / "tools"))
    from sources import check_file, inventory

    files = {}
    for path, url, digest in inventory():
        if path.name in ("overlay-112.s", "mi-compress.c"):
            if error := check_file(path, url, digest, False):
                sys.exit(error)
            files[path.name] = path.read_text()
    return files["overlay-112.s"], files["mi-compress.c"]


def compressor(sdk):
    # Only MI_CompressLZImpl and its dictionary search. 5D8C gives these
    # aligned, independent 128-byte pages and selects the original format.
    c = """typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef int BOOL;
#define SDK_ALIGN2_ASSERT(x)
#define MI_COMPRESSION_LZ 0x10
""" + sdk[sdk.index("static u32 SearchLZ") : sdk.index("typedef struct")]
    return subprocess.run(
        [*CLANG, "-Oz", "-ffreestanding", "-x", "c", "-S", "-", "-o", "-"],
        input=c,
        text=True,
        check=True,
        stdout=subprocess.PIPE,
    ).stdout


def assemble(folder):
    overlay, sdk = sources()
    lines = [".syntax unified", ".thumb", ".text"]
    calls = {}
    # Stop at the next function after the last operation initializer.
    # LLVM uses an explicit S suffix on low-register Thumb arithmetic.
    for line in overlay.splitlines()[8:3846]:
        op = line.partition(";")[0].strip()
        if not op or op.startswith("thumb_func"):
            continue
        if "pc" not in op and "sp" not in op:
            op = re.sub(
                r"^(add|and|asr|bic|eor|lsl|lsr|mov|mul|mvn|orr|sbc|sub) ", r"\1s ", op
            )
        # Literal pointers to functions carry the Thumb bit.
        sym = re.search(r"\.word " + LABEL + "$", op)
        if sym:
            addr = int(sym[1], 16)
            op = op[: sym.start()] + ".word " + hex(addr | int(addr < SERVICES))
        branch = re.fullmatch(r"bl? (\w+)", op)
        if (
            branch
            and not re.fullmatch(LABEL, branch[1])
            and branch[1] != "MI_CompressLZImpl"
        ):
            calls.setdefault(branch[1], SERVICES + 2 * len(calls))
        lines.append(op)

    # Host calls end in BX LR. Run the compressor on the same CPU using
    # a local label so that clang resolves every branch during assembly.
    for name in calls:
        lines += [name + ":", "bx lr"]
    lines += [
        ".balign 4",
        "MI_CompressLZImpl:",
        compressor(sdk).replace("MI_CompressLZImpl", "lz"),
    ]
    obj = folder / "worker.o"
    subprocess.run(
        [*CLANG, "-x", "assembler", "-c", "-", "-o", obj],
        input="\n".join(lines) + "\n",
        text=True,
        check=True,
    )
    with obj.open("rb") as f:
        elf = ELFFile(f)
        assert not elf.get_section_by_name(".rel.text"), (
            "Resolve all worker branches locally"
        )
        for symbol in elf.get_section_by_name(".symtab").iter_symbols():
            if label := re.fullmatch(LABEL, symbol.name):
                expected = int(label[1], 16)
            elif symbol.name in calls:
                expected = calls[symbol.name]
            else:
                continue
            actual = symbol["st_value"] + BASE
            assert actual == expected, (
                f"Keep {symbol.name} at {expected:x}, assembled at {actual:x}"
            )
        return elf.get_section_by_name(".text").data(), {
            addr: name for name, addr in calls.items()
        }
