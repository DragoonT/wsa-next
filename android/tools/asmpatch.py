# WSA-Next © 2026 Marek Wesołowski - wesmar
# Assembles the machine code patches in asm/ for the patch-*.py scripts.
#
# assemble() returns the ranges a source file marks with patch and end_patch (asm/patch.inc) as
# [(address, code)]. Clang does the work and no linker is needed: a source stands for the whole
# file it patches, so every branch is resolved in the object. Every script checks the SHA-256 of
# the file it writes, so a clang that encodes something differently is an error, not a new binary.
#
# The clang comes from $CLANG, else from $AOSP (its prebuilts), an Android NDK or the PATH.
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCES = Path(__file__).resolve().parent / "asm"


def find_clang():
    if os.environ.get("CLANG"):
        return os.environ["CLANG"]
    places = []
    if os.environ.get("AOSP"):
        places.append((Path(os.environ["AOSP"]) / "prebuilts/clang/host/linux-x86", "clang-r*/bin/clang"))
    sdks = [os.environ.get(name) for name in ("ANDROID_HOME", "ANDROID_SDK_ROOT")]
    if os.environ.get("LOCALAPPDATA"):
        sdks.append(Path(os.environ["LOCALAPPDATA"]) / "Android/Sdk")
    places += [(Path(sdk) / "ndk", "*/toolchains/llvm/prebuilt/*/bin/clang*") for sdk in sdks if sdk]
    for root, pattern in places:
        found = [p for p in root.glob(pattern) if p.stem == "clang" and p.suffix in ("", ".exe")]
        if found:
            return str(max(found, key=lambda p: [int(n) for n in "".join(
                c if c.isdigit() else " " for c in str(p.relative_to(root))).split()]))
    found = shutil.which("clang")
    if not found:
        sys.exit("clang is required to assemble the patches: set CLANG or AOSP")
    return found


def sections(obj):
    """{name: content} of a little-endian ELF object, 32-bit or 64-bit."""
    if obj[:4] != b"\x7fELF" or obj[5] != 1:
        raise ValueError("clang did not write a little-endian ELF object")
    if obj[4] == 2:
        table, = struct.unpack_from("<Q", obj, 0x28)
        size, count, names = struct.unpack_from("<3H", obj, 0x3A)
        headers = [struct.unpack_from("<IIQQQQ", obj, table + i * size) for i in range(count)]
    else:
        table, = struct.unpack_from("<I", obj, 0x20)
        size, count, names = struct.unpack_from("<3H", obj, 0x2E)
        headers = [struct.unpack_from("<6I", obj, table + i * size) for i in range(count)]
    strings = headers[names][4]
    return {obj[strings + h[0]:obj.index(b"\0", strings + h[0])].decode(): obj[h[4]:h[4] + h[5]] for h in headers}


def assemble(source, target):
    """[(address, code)] of asm/<source>, for a clang target such as x86_64, i686 or aarch64."""
    path = SOURCES / source
    with tempfile.TemporaryDirectory() as folder:
        out = Path(folder) / "patch.o"
        run = subprocess.run([find_clang(), f"--target={target}-linux-android", "-c", "-I", str(SOURCES),
                              "-o", str(out), str(path)], capture_output=True, text=True)
        if run.returncode:
            raise ValueError(f"{path.name} does not assemble:\n{run.stderr}")
        found = sections(out.read_bytes())
    if any(name in found for name in (".rela.text", ".rel.text")):
        raise ValueError(f"{path.name}: a reference is not resolved (a symbol without an address?)")
    marks = struct.unpack(f"<{len(found['.patches']) // 8}Q", found[".patches"])
    ranges = list(zip(marks[::2], marks[1::2]))
    if len(marks) % 2 or any(start >= end for start, end in ranges) or \
            any(a[1] > b[0] for a, b in zip(ranges, ranges[1:])) or ranges[-1][1] != len(found[".text"]):
        raise ValueError(f"{path.name}: patch and end_patch do not match")
    return [(start, found[".text"][start:end]) for start, end in ranges]
