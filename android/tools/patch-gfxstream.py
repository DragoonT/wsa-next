#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Fixes nine faults of Microsoft's gfxstream_backend.dll (WSA 2407) that hit games, most of them
# with Vulkan for apps on, and apps. Patches the file in place: x64 gets all nine, ARM64 gets 2, 3,
# 5, 6, 7, 8 and 9.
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
# stays in WsaClient while the texture lives (about 550 MB more for Stick War).
#
# That decoder was never finished for everything an app may do, and until 15.0.20261227 this patch
# only switched it on. It takes a texture that comes whole, in one command, one layer at a time:
#
#   - A cube map or an array uploaded with one region for all its layers got room for one layer.
#     The copy to the GPU then read past the end of the decoded data. Direct3D refuses such a
#     command and removes the device, and WsaClient and Android go down with it. Counter Flame and
#     Stick War did it while they loaded, in about every second start.
#   - A second upload to the same texture (its next mip, its next layer, new content) freed the
#     decoded data of the first one, which the GPU could still be reading.
#   - A texture uploaded in parts, or with gaps between the rows, stayed empty.
#
# gfxstream always hands the compressed data to the GPU as well. So now the CPU takes only the
# uploads it can do whole and never touches the data of an earlier one, and at the barrier after an
# upload every other ASTC texture is decoded by the GPU, as with Microsoft's setting.
#
#   RVA 0x22cd5: while setting up VkEmulation, gfxstream copies the ASTC emulation mode (field
#   +0x10, 0 off, 1 CPU, 2 GPU) from the features WsaClient passes. The patch stores 1 instead.
#   RVA 0x1c95e0..0x1c96ab: isRegionValid() of AstcTexture.cpp, in place of its three log lines.
#   RVA 0x108760..0x108787: on_vkCmdPipelineBarrier() asked only for the mode, now it asks whether
#   the texture was decoded. Nothing jumps into the ranges from outside.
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
# 6. A window with multisampling is black except for one part (x64, ARM64)
#
# An app can ask for a window with 4x multisampling. gfxstream keeps such a window in a multisampled
# buffer and copies the finished frame out of it with glBlitFramebuffer. That copy obeys the scissor
# test, and gfxstream left the app's scissor on (setupImageBlitForTexture in GLEScontext.cpp; its
# glReadPixels turns it off for the same copy, and the drawing after it does too). So an app that
# ends its frame with a small scissor showed only that rectangle, and the rest stayed black. Flutter's
# renderer (Impeller) works that way: of FlClash's dashboard only the round button in the corner was
# left (#270). On Intel and NVIDIA, on Direct3D 11 and on Vulkan alike.
#
# The patch turns the scissor off right before the copy, in the place of a glBindTexture(
# GL_TEXTURE_2D, 0) that the copy does not need. gfxstream turns it on again at the end, as before.
#
#   x64 RVA 0x3e3c6a..0x3e3c78, ARM64 RVA 0x3de678..0x3de68c. Nothing jumps into either range.
#
# 7. Every closed window and every played video leaves its GPU memory behind (x64, ARM64)
#
# Each graphics buffer of Android is a ColorBuffer on the host, with a shared Direct3D 11 texture.
# ColorBufferGl::create() wraps that texture in an EGL image, binds it to the buffer's GL texture
# and keeps it in a field. A few lines later it makes a second image, from the GL texture this time,
# and puts it into the same field. Nobody knows the first one any more, so it is never destroyed,
# and it holds the Direct3D texture for good. Even if it were destroyed, nothing would be freed:
# eglDestroyImageKHR() hands an image back to the host's EGL only when it is marked as native, and
# the ones made from a Direct3D texture are not.
#
# So WsaClient kept about 40 MB for each window that was closed and 75 to 105 MB for each video or
# TV channel, until WSA stopped (#217). Measured on T14 (Intel Arc 140V): 24 windows opened and
# closed took its GPU memory from 307 to 1255 MB, patched it stays at 404 MB; 38 zaps through a
# 1080p stream left it at 438 MB, before each one added about 105 MB.
#
# The patch does both: create() destroys the first image before the field gets the second one, and
# eglDestroyImageKHR() frees the host's image whenever there is one that gfxstream made. The GL
# texture it was bound to holds the Direct3D texture itself, for as long as the buffer lives. The
# room in create() comes from four glTexParameteri calls in a row, now a loop.
#
#   create(): x64 RVA 0x17b905..0x17b979, ARM64 RVA 0x161830..0x1618b0. eglDestroyImageKHR(): x64
#   RVA 0x1851ce..0x1851dd, ARM64 RVA 0x16bc5c..0x16bc64. Nothing jumps into the ranges, and the
#   functions keep their prologues and epilogues.
#
# 8. Closing an app that draws with Vulkan can stop everything Android shows (x64, ARM64)
#
# Android's Vulkan driver numbers the commands of an app across its threads, and each thread's
# decoder on the host waits in a loop until the command before its own is done
# (VkDecoder::decode()). When Android kills an app, one of its threads may have taken a number and
# not yet sent the command. The next number then waits forever, at full load of one processor. The
# app's channel can't be closed while its thread waits, WsaClient closes channels in the thread
# that serves all of Android's graphics, and so every window stood still until WSA was restarted;
# "Stop" took half a minute from there. Found when Stick War was closed in the middle of a frame.
# A small app that calls Vulkan from six threads and is then killed did it at the first try.
#
# The loop now gives up when the guest has closed the thread's channel and for 2 seconds no command
# of the app was finished and none was running. The commands that are left are not run, the thread
# takes the channel's last messages, as it does when it ends normally, and ends. A slow command of
# an app that lives holds nobody up for good and is never left behind: the counter of finished
# commands has the number of the running one behind it now. 60 apps killed that way, with six and
# ten threads: four waits of 2 seconds, no freeze, and an app that waited on a 5 second command
# next to them went on as before.
#
#   The counter: x64 RVA 0x5641c and 0x56426, ARM64 RVA 0x502d0 and 0x502dc (its allocation, 4 to 8
#   bytes). The loop: x64 RVA 0x21ad9f..0x21aff0, ARM64 RVA 0x2101d4..0x210450, in the place of
#   the loop's health monitor, which could only write to the log. No jump from outside goes into
#   the ranges, and VkDecoder::decode() keeps its prologue and epilogue.
#
# 9. OpenGL ES games with ASTC textures are black (x64, ARM64)
#
# Android's OpenGL ES driver offers an app GL_KHR_texture_compression_astc_ldr only when the host
# names it. gfxstream's rcGetGLString() names it only when its own OpenGL ES translator does, and that
# translator never does, whatever the host's OpenGL can do. So glCompressedTexImage2D() refused every
# ASTC texture with GL_INVALID_ENUM. But the same driver lists the 28 ASTC formats among the
# compressed ones, and a game that believes the list draws a black world (Rio Rise, #300).
#
# The rest of the way is there: the translator passes ASTC data on when the host's OpenGL has the
# extension, which ANGLE's Vulkan backend always had and WSA-Next's ANGLE has on Direct3D 11 too
# (graphics/patches/angle-chromium-8037-d3d11-astc.patch). The patch takes out the one jump that left
# the name off the list. It belongs with that ANGLE: package-release.sh puts both into a release. A
# guest probe uploads all 28 formats, odd sizes, mips, parts, arrays, cube maps and from a buffer
# object, draws them and reads every block back: 2721 checks right on NVIDIA, OpenGL ES 3.0 and 3.1.
#
#   x64 RVA 0x161ce6, ARM64 RVA 0x148ce0: the branch on "the name was not found" becomes a no-op.
#
# 10. WSA is closed, but WsaClient.exe stays and WSA does not start again (x64, ARM64)
#
# A thread of the host's renderer frees what closed apps leave behind, one process after another, and
# asks for the FrameBuffer each time. When Android shuts down, all apps close at once and that thread
# has a queue. ~RendererImpl() told it to end, deleted the window and the FrameBuffer, and only then
# waited for it. If the queue was not empty by then, the thread waited for a FrameBuffer that never
# came back, and the destructor waited for the thread: WsaClient.exe hung for good, without a window,
# and every later start of WSA ended in that process. Found on a laptop with an NVIDIA GPU, where it
# hung from 10:44 until it was killed at 12:12. With 3 seconds added to each cleanup it hangs in a
# test too, and with this patch WSA closes.
#
# The destructor now waits for the thread first, the FrameBuffer is still there then.
#
#   x64 RVA 0x7a0cb, ARM64 RVA 0x75e94: goes to the wait, x64 RVA 0x7a2c3, ARM64 RVA 0x76090, in the
#   place of code that never runs: it would delete the window again, whose pointer is null by then.
#
# Usage: patch-gfxstream.py <gfxstream_backend.dll>
# A file this script already patched is left as it is; any other file (another WSA version) stops
# with an error, so that a new package is looked at before it ships.
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python3 -I leaves it out
import asmpatch  # noqa: E402

# The new code is in asm/gfxstream-x64.S and asm/gfxstream-arm64.S. Here: the original bytes at
# each address it goes to (the beginning of the log block for 1).
CODE_X64 = {
    0x22CD5: "498b0e8b4910894810",                                                                 # 4
    0x5641C: "b904000000",                                                                         # 8
    0x56426: "c70000000000",                                                                       # 8
    0x7A0CB: "488b7e0848c7460800000000",                                                           # 10
    0x7A2C1: "488b76084885f6741c4889f1e8ced60e004889f14883c4285b5f5e415e415f5de912903a00",         # 10
    0x108760: "4c89e1e8884e0b0041807d59000f95c120c83c010f85f6feffff41807d5a000f85ebfeffffeb89",    # 4
    0x161CE6: "0f848c010000",                                                                      # 9
    0x170D44: "488b0555aa2c008338000f84200100004889ce",                                            # 1
    0x17B905: "488b056c2d4a00b9e10d0000ba0028000041b800260000ff15ee264d00",                        # 7
    0x1851CE: "803800743580780100752f488b5808",                                                    # 7
    0x1C95E0: "4883ec388b41080b410c754d8b41200b4124757939512c750cb001443941300f84a1000000b90200",  # 4
    0x21AD9F: "488b85880f000048898570100000b930000000e8058520004889c148c785b00f000000000000488d",  # 8
    0x2DEFAF: "837808010f85d80000004889c7c680a30100000080b8a4010000000f84ac000000",                # 5
    0x3E3C6A: "488b0587c62300b9e10d000031d2",                                                      # 6
}
CODE_ARM64 = {
    0x502D0: "80008052",                                                            # 8
    0x502DC: "1f0000b9",                                                            # 8
    0x75E94: "740640f9",                                                            # 10
    0x7608C: "730640f9530100b4e00313aa02620394e00313aafdfb43a9f91b40f9",            # 10
    0x148CE0: "20100054",                                                            # 9
    0x161830: "884f43f9490340f9ef0308aa20013fd620bc815201008552",                    # 7
    0x16BC5C: "09014039a9020034",                                                    # 7
    0x2101D4: "68de40f9682a01f900068052381a08940819009009811391",                    # 8
    0x2BE090: "080840b91f05007181080054f40300aa089046391f8c0639080a0034e00314aa",    # 5
    0x3DE678: "c8f640f9ef0308aa20013fd620bc8152e1031f2a",                            # 6
}


def code(source, target, originals):
    new = dict(asmpatch.assemble(source, target))
    if new.keys() != originals.keys():
        raise ValueError(f"{source} does not patch the addresses listed here")
    return [(rva, bytes.fromhex(originals[rva]), new[rva]) for rva in new]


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


# SHA-256 of Microsoft's file -> (architecture, SHA-256 after the patch, function for [(RVA, original bytes, new bytes)])
KNOWN = {
    # x64, MicrosoftCorporationII.WindowsSubsystemForAndroid 2407.40000.4.0
    "27714f31b4771a375fbf98e70e9018c207229c19630a44171e073865ab512778": (
        "x64",
        "be6f8df3a84d5cabf645cab53bf05a4453079a34f46474738b4a006a7943b457",
        lambda: code("gfxstream-x64.S", "x86_64", CODE_X64) + [no_async_qsri(0x451916)]
        + etc2_rgba8_groups([(0x523C6C, 0x525F5C, 254, 121), (0x52BDF4, 0x52E0D4, 251, 118), (0x533F54, 0x536230, 251, 118)]),
    ),
    # ARM64, the same version
    "5fbf290bccaf0c75e541e3a36c57e25ea0aed4bdbdb2c20d713e8e0fd8951ff1": (
        "ARM64",
        "13695d389078b25533ac9fd8b9b3cadfc134d247a81d0214f62e6ce96a4c65a5",
        lambda: code("gfxstream-arm64.S", "aarch64", CODE_ARM64) + [no_async_qsri(0x4434A8)]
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
    result = patched(data, patches())
    after = hashlib.sha256(result).hexdigest()
    if after != expected:
        print(f"gfxstream: unexpected result {after}", file=sys.stderr)
        return 1
    open(path, "wb").write(result)
    fixes = "decoders freed on close, ETC2 RGBA8 decoded whole, no async QSRI, ASTC decoded on the CPU where it can, shared programs, multisampled windows, buffers freed on close, killed Vulkan apps, ASTC in OpenGL ES, no hang on exit" if arch == "x64" \
        else "ETC2 RGBA8 decoded whole, no async QSRI, shared programs, multisampled windows, buffers freed on close, killed Vulkan apps, ASTC in OpenGL ES, no hang on exit"
    print(f"gfxstream: {path} patched ({arch}: {fixes})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
