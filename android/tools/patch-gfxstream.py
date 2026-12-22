#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Fixes five faults of Microsoft's gfxstream_backend.dll (WSA 2407) that hit games, mostly with
# Vulkan for apps on. Patches the file in place: x64 gets all five, ARM64 gets 2, 3 and 5.
#
# 1. Closed hardware video decoders keep their memory (x64)
#
# Android's hardware decoders (Microsoft's OMX.android.latte.*) open a decoder context on the host
# through gfxstream's LatteDecoder. For each context gfxstream creates a
# LatteDecoderTelemetryPlugin, and that plugin creates the real decoder, a WSACodecPlugin, which
# owns a Media Foundation pipeline from WSACodecs.dll: the H.264/HEVC/VP9 decoder MFT, the video
# processor and their GPU sample pools. The telemetry plugin forwards every call to the
# WSACodecPlugin it keeps at [this+0x20], but it never deletes it: its destroyContext() only
# writes a log line, and its destructor does not touch the field. So when the guest closes a
# decoder (LatteDecoder::handlePing, destroy request: the plugin's deleting destructor and
# removeDecoder), the whole pipeline stays in WsaClient for good: about 135 MB of memory and
# GPU memory and 55 event handles per decoder, measured on T14 (Intel Arc 140V) with cdb and
# NtQuerySystemInformation handle counts. On XPS (GTX 1650) WsaClient grew from 2.2 to 4.7 GB in
# three minutes; patched, it stays flat.
#
# Most apps open one decoder per video, so this went unnoticed. A Unity game's video player
# opens a new decoder every few seconds when it plays a looping video with Vulkan for apps on
# (Stick War, #205): WsaClient grew by 2 GB a minute, until the GPU ran out of memory
# (VK_ERROR_DEVICE_LOST, gfxstream aborts) or WSA could not stop.
#
# The patch gives LatteDecoderTelemetryPlugin::destroyContext() what it was missing: it deletes
# the WSACodecPlugin it created (through its virtual deleting destructor, which runs the
# WSACodecPlugin's own destroyContext() and frees the Media Foundation objects) and clears the
# field. The telemetry plugin's destructor calls destroyContext() first, and nothing else calls it
# (the reset and flush requests go to other methods), so the decoder is gone exactly when the
# guest closes it. The code takes the place of the log line; the function keeps its prologue,
# its C++ exception state and its epilogue, so its .pdata unwind information still matches.
#
#   RVA 0x170d44..0x170e74 in LatteDecoderTelemetryPlugin::destroyContext (0x170d30, one .pdata
#   entry 0x170d30..0x170e84). The constructor (0x16f100) creates the WSACodecPlugin only when its
#   byte at [this+0x28] is 0, which is what the only caller (0x172300) passes; the patch checks it
#   too. Slot 0x58 of the plugin's vtable is its deleting destructor, the same call
#   LatteDecoder::handlePing makes for a destroy request. ARM64 has the same plugins, but WSA-Next's
#   ARM64 image never reaches them: it decodes video with Android's own Codec2 decoders.
#
# 2. ETC2 RGBA8 textures come out almost empty (x64, ARM64)
#
# The host GPU has no ETC2, so gfxstream decodes ETC2 textures with compute shaders. The three
# shaders for VK_FORMAT_ETC2_R8G8B8A8 (1D array, 2D array, 3D) are built with a 1x1x1 workgroup,
# while gfxstream dispatches every ETC2 shader as 8x8 groups of blocks, as the RGB8 and EAC ones
# are built. So only one block in 64 got decoded: a 32x32 texture came out with its first 4x4
# block and the rest transparent black. Games with ETC2 sprite sheets drew nothing where those
# sprites go: the units in Stick War were invisible, only their shadows and selection markers
# showed. A guest probe that uploads ETC2 RGBA8 and reads every block back confirmed it, and
# confirms the fix on all sizes and mip levels.
#
# The patch makes the three shaders 8x8x1 like the others: OpExecutionMode LocalSize 1 1 1 becomes
# 8 8 1, and the gl_WorkGroupSize constant (decorated BuiltIn WorkGroupSize, which wins over
# LocalSize) gets the module's own uint 8 constant for x and y. Nothing in the shaders reads
# gl_WorkGroupSize; they decode the block at gl_GlobalInvocationID. Like the RGB8 shaders they
# have no bounds check, so the extra invocations of a partial group write outside the image,
# which D3D12 and Vulkan drop, exactly as for every other ETC2 format.
#
# 3. Vulkan apps show old frames again (x64, ARM64)
#
# gfxstream offers the guest ANDROID_EMU_vulkan_async_qsri: Android's Vulkan driver then hands a
# finished frame to the host without waiting and gets a sync fence back. With Vulkan for apps on,
# WSA has no GL interop on the host, so the host copies each frame into the buffer that
# SurfaceFlinger shows, and that fence can signal before the copy is done: SurfaceFlinger shows the
# buffer's previous content. Whole frames came back (A B A C, by MD5 of window captures): loading
# bars went back and forth, a hand cursor trembled, red frames flashed in Stick War's intro
# (7 to 10 repeats in 50 seconds). Without the feature the guest uses the synchronous path and no
# frame comes back (0 or 1 in the same 50 seconds, and smoother by eye). The patch renames the
# feature string, so the host no longer offers it.
#
# 4. Vulkan games load slowly and their window stops while ASTC textures decode (x64)
#
# The host GPU has no ASTC either. WsaClient sets gfxstream's ASTC emulation to its GPU decoder
# ("NewRgb"), whose compute shader runs about 10 Mpix/s on real game textures under Dozen on
# Intel Arc: a 4096x4096 ASTC 8x8 texture takes 1.2 to 1.5 seconds, and while it runs the GPU
# queue is busy, so the app's window stops. Stick War reached its menu after 38 to 49 seconds
# instead of 18 with OpenGL ES. The old GPU decoder in the same file is slower still. gfxstream's
# own CPU decoder (astcenc on worker threads) does the same textures at about 70 Mpix/s and the
# game reaches its menu in 20 seconds. The price is memory: the decoded copy of each ASTC texture
# stays in WsaClient while the texture lives (about 550 MB more for Stick War). gfxstream skips
# the CPU decoder for partial uploads and uses the GPU one for those.
#
#   RVA 0x22cd5: while setting up VkEmulation, gfxstream copies the ASTC emulation mode (field
#   +0x10, 0 off, 1 CPU, 2 GPU) from the features WsaClient passes. The patch stores 1 instead.
#   ARM64 keeps Microsoft's GPU decoder: a code patch there cannot be tested on Snapdragon here.
#
# 5. WSA goes down when two OpenGL ES contexts share a program (x64, ARM64)
#
# gfxstream's OpenGL ES translator remembers with one flag per program whether it is in use, not by
# how many contexts. Games render with one context and load with another that shares its objects.
# When both use a program and one of them lets go of it, the flag says "not in use" and
# glDeleteProgram takes the program out of the share group at once, although the other context still
# draws with it. The next glUseProgram there asks the share group for the program it leaves, gets
# null and reads through it (s_unUseCurrentProgram in gles_v2_imp.cpp): WsaClient.exe dies with an
# access violation and Android with it. Mobile Legends on ARM64 did it whenever the second hero's
# model came up (discussion #24: gfxstream_backend.dll+0x2be090). A guest probe with two contexts
# and one program takes x64 down the same way, at +0x2defaf, on Direct3D 11 and on Vulkan.
#
# The patch returns when the share group no longer knows the program: there is nothing left to mark
# or to delete. The host's OpenGL keeps a deleted program alive while a context uses it, so what the
# other context draws until then is right, and glUseProgram goes on to the new program.
#
#   x64 RVA 0x2defaf..0x2defd0, the checks after getObjectData(). The null check had to fit, so
#   the object goes to rdi first (shorter addressing), and the jump goes through the jmp at 0x2df02a.
#   ARM64 RVA 0x2be090..0x2be0b0, the same checks. A cbz comes first and "mov x0, x20" goes: x0
#   still holds the object there. Nothing jumps into either range, and both functions keep their
#   prologue and epilogue, so the .pdata unwind information still matches.
#
# Usage: patch-gfxstream.py <gfxstream_backend.dll>
# A file this script already patched is left as it is; any other file (another WSA version) stops
# with an error, so that a new package is looked at before it ships.
import hashlib
import struct
import sys

START, EPILOGUE = 0x170D44, 0x170E74
# mov rax,[rip+0x2caa55] / cmp dword [rax],0 / je 0x170e74 / mov rsi,rcx
BLOCK_HEAD = bytes.fromhex("488b0555aa2c00833800" "0f8420010000" "4889ce")


def x64_block() -> bytes:
    code = bytearray()

    def emit(hexbytes: str):
        code.extend(bytes.fromhex(hexbytes))

    def jump_to_epilogue(opcode: str):
        emit(opcode)
        code.extend(struct.pack("<i", (EPILOGUE - START) - (len(code) + 4)))

    emit("4889ce")                # mov rsi,rcx
    emit("807e2800")              # cmp byte [rsi+0x28],0     plugin not created by this object
    jump_to_epilogue("0f85")      # jne epilogue
    emit("488b4e20")              # mov rcx,[rsi+0x20]        the WSACodecPlugin
    emit("4885c9")                # test rcx,rcx
    jump_to_epilogue("0f84")      # je epilogue
    emit("48c7462000000000")      # mov qword [rsi+0x20],0
    emit("488b01")                # mov rax,[rcx]
    emit("ba01000000")            # mov edx,1
    emit("ff5058")                # call [rax+0x58]           delete plugin
    jump_to_epilogue("e9")        # jmp epilogue
    if len(code) > EPILOGUE - START:
        raise ValueError("patch does not fit the log block")
    return bytes(code) + b"\xcc" * (EPILOGUE - START - len(code))


# 4: mov rcx,[r14] / mov ecx,[rcx+0x10] / mov [rax+0x10],ecx  ->  mov dword [rax+0x10],1 / nop / nop
ASTC_CPU = (0x22CD5, bytes.fromhex("498b0e" "8b4910" "894810"), bytes.fromhex("c7401001000000" "9090"))


# 5, x64: cmp dword [rax+8],1 / jne error / mov rdi,rax / mov byte [rax+0x1a3],0 /
#         cmp byte [rax+0x1a4],0 / je epilogue
#     ->  xchg rax,rdi / test rdi,rdi / je 0x2df02a (jmp epilogue) / cmp dword [rdi+8],1 / jne error /
#         mov byte [rdi+0x1a3],0 / cmp byte [rdi+0x1a4],0 / je 0x2df02a
GONE_PROGRAM_X64 = (
    0x2DEFAF,
    bytes.fromhex("83780801" "0f85d8000000" "4889c7" "c680a301000000" "80b8a401000000" "0f84ac000000"),
    bytes.fromhex("4897" "4885ff" "7474" "837f0801" "0f85d1000000" "c687a301000000" "80bfa401000000" "745a"),
)
# 5, ARM64: ldr w8,[x0,#8] / cmp w8,#1 / b.ne error / mov x20,x0 / ldrb w8,[x0,#0x1a4] /
#           strb wzr,[x0,#0x1a3] / cbz w8,epilogue / mov x0,x20
#       ->  cbz x0,epilogue / the same without the last one
GONE_PROGRAM_ARM64 = (
    0x2BE090,
    struct.pack("<8I", 0xB9400808, 0x7100051F, 0x54000881, 0xAA0003F4, 0x39469008, 0x39068C1F, 0x34000A08, 0xAA1403E0),
    struct.pack("<8I", 0xB4000AC0, 0xB9400808, 0x7100051F, 0x54000861, 0xAA0003F4, 0x39469008, 0x39068C1F, 0x340009E8),
)


def no_async_qsri(rva: int):
    # 3: the feature string the host offers the guest, renamed (same length, in .rdata)
    return (rva, b"ANDROID_EMU_vulkan_async_qsri\0", b"ANDROID_EMU_vulkan_async_qsrX\0")


def etc2_rgba8_groups(modules):
    # 2: per shader module (1D array, 2D array, 3D): the LocalSize operands and the x, y constituents
    # of the gl_WorkGroupSize constant (ids of the module's uint 1 and uint 8 constants)
    patches = []
    for local_size, constituents, one, eight in modules:
        patches.append((local_size, struct.pack("<3I", 1, 1, 1), struct.pack("<3I", 8, 8, 1)))
        patches.append((constituents, struct.pack("<2I", one, one), struct.pack("<2I", eight, eight)))
    return patches


# SHA-256 of Microsoft's file -> (architecture, SHA-256 after the patch, [(RVA, original bytes, new bytes)])
KNOWN = {
    # x64, MicrosoftCorporationII.WindowsSubsystemForAndroid 2407.40000.4.0
    "27714f31b4771a375fbf98e70e9018c207229c19630a44171e073865ab512778": (
        "x64",
        "1f3c8ac3bacdd8ef40069cf249c4a2eb1b43cae2634764066c3460705610c595",
        [(START, BLOCK_HEAD, x64_block()), ASTC_CPU, GONE_PROGRAM_X64, no_async_qsri(0x451916)]
        + etc2_rgba8_groups([(0x523C6C, 0x525F5C, 254, 121), (0x52BDF4, 0x52E0D4, 251, 118), (0x533F54, 0x536230, 251, 118)]),
    ),
    # ARM64, the same version
    "5fbf290bccaf0c75e541e3a36c57e25ea0aed4bdbdb2c20d713e8e0fd8951ff1": (
        "ARM64",
        "ead568bbff5b8c1ea6dc234502c864d94c4375811412b6677b048c0ce2b60c34",
        [GONE_PROGRAM_ARM64, no_async_qsri(0x4434A8)]
        + etc2_rgba8_groups([(0x515F6C, 0x51825C, 254, 121), (0x51E0F4, 0x5203D4, 251, 118), (0x526254, 0x528530, 251, 118)]),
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
        print("usage: patch-gfxstream.py <gfxstream_backend.dll>", file=sys.stderr)
        return 2
    path = sys.argv[1]
    data = open(path, "rb").read()
    digest = hashlib.sha256(data).hexdigest()
    if digest in {after for _, after, _ in KNOWN.values()}:
        print(f"gfxstream: {path} is already patched")
        return 0
    if digest not in KNOWN:
        print(f"gfxstream: {path} ({digest}) is not a known WSA 2407 file; look at it before it ships", file=sys.stderr)
        return 1
    arch, expected, patches = KNOWN[digest]
    result = patched(data, patches)
    after = hashlib.sha256(result).hexdigest()
    if after != expected:
        print(f"gfxstream: unexpected result {after}", file=sys.stderr)
        return 1
    open(path, "wb").write(result)
    fixes = "decoders freed on close, ETC2 RGBA8 decoded whole, no async QSRI, ASTC decoded on the CPU, shared programs" if arch == "x64" \
        else "ETC2 RGBA8 decoded whole, no async QSRI, shared programs"
    print(f"gfxstream: {path} patched ({arch}: {fixes})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
