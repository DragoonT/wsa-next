#!/usr/bin/env python3
# WSA-Next (c) 2026 Marek Wesołowski - wesmar
#
# Microsoft's 32-bit WSA 2407 OMX decoder (#186, based on gua835's #187).
# This patch works on a single known ELF, without growing or relocating any segment.
# Addresses here are ELF virtual addresses: the executable LOAD begins at VA 0xe000
# and file offset 0xd000. INT3 padding is checked before we use it. The stock 64-bit
# library and the linear (non-native) YV12 copy are not edited.
#
# On the native output path, keep coded dimensions separate from the adaptive
# allocation limits. Reconfigure the OMX output port without reinitializing the
# host decoder: it has already consumed the first access unit of the new size.
# Let the original transport handle its own context reset when it requests one.
# For the copy into a planar GraphicBuffer, use the
# mapper's pitches and offsets instead of guessing that chroma rows are half the
# Y pitch (e.g. at 720 pixels the pitches can be 720 and 368, not 720 and 360).
#
# OMX_BUFFERHEADERTYPE keeps nSize = 0x48. The one private allocation grows to
# 0x60; the constructor zeroes the extra bytes. i386 private fields:
#   +0x48 Cb offset from Y, +0x4c Cr offset from Y, +0x50 chroma pitch
#   +0x54 complete planar layout (1 when accepted), +0x58 (height << 16) | Y pitch
# None of these fields alias or cross the public OMX header.
#
# internalSetParameter provides the ANativeWindowBuffer of a GraphicBuffer.
# ECX is that subobject (-8 gives the GraphicBuffer this), ESI the OMX header,
# EBX and EDI are saved around the query; later EBX is this and EDI is the result.
# Use the known incRef thunk to identify the libui implementation (system or
# VNDK 33), with both image inputs pinned by package-release.sh. Only the known
# lockYCbCr and unlock entry points are called; unknown ABI keeps the old layout.
# android_ycbcr on i386 is 0x38 bytes: three pointers, three size_t values,
# and eight reserved words. Space for the whole result and the unlock address
# is reserved separately. Both calls keep the stack 16-byte aligned.
#
# Usage: python3 -I patch-libstagefrighthw.py <libstagefrighthw.so>

import hashlib
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python3 -I leaves it out
import asmpatch  # noqa: E402


def expect(data, offset, expected, what):
    if data[offset:offset + len(expected)] != expected:
        raise ValueError(f"{what}: unexpected original bytes at file offset {offset:#x}")


def text_file_offset(data, va, size):
    """Map an ELF32 virtual range through its existing read/execute PT_LOAD."""
    expect(data, 0, b"\x7fELF\x01\x01\x01", "ELF32 little-endian")
    expect(data, 18, b"\x03\x00", "i386")
    phoff, = struct.unpack_from("<I", data, 28)
    stride, count = struct.unpack_from("<HH", data, 42)
    for i in range(count):
        kind, off, start, _, filesz, _, flags, _ = struct.unpack_from(
            "<8I", data, phoff + i * stride)
        if kind == 1 and flags == 5 and start <= va and va + size <= start + filesz:
            return off + va - start
    raise ValueError(f"{va:#x}: not within the executable file segment")


# The new code is in asm/libstagefrighthw-x86.S. Here: the original bytes at each address it goes to.
ORIGINAL_CODE = {
    0xED51: b"\xcc" * (0xF000 - 0xED51),  # padding, for the new code
    0x10FFF: bytes.fromhex("0f47c8"),  # the width of the output port: no adaptive limit
    0x11039: bytes.fromhex("0f47c8"),  # its height
    0x123B0: bytes.fromhex("5589e583e4fc8b450831c98078490074038b484c8b405439c10f47c189ec5dc3"),  # returns the coded width
    0x123E9: bytes.fromhex("0f47c1"),  # and the coded height
    0x1254D: bytes.fromhex("20c1"),  # the port may reconfigure in adaptive mode
    0x16E10: bytes.fromhex("6a48"),  # the header allocation, 0x48 -> 0x60
    0x16E4F: bytes.fromhex("0f11402c0f11401c"),  # its constructor
    0x192E4: bytes.fromhex("8b1085ff0f8499000000"),  # useAndroidNativeBuffer
    0x1B54A: bytes.fromhex("89442418745b"),  # the copy into a GraphicBuffer: Y rows
    0x1B5DD: bytes.fromhex("89c18b442418f7e10f8004010000"),  # where chroma begins
    0x1B62D: bytes.fromhex("01d301fa31ff895c24208954241c89442414"),  # the Cb and Cr addresses
    0x1B66E: bytes.fromhex("89c131dbc1e91f01c18b442420d1f9"),  # the chroma pitch
}


def assemble(original):
    patched = bytearray(original)
    new = dict(asmpatch.assemble("libstagefrighthw-x86.S", "i686"))
    if new.keys() != ORIGINAL_CODE.keys():
        raise ValueError("the source does not patch the addresses listed here")
    for va, code in new.items():
        if len(code) != len(ORIGINAL_CODE[va]):
            raise ValueError(f"{va:#x}: {len(code)} bytes replace {len(ORIGINAL_CODE[va])}")
        offset = text_file_offset(original, va, len(code))
        expect(original, offset, ORIGINAL_CODE[va], f"{va:#x}")
        patched[offset:offset + len(code)] = code
    return bytes(patched)


ORIGINAL = "c43d6f97df49594176ed89518bc9c05690446425c9251b2ed8d659f183e77558"
PATCHED = "d6e89113d3ccfc7915be2d46064698c981c601ad4bb0b78302ef031a430ba36f"


def patch(path):
    original = path.read_bytes()
    digest = hashlib.sha256(original).hexdigest()
    if digest == PATCHED:
        print("libstagefrighthw: already patched")
        return
    if digest != ORIGINAL:
        raise ValueError(f"{path}: unknown WSA 2407 input ({digest})")
    result = assemble(original)
    if (digest := hashlib.sha256(result).hexdigest()) != PATCHED:
        raise ValueError(f"unexpected patched SHA-256: {digest}")
    path.write_bytes(result)
    print(f"libstagefrighthw: verified x86 HEVC patch ({digest})")


def main():
    if len(sys.argv) != 2:
        print(f"Usage: {Path(sys.argv[0]).name} <libstagefrighthw.so>", file=sys.stderr)
        return 2
    try:
        patch(Path(sys.argv[1]))
    except (OSError, ValueError, struct.error) as error:
        print(f"libstagefrighthw: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

