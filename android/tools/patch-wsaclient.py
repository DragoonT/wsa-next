#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Lets WSA start on a PC where Windows refuses a setting for WSA's crash report helper, and makes a
# touchpad scroll by as much as the fingers move, and gives Android the time zone of British Columbia.
# Patches Microsoft's WsaClient.exe of the WSA 2407 package (x64 and ARM64) in place.
#
# 1. Every start of Android goes through InstanceManagerRun::StartNewSession. Before anything of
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
# 2. Most Android apps were not made for a mouse, so WsaClient plays its wheel to them as a finger
# that pans for 150 ms (GestureInjector::InjectPan). The finger always went at least 100 points,
# which is right for a notch of a wheel (120 units). A touchpad sends many small steps instead, of 1
# to 40 units, and each pan it started went the whole 100 points: two fingers that moved a little
# threw a list by a screen (#283). A step sideways in between, which fingers always make, also ended
# the pan and began another one across.
#
# With the patch the units are added up as they come. Below a notch the finger goes as far as they
# say (100 points for 120 units), from a notch on as before, so a mouse wheel scrolls exactly as it
# did. Less than a quarter of a notch waits for the next movement, because a pan that short would be
# a tap, and a pan is not ended by steps in the other direction of the screen.
#
# A pan was still 150 ms long whatever came meanwhile, and the next one began 50 ms after it: a quick
# movement showed after a quarter of a second, and went less far. Movement that is not made of whole
# notches comes from a touchpad, and its finger now stays down and follows: each step of the pan
# takes the units that came since the last one, and the finger is where they say 30 ms later. It
# rests for 60 ms before it goes up, so that a list stops where the fingers stopped. At the edge of
# the window it goes up and starts again, as before. A mouse wheel does not come this way.
#
#   x64:   RVA 0x174210, 0x174445 and 0x174527 (the pan), 0x17ab14 and 0x315514 (its steps), 0x17abd6,
#          0x17ac48, 0x17ac5f (its end)
#   ARM64: RVA 0x1a1020, 0x1a12a4, 0x1a12d0, 0x1a13a4 and 0x1a1420, 0x1a14dc, 0x1a8ef0, 0x1a9050 and
#          0x3545b4, 0x1a8f9c, 0x1a901c, 0x1a9028
#
# 3. WsaClient asks Windows' ICU for the name of the time zone and hands it to Android. Windows has
# "British Columbia Standard Time" since the province stopped changing its clocks in March 2026, but
# its ICU has no name for it and answers Etc/Unknown (#301, ARM64 by @petero-dk). With the patch it is
# America/Vancouver. x64 looks at the key name of the zone only after an Etc/Unknown, ARM64 before
# it asks ICU. Android needs tzdata 2026b or newer to know that the clocks stay at UTC-07:00.
#
#   x64:   RVA 0x4c1b3 and the end of 0x174210
#   ARM64: RVA 0x4cf0c, 0x4cf88, 0x4d19c, 0x4d1f0 and the end of 0x1a1020
#
# 4. When Android is ready WsaClient closes its start window. An input method can close a window of
# its own at that moment, and Windows tells the start window about it while that one is half gone:
# IsWindow() is false already, but its procedure still gets the message. It threw E_UNEXPECTED
# (WindowBase.cpp line 503) through Windows' callback, and WsaClient ended with 0xC0000409, on such
# a PC at every start (#310, #311 by @change-48, who found the window and the input method). Such a
# message now goes to DefWindowProcW like every other one the procedure does not handle.
#
#   x64:   RVA 0xf80ca (je to the throw -> je to the DefWindowProcW at 0xf992a)
#   ARM64: RVA 0x110d14 (cbz w0 to the throw -> to the DefWindowProcW at 0x11235c)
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
        "ee46176daaa744471f0f8b636a17fac4642904cad295c873d4b0e44bce9ea616",
        "wsaclient-x64.S",
        "x86_64",
        {
            0x27AD0: "0f847f040000", 0x27B12: "0f8452040000", 0x27B31: "0f8448040000", 0x27B4B: "0f8443040000",
            0x4C1B3: "488d458848837da007480f47458848894580488d4d80e8b2400000", 0xF80CA: "0f844e1a0000",
            0x174210: (
                "488b8fb80000004889742478488b410880781900751739581c7d06488b4010eb06488bc8488b008078190074e9807919"
                "0075053b591c7d08488bcfe8802f0000488b0f488b4920ff150bc135000f57c9660f6ec58bc00f5bc0f3480f2ac8f30f"
                "5905a66c2400f30f5e0d866d2400f30f59c1f30f2cc00187f4000000488b8fb8000000488b410880781900751a0f1f00"
                "39581c7d06488b4010eb06488bc8488b008078190074e98079190075093b591c0f8d20010000"
            ),
            0x174445: (
                "83fd010f97c0488b8c249800000084c00f85ee0100008b9ef40000008996f4000000488b06488b4820ff15f4be35008b"
                "c00f57c0f3480f2ac0f30f5e057e6b2400f30f59057a6b2400f30f2cc085db7e043bd8eb04f7d83bc30f4cd8488bbef8"
                "00000048897c243085ed751048c1ef2003fb897c24348b5c2430eb0a03df895c24308b7c2434"
            ),
            0x174527: (
                "660f6fc1660f73d80866480f7ec166480f7eca3bda7d0689542430eb0b3bd97c078d41ff8944243048c1ea203bfa7d06"
                "89542434eb0f48c1e9203bf97c078d41ff89442434488d4c2460e8cab8ecff4c8b86f80000008b96ec000000488bcee8"
                "45380000488b44246048894424384889742440488b4424304889442448896c2450b930000000e8ee4e0b004889442460"
                "0f104424380f1140080f104c24480f114818"
            ),
            0x17AB14: (
                "483d80d1f0080f8d990000000f57e4f3480f2ae0f30f5e2520052400f30f592514052400f30f5e2508052400488b4b10"
                "4c8b4b08498b81f8000000660f6ec80f5bc948c1e820660f6ed00f5bd2660f6ed90f5bdb48c1e920660f6ec10f5bc0f3"
                "0f5cd9f30f5cc2f30f59dcf30f59c4f30f58d9f30f58c2f30f2cc3f30f2cd089442460895424644c8b442460418b91ec"
                "000000498bc9488b5c24504883c4405fe9d7d2ffff"
            ),
            0x17ABD6: "8bc8f7d90f48c885c97e7e", 0x17AC48: "741d",
            0x17AC5F: "488bcfe869c5ffff488b5c24504883c4405fc3", 0x315514: "00" * 236,
        },
    ),
    # ARM64, the same version with WSAPatch
    "da71ab8c4e86ecc2242605cc66cb8b97e322c94068ebf3bc5408678fb1d594ae": (
        "44791a9a9f9284c71aeeb80553808a92af8f53ec80a4506261ce6bc65488ba36",
        "wsaclient-arm64.S",
        "aarch64",
        {
            0x28DCC: "c03b0034", 0x28E00: "a03a0034", 0x28E1C: "403a0034", 0x28E34: "003a0034", 0x4CF0C: "981400b4",
            0x4CF88: "1f2003d5",
            0x4D19C: (
                "10e4004f3e6f42f92043049130c308ad30c309adf6031eaa30c30aad30c30bad30c30cad30c30dad30c30ead30c30fad"
                "30c310ad30c311ad30c312ad30c313ad30c314ad30af803d"
            ),
            0x4D1F0: "1f040031c01b0054", 0x110D14: "e0c00034",
            0x1A1020: (
                "695e40f9280540f90a65c0394a0100350a1d40b95f01146b6a000054080940f903000014e90308aa080140f90a65c039"
                "0affff342865c03988000035281d40b99f02086b6a000054e00313aac70b0094680240f90881009100fddfc8481e00d0"
                "08b541f900013fd6c80e001c68f640b9d102221e1000231e121a281e500e001c300a301e500a301e0902381e0801090b"
                "68f600b9695e40f9280540f90a65c0394a0100350a1d40b95f01146b6a000054080940f903000014e90308aa080140f9"
                "0a65c0390affff342865c03988000035281d40b99f02086b8a090054"
            ),
            0x1A12A4: "7f060071e0031eaa88110054880240f995f640b99ff600b9",
            0x1A12D0: (
                "5011001cbf0200711100231e311a301ef010001c300a301e0902381e8d000054bf02096b2ab1951a04000014e803094b"
                "1f01156baaa6895a897e40f9e90200f928fd60d3b300003515010a0bf60240b9f50600b90400001436010a0bf50640b9"
                "f60200b9"
            ),
            0x1A13A4: (
                "0802261edf02086bab000054083e140edf02086b6b00005408050051e80200b9083e0c0ebf02086bab000054083e1c0e"
                "bf02086b6b00005408050051e80600b9"
            ),
            0x1A1420: "e80240f9000680d2f52240f9f32a00b9e81200f91b260394b10e084ee02200f9f00ac03d08200091911e184e114100ad",
            0x1A14DC: "4812009002812291e3ffaf12a132805241a0f99700003ed41f2003d50000c0420000c842",
            0x1A8EF0: (
                "890640f993420091a80b40f90a0109cb09309ad2091ea1f25f0109eb88620091aa0300545101229e802641a9b009001c"
                "087c40f93201221e01ec40b91401221e08fd60d31301221e28fd60d3311a301eb008001c310a301e9008001c351a301e"
                "1001221e113a331e503a341e310a351e100a351e712a311e102a341e2802381e0902381ea9230229a20b40f905f1ff97"
                "2d000014600240f9020140f901ec40b9"
            ),
            0x1A8F9C: "1f0100710855885a1f0100712d040054", 0x1A901C: "c80000b4",
            0x1A9028: "03000014e00313aad6ebff970000805202000014", 0x1A9050: "286b6e4e8096184b001bb749",
            0x3545B4: "00" * 76,
        },
    ),
}


def file_offset(data: bytes, rva: int) -> int:
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    for i in range(sections):
        _, _, va, rsize, raw = struct.unpack_from("<8sIIII", data, table + 40 * i)
        if va <= rva < va + rsize:  # with the unused end of the last page, which is loaded too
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
