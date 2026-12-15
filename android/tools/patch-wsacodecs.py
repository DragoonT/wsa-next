#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Lets hardware video keep its full picture when the resolution changes in the middle of a stream.
# Patches Microsoft's WSACodecs.dll of the WSA 2407 package (x64) in place.
#
# WSACodecs.dll is the host side of Android's hardware decoders. A Media Foundation source reader
# decodes on the GPU, and its video processor (XVP) writes each frame straight into the Android
# buffer the guest handed over (gfxstream_backend.dll opens the buffer's shared D3D11 texture).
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
# The patch gives the new output type the aperture of the XVP's current input type, which is the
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
import uuid

# IMFAttributes vtable offsets
GET_BLOB = 0x78
DELETE_ITEM = 0x98
SET_BLOB = 0xD0

MINIMUM_DISPLAY_APERTURE = uuid.UUID("d7388766-18fe-48c6-a177-ee894867c8c4").bytes_le
GEOMETRIC_APERTURE = uuid.UUID("66758743-7e5f-400d-980a-aa8596c85696").bytes_le

START, RESUME = 0x18109, 0x18285
# test eax,eax / je 0x18285 / mov rax,[rdi] / mov rax,[rax+0x50] / lea rdx,[MF_MT_SUBTYPE]
BLOCK_HEAD = bytes.fromhex("85c00f8474010000488b07488b4050488d15c9fa0a00")


def x64_block() -> bytes:
    code = bytearray()
    fixups = []  # (offset, label, size)
    labels = {}

    def emit(hexbytes: str):
        code.extend(bytes.fromhex(hexbytes))

    def lea_rdx(label: str):
        emit("488d15")
        fixups.append((len(code), label, 4))
        code.extend(b"\0\0\0\0")

    def short(opcode: str, label: str):
        emit(opcode)
        fixups.append((len(code), label, 1))
        code.append(0)

    def output_type():
        emit("488b4de8")          # mov rcx,[rbp-0x18]
        emit("488b01")            # mov rax,[rcx]

    def blob_args():
        emit("4c8d4510")          # lea r8,[rbp+0x10]
        emit("41b910000000")      # mov r9d,16

    def call_slot(slot: int):
        # call [rax+slot]
        code.extend(b"\xff\x50" + bytes([slot]) if slot < 0x80 else b"\xff\x90" + struct.pack("<I", slot))

    # hr = input->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, [rbp+0x10], 16, NULL)
    emit("488b4de0")              # mov rcx,[rbp-0x20]
    emit("488b01")                # mov rax,[rcx]
    lea_rdx("mda")
    blob_args()
    emit("488364242000")          # and qword [rsp+0x20],0
    call_slot(GET_BLOB)
    emit("85c0")                  # test eax,eax
    short("78", "none")           # js none
    # output->SetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, [rbp+0x10], 16)
    output_type()
    lea_rdx("mda")
    blob_args()
    call_slot(SET_BLOB)
    # output->SetBlob(MF_MT_GEOMETRIC_APERTURE, [rbp+0x10], 16)
    output_type()
    lea_rdx("geo")
    blob_args()
    call_slot(SET_BLOB)
    short("eb", "done")           # jmp done
    labels["none"] = len(code)
    # no display area on the input: output->DeleteItem() of both apertures, the target is the frame
    output_type()
    lea_rdx("mda")
    call_slot(DELETE_ITEM)
    output_type()
    lea_rdx("geo")
    call_slot(DELETE_ITEM)
    labels["done"] = len(code)
    emit("e9")                    # jmp 0x18285
    fixups.append((len(code), "resume", 4))
    code.extend(b"\0\0\0\0")
    labels["mda"] = len(code)
    code.extend(MINIMUM_DISPLAY_APERTURE)
    labels["geo"] = len(code)
    code.extend(GEOMETRIC_APERTURE)
    labels["resume"] = RESUME - START

    for at, label, size in fixups:
        rel = labels[label] - (at + size)
        if size == 1:
            if not -128 <= rel <= 127:
                raise ValueError(f"short branch to {label} out of range")
            code[at] = rel & 0xFF
        else:
            code[at:at + 4] = struct.pack("<i", rel)
    if len(code) > RESUME - START:
        raise ValueError("patch does not fit the log block")
    return bytes(code) + b"\xcc" * (RESUME - START - len(code))


# SHA-256 of Microsoft's file -> (SHA-256 after the patch, [(RVA, original bytes, new bytes)])
KNOWN = {
    # x64, MicrosoftCorporationII.WindowsSubsystemForAndroid 2407.40000.4.0
    "0b24cf286a60e888700464716c70c3065aa3cd293ae5562dd29bc97235eafc0e": (
        "7c6b5afd39541da2e2617baaf019ff2bb244521fd6add4400133d104aa71e028",
        [(START, BLOCK_HEAD, x64_block())],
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
    expected, patches = KNOWN[digest]
    result = patched(data, patches)
    after = hashlib.sha256(result).hexdigest()
    if after != expected:
        print(f"wsacodecs: unexpected result {after}", file=sys.stderr)
        return 1
    open(path, "wb").write(result)
    print(f"wsacodecs: {path} patched ({after})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
