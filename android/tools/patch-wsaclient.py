#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Lets WSA start on a PC where Windows refuses a setting for WSA's crash report helper.
# Patches Microsoft's WsaClient.exe of the WSA 2407 package (x64 and ARM64) in place.
#
# Every start of Android goes through InstanceManagerRun::StartNewSession. Before anything of
# Android itself it starts WSACrashUploader\WSACrashUploader.exe suspended, puts it into efficiency
# mode (SetProcessInformation, ProcessPowerThrottling) and below normal priority (SetPriorityClass)
# and resumes it. A failure of any of the four calls is thrown and nothing catches it: WsaClient
# ends with 0xC0000409 in ucrtbase.dll about a second after its start, before the virtual machine
# exists (#46). On that PC Windows answers the efficiency mode request with ERROR_INVALID_FUNCTION,
# which WsaClient's own trace shows as InstanceManager.cpp line 2425 and HRESULT 0x80070001.
#
# The helper only sends Microsoft's crash reports, Android does not need it. With the patch the four
# results are ignored: the helper runs without a refused setting, and when it cannot start at all the
# handles stay null, which the rest of the block already skips.
#
#   x64:   RVA 0x27ad0, 0x27b12, 0x27b31, 0x27b4b (je rel32 -> nop)
#   ARM64: RVA 0x28dcc, 0x28e00, 0x28e1c, 0x28e34 (cbz w0 -> nop)
#
# Usage: patch-wsaclient.py <WsaClient.exe>
# A file this script already patched is left as it is; any other file (another WSA version) stops
# with an error, so that a new package is looked at before it ships.
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python3 -I leaves it out
import asmpatch  # noqa: E402

# SHA-256 of the package's file -> (SHA-256 after the patch, source in asm, clang target,
# the original code at each patched RVA)
KNOWN = {
    # x64, MicrosoftCorporationII.WindowsSubsystemForAndroid 2407.40000.4.0 with WSAPatch
    "7afc05347cc71fe412a17788317674b2ba25c24fc1636c3e8078657b2819b91e": (
        "2f62e4f952ecf2e5390c0288d03ba8cb7f64cde78bbd1b7f7a77676eeb0dd7a4",
        "wsaclient-x64.S",
        "x86_64",
        {0x27AD0: "0f847f040000", 0x27B12: "0f8452040000", 0x27B31: "0f8448040000", 0x27B4B: "0f8443040000"},
    ),
    # ARM64, the same version with WSAPatch
    "da71ab8c4e86ecc2242605cc66cb8b97e322c94068ebf3bc5408678fb1d594ae": (
        "6534db6c8b7a0196170a489254c03dc8e5bfc0cf3dfa4ec25c4504e5041f6025",
        "wsaclient-arm64.S",
        "aarch64",
        {0x28DCC: "c03b0034", 0x28E00: "a03a0034", 0x28E1C: "403a0034", 0x28E34: "003a0034"},
    ),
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


def patched(data: bytes, patches, originals) -> bytes:
    out = bytearray(data)
    if {rva for rva, _ in patches} != set(originals):
        raise ValueError("the source in asm patches other addresses")
    for rva, new in patches:
        old = bytes.fromhex(originals[rva])
        offset = file_offset(out, rva)
        if out[offset:offset + len(old)] != old or len(new) != len(old):
            raise ValueError(f"unexpected bytes at RVA {rva:#x}")
        out[offset:offset + len(new)] = new
    return bytes(out)


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: patch-wsaclient.py <WsaClient.exe>", file=sys.stderr)
        return 2
    path = sys.argv[1]
    data = open(path, "rb").read()
    digest = hashlib.sha256(data).hexdigest()
    if digest in {known[0] for known in KNOWN.values()}:
        print(f"wsaclient: {path} is already patched")
        return 0
    if digest not in KNOWN:
        print(f"wsaclient: {path} ({digest}) is not a known WSA 2407 file; look at it before it ships", file=sys.stderr)
        return 1
    expected, source, target, originals = KNOWN[digest]
    result = patched(data, asmpatch.assemble(source, target), originals)
    after = hashlib.sha256(result).hexdigest()
    if after != expected:
        print(f"wsaclient: unexpected result {after}", file=sys.stderr)
        return 1
    open(path, "wb").write(result)
    print(f"wsaclient: {path} patched ({after})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
