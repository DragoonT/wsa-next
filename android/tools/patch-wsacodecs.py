#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Two fixes in the host side of hardware video: interlaced video does not hang Android any more, and
# video keeps its full picture when the resolution changes in the middle of a stream.
# Patches Microsoft's WSACodecs.dll of the WSA 2407 package (x64) in place.
#
# WSACodecs.dll is the host side of Android's hardware decoders. A Media Foundation source reader
# decodes on the GPU, and its video processor (XVP) writes each frame straight into the Android
# buffer the guest handed over (gfxstream_backend.dll opens the buffer's shared D3D11 texture).
# Between the two sits CXvpWrapper, which waits for the next Android buffer before each output.
#
# 1. Interlaced video (#287: TV channels, 1080i and 576i, froze all of Android)
#
# The wrapper announces one frame to the guest for each input picture, and the guest hands over
# one buffer for each announced frame. For interlaced pictures the XVP has two outputs, one for
# each field, because the wrapper turns its frame rate conversion off (MF_XVP_DISABLE_FRC). From
# the third picture on, the XVP does not accept the input while the second field of the picture
# before still waits inside. That field takes the buffer meant for the input, and the wrapper waits
# for another one, which the guest never sends: it waits for the next frame, and the next frame
# cannot come. gfxstream holds the lock for all address space calls during that wait, so the
# graphics commands of every other app stop as well. Always, a few pictures after the start.
#
# The patch keeps one output for each input. When the XVP did not accept the input, the second
# field still goes into the buffer, then the input goes in and its own picture is written over it.
# Checked against the same XVP outside WSA: the pictures are the ones it makes from the first field
# of every frame, bit for bit, and progressive video never gets to the new code. Turning the
# conversion on also gives one output for each input, but it drops and repeats frames when the
# timestamps are uneven.
#
#   x64:   RVA 0x16862..0x169c0 in CXvpWrapper::ProcessOutput (0x15f70), a diagnostic log line right
#          after the XVP's ProcessOutput ("XVP->ProcessOutput returned 0x%08x.", printed only
#          while a WSACodecsProvider trace runs); only that code itself branches into it.
#
# 2. A new size in the middle of a stream (#186, #189)
#
# CDecoderMFTWrapper::CreateOutputType builds the reader's output type with
# MFCreateVideoMediaType, which records the size the guest asked for at initContext as the
# type's MF_MT_GEOMETRIC_APERTURE and MF_MT_MINIMUM_DISPLAY_APERTURE. When the stream changes
# size, the reader renegotiates and CXvpWrapper::SetOutputType gives the XVP a copy of that type
# with only MF_MT_FRAME_SIZE replaced. The XVP clips its target rectangle to the stale aperture:
# a 720x1280 stream that switches to 1280x720 is drawn letterboxed into the top-left 720x720 of
# the new 1280x720 buffer (target 0,0,720,720, destination 0,157,720,562, measured in d3d11 on
# T14), and the rest of the buffer stays as the guest allocated it, which Android shows as green.
# The same happens when an app configures one size and the stream carries another (#186, #189),
# and in the other direction. A steady stream is right only because its aperture happens to be
# its own size. Reading frames back to the guest's memory is not affected.
#
# This patch gives the new output type the aperture of the XVP's current input type, which is the
# decoder's display area for the new size (or no aperture at all when the input has none, so the
# target is the whole frame). That is exactly what a steady stream gets, so its pictures do not
# change. The code takes the place of a diagnostic log line in the same function
# ("Output type: 0x%x flags=0x%x", printed only while a WSACodecsProvider trace runs); the other
# log lines stay.
#
#   x64:   RVA 0x18109..0x18285 in CXvpWrapper::SetOutputType (0x17e90, one .pdata entry, no other
#          branch lands inside the block). At that point [rbp-0x20] is the XVP's current input
#          type, [rbp-0x18] the new output type with its MF_MT_FRAME_SIZE set, [rbp+0x10] is free
#          scratch (the function's own log strings live there only inside log blocks), and the
#          code continues at 0x18285 with the call to IMFTransform::SetOutputType.
#
#   ARM64: Microsoft's ARM64 build of the same file has the same code, but nothing in WSA-Next's
#          ARM64 image reaches it: that image drops Microsoft's OMX service and decodes video with
#          Android's own Codec2 decoders (see package-release.sh). The file is recognised and left
#          as it is.
#
# Usage: patch-wsacodecs.py <WSACodecs.dll>
# A file this script already patched is left as it is; any other file (another WSA version) stops
# with an error, so that a new package is looked at before it ships.
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python3 -I leaves it out
import asmpatch  # noqa: E402

# The new code is asm/wsacodecs-x64.S. The original at each address begins with
BLOCK_HEADS = {
    # mov rax,[log level] / cmp dword ptr [rax],0 / je 0x169c0 / xorps xmm0,xmm0
    0x16862: bytes.fromhex("488b055fa50a008338000f844e0100000f57c0"),
    # test eax,eax / je 0x18285 / mov rax,[rdi] / mov rax,[rax+0x50] / lea rdx,[MF_MT_SUBTYPE]
    0x18109: bytes.fromhex("85c00f8474010000488b07488b4050488d15c9fa0a00"),
}

# SHA-256 of Microsoft's file -> (SHA-256 after the patch, source in asm)
KNOWN = {
    # x64, MicrosoftCorporationII.WindowsSubsystemForAndroid 2407.40000.4.0
    "0b24cf286a60e888700464716c70c3065aa3cd293ae5562dd29bc97235eafc0e": (
        "ba2cbe4fae8d2788776bc6b9939d15736165297f197f8f27cb765b328de9d926",
        "wsacodecs-x64.S",
    ),
}

# Files with the same code that WSA-Next's images never use for video (left as they are)
NOT_COVERED = {
    # ARM64, the same version: the ARM64 image decodes with Android's Codec2, not through this DLL
    "e7ad4ff75a39adde53ff8ca9214b6d8234b4af46563316e1873076b30bdc08b6": "ARM64",
}


def file_offset(data: bytes, rva: int) -> int:
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    for i in range(sections):
        _, vsize, va, rsize, raw = struct.unpack_from("<8sIIII", data, table + 40 * i)
        if va <= rva < va + min(vsize, rsize):
            return raw + rva - va
    raise ValueError(f"RVA {rva:#x} is in no section")


def patched(data: bytes, patches) -> bytes:
    out = bytearray(data)
    for rva, head, new in patches:
        offset = file_offset(out, rva)
        if out[offset:offset + len(head)] != head:
            raise ValueError(f"unexpected bytes at RVA {rva:#x}")
        out[offset:offset + len(new)] = new
    return bytes(out)


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: patch-wsacodecs.py <WSACodecs.dll>", file=sys.stderr)
        return 2
    path = sys.argv[1]
    data = open(path, "rb").read()
    digest = hashlib.sha256(data).hexdigest()
    if digest in {after for after, _ in KNOWN.values()}:
        print(f"wsacodecs: {path} is already patched")
        return 0
    if digest in NOT_COVERED:
        print(f"wsacodecs: {path} ({NOT_COVERED[digest]}) left as it is: that image does not decode video through it")
        return 0
    if digest not in KNOWN:
        print(f"wsacodecs: {path} ({digest}) is not a known WSA 2407 file; look at it before it ships", file=sys.stderr)
        return 1
    expected, source = KNOWN[digest]
    result = patched(data, [(rva, BLOCK_HEADS[rva], new) for rva, new in asmpatch.assemble(source, "x86_64")])
    after = hashlib.sha256(result).hexdigest()
    if after != expected:
        print(f"wsacodecs: unexpected result {after}", file=sys.stderr)
        return 1
    open(path, "wb").write(result)
    print(f"wsacodecs: {path} patched ({after})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
