#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# HEVC pictures from OMX.android.latte.hevc.decoder come out the wrong colour or
# the wrong size when the coded width is not a multiple of 16, or when the coded
# size is not the size the component was configured with. The decoder is Microsoft's
# libstagefrighthw.so on the vendor partition. This patches the 32-bit file of WSA
# 2407.40000.4.0. The 64-bit file is not loaded: android.hardware.media.omx@1.0-service
# is itself a 32-bit ELF and is the only process that maps this library. ARM64 drops
# that service, so this patch is x64 only.
#
# The component copies the host decoder's YUV into the GraphicBuffer. It used to
# invent the chroma stride with align(width / 2, 16) and a fixed plane order. The
# allocator's lockYCbCr layout is the one gfxstream reads; a 720-wide frame then had
# chroma stride 368 in the copy and 360 in the buffer, and the chroma walked off its
# rows. The copy now records each buffer's Cb offset, Cr offset, chroma stride and
# chroma step, and writes the host's interleaved bytes there.
#
# outputBufferWidth, outputBufferHeight and updatePortDefinitions used to publish
# max(adaptive max, coded size). The window is the coded size. A later coded size
# that still fits the adaptive maximum used to leave the window and the host decoder
# at the size from configure (720x1280 for a 1280x720 stream, with the picture in
# the left of the buffer). A size change now resets the output port, and the reset
# path calls initDecoder again so WSACodecs.dll is opened at the new size.
#
# Offsets are file offsets of that exact build. A file this script already patched
# is left as it is; any other file stops with an error, so a new vendor image is
# looked at before it ships.
#
# Usage: patch-libstagefrighthw.py <libstagefrighthw.so>
import hashlib
import sys

# SHA-256 of Microsoft's file -> (SHA-256 after the patch, [(file offset, original, new)])
KNOWN = {
    # /vendor/lib/libstagefrighthw.so, 32-bit, WSA 2407.40000.4.0, BuildID 396c82ae8197061e4230be2bf0cf8a8e
    "c43d6f97df49594176ed89518bc9c05690446425c9251b2ed8d659f183e77558": (
        "9bf878df95f88708e0b623e632b1df8cc28564febbd1b6c3f75443fc4c7b2d2a",
        [
            (0xD061, bytes.fromhex("cccccc"), bytes.fromhex("56e859")),
            (0xD065, bytes.fromhex("cccccccccccccccccccc"), bytes.fromhex("000083c404e974460000")),
            (0xDD51, bytes.fromhex("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"), bytes.fromhex("0f47c883c10f83e1f0894e30e9a32200000f47f289c283c60f83e6f0e9333d0000d1e983c10f83e1f039f20f46d6e9623d00008b4424148b542410d1ea0fafc28b54240c0faf54241001d08b55088b4d0c83fe020f82743e00008b7d188b5c240831f6e9263e00008b4d0c8b495085c975068b4c2418d1e90fafcf31dbe91a02000050518b4c242089f831d2f7f1d1e889cad1ea83c20f83e2f00fafc289fb01c35958e92bc80000")),
            (0xDE00, bytes.fromhex("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"), bytes.fromhex("e9fb00000089d101f901d3508b450c85c074398378540175338b484885c9742881f9000080007320538b584c85db741781fb00008000730f01d101d3894c2424895c24285beb0d5b89d101f9894c2420895c24245831ff89442414e9dfc700000000894424188b4d0c85c974348b492485c9742d89ca81e2ffff0000c1e91039c2721e81fa001000007716f6c201751183f910720c81f900100000770489542418837e58000f8400c70000e9a0c6000089c18b550c85d2742f8b522485d274285089d0c1e81081e2ffff000039c872173d001000007710a801750c83fa107207f6c201750289c1588b442418f7e10f80fbc70000e9f2c60000")),
            (0xDF00, bytes.fromhex("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"), bytes.fromhex("8b1085d20f84d600000031c089424889424c89425089425451535789d68b4d1085c974448b491485c9743d8b0985c974378b41288b59243b4120722c83f81072273d001000007720a801751c83fb10721781fb00100000770ff6c301750ac1e31009d8894624eb0789f25f5b59eb7181397266625f75f18379046075eb8b41183d0000010072e189cb83ec1889e78d4bf8576a33518d8000f0ffffffd083c40c85c075348b0785c0741c8b4f0429c1894e488b4f0829c1894e4c8b4f10894e508b4f14894e548d4bf8518b43188d80d0f6fdffffd083c40483c41889f25f5b5985ff0f849fa30000e901a300008b442420e987c60000")),
            (0xFFFF, bytes.fromhex("0f47c8"), bytes.fromhex("909090")),
            (0x10039, bytes.fromhex("0f47c8"), bytes.fromhex("909090")),
            (0x113B0, bytes.fromhex("5589e583e4fc8b450831c98078490074038b484c8b405439c10f47c189ec5dc3"), bytes.fromhex("8b44240431c98078490074038b484c8b405439c1909090909090909090c39090")),
            (0x113E9, bytes.fromhex("0f47c1"), bytes.fromhex("909090")),
            (0x1154D, bytes.fromhex("20c1"), bytes.fromhex("9090")),
            (0x1161C, bytes.fromhex("c3000000"), bytes.fromhex("41baffff")),
            (0x11AA0, bytes.fromhex("0f47f289c2"), bytes.fromhex("e9bdc2ffff")),
            (0x11ADF, bytes.fromhex("d1e939f20f46d6"), bytes.fromhex("e98ec2ffff9090")),
            (0x11BB5, bytes.fromhex("8b44240cba05000000f7e27065f76424108b5508705c8b4d0c83fe02724c8b7d188b5c2408c1e80231f6"), bytes.fromhex("e9cac1ffff90909090909090909090909090909090909090909090909090909090909090909090909090")),
            (0x15E11, bytes.fromhex("48"), bytes.fromhex("60")),
            (0x182E4, bytes.fromhex("8b1085"), bytes.fromhex("e9175b")),
            (0x182E8, bytes.fromhex("0f8499000000"), bytes.fromhex("ff9090909090")),
            (0x1A54A, bytes.fromhex("89442418745b"), bytes.fromhex("e91339ffff90")),
            (0x1A5DD, bytes.fromhex("89c18b442418f7e10f8004010000"), bytes.fromhex("e9ce38ffff909090909090909090")),
            (0x1A61F, bytes.fromhex("c1fb0201fb"), bytes.fromhex("e9af37ffff")),
            (0x1A62D, bytes.fromhex("01"), bytes.fromhex("e9")),
            (0x1A62F, bytes.fromhex("01fa31ff895c24208954241c89442414"), bytes.fromhex("37ffff90909090909090909090909090")),
            (0x1A66E, bytes.fromhex("89c131dbc1e91f01c18b442420d1f9"), bytes.fromhex("e94637ffff90909090909090909090")),
        ],
    ),
}

def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__ or "usage: patch-libstagefrighthw.py <libstagefrighthw.so>", file=sys.stderr)
        return 2
    path = sys.argv[1]
    data = bytearray(open(path, "rb").read())
    digest = hashlib.sha256(data).hexdigest()
    if digest in {after for after, _ in KNOWN.values()}:
        print(f"libstagefrighthw: {path} is already patched")
        return 0
    if digest not in KNOWN:
        print(
            f"libstagefrighthw: {path} ({digest}) is not a known WSA 2407 file; look at it before it ships",
            file=sys.stderr,
        )
        return 1
    expected, patches = KNOWN[digest]
    for offset, before, after in patches:
        if len(before) != len(after):
            print(f"libstagefrighthw: replacement at {offset:#x} changes the file size", file=sys.stderr)
            return 1
        if data[offset:offset + len(before)] != before:
            print(f"libstagefrighthw: unexpected bytes at {offset:#x}", file=sys.stderr)
            return 1
        data[offset:offset + len(after)] = after
    result = hashlib.sha256(data).hexdigest()
    if result != expected:
        print(f"libstagefrighthw: the patched file is {result}, not the expected one", file=sys.stderr)
        return 1
    with open(path, "wb") as out:
        out.write(data)
    print(f"libstagefrighthw: {path} patched (HEVC frames follow the buffer layout and the coded size)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
