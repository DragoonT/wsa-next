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


def rel8(next_ip, dest):
    return struct.pack("<b", dest - next_ip)


def rel32(next_ip, dest):
    return struct.pack("<i", dest - next_ip)


class Patch:
    def __init__(self, blocks, va, original, name):
        self.va = va
        self.original = original
        self.name = name
        self.code = bytearray()
        self.labels = {}
        self.branches = []
        blocks.append(self)

    def label(self, name):
        if name in self.labels:
            raise ValueError(f"duplicate label: {name}")
        self.labels[name] = self.va + len(self.code)

    def emit(self, hex_bytes):
        self.code.extend(bytes.fromhex(hex_bytes))

    def rel(self, op, label, width=4):
        self.emit(op)
        self.branches.append((len(self.code), label, width))
        self.code.extend(b"\0" * width)

    def nops(self, count):
        self.code.extend(b"\x90" * count)

    def pad_to(self, va, fill=0xCC):
        count = va - self.va - len(self.code)
        if count < 0:
            raise ValueError(f"{self.name}: code runs past {va:#x} by {-count} bytes")
        self.code.extend(bytes([fill]) * count)

    def finish(self):
        if len(self.code) != len(self.original):
            raise ValueError(f"{self.name}: expected {len(self.original)} bytes, emitted {len(self.code)}")


def apply(original, blocks, labels):
    labels = dict(labels)
    for block in blocks:
        for name, va in block.labels.items():
            if name in labels and labels[name] != va:
                raise ValueError(f"{name}: conflicting addresses")
            labels[name] = va
    patched = bytearray(original)
    occupied = set()
    for block in blocks:
        block.finish()
        offset = text_file_offset(original, block.va, len(block.original))
        span = range(offset, offset + len(block.original))
        if occupied.intersection(span):
            raise ValueError(f"overlapping patch: {block.name}")
        occupied.update(span)
        expect(original, offset, block.original, block.name)
        for pos, target, width in block.branches:
            encode = rel8 if width == 1 else rel32
            block.code[pos:pos + width] = encode(block.va + pos + width, labels[target])
        patched[offset:offset + len(block.code)] = block.code
    return bytes(patched)


def assemble(original):
    data = []

    a = Patch(data, 0xed51, b"\xcc" * (0xf000 - 0xed51), "HEVC_STUBS")
    # Unused splice in #187; reserve this space without putting instructions there.
    a.label("RESOLVE_LIBUI")
    a.emit("85 c0")                                           # test eax,eax; incRef
    a.rel("0f 84", "RESOLVE_FAIL")                            # jz no anchor
    a.emit("81 78 15 6a 7a 01 00")                            # cmp dword [eax+0x15],0x17a6a; system PIC thunk
    a.rel("0f 84", "RESOLVE_SYSTEM")                          # je system libui
    a.rel("e9", "RESOLVE_VNDK")                               # jmp check VNDK libui
    a.label("NATIVE_CHROMA_ROW")
    # Use the mapper chroma stride if available.
    a.emit("8b 4d 0c")                                        # mov    ecx,DWORD PTR [ebp+0xc]
    a.emit("8b 49 50")                                        # mov    ecx,DWORD PTR [ecx+0x50]
    a.emit("85 c9")                                           # test   ecx,ecx
    a.rel("75", "CHROMA_ROW_OFFSET", 1)                       # jne CHROMA_ROW_OFFSET
    a.emit("8b 4c 24 18")                                     # mov    ecx,DWORD PTR [esp+0x18]
    a.emit("d1 e9")                                           # shr    ecx,1
    a.label("CHROMA_ROW_OFFSET")
    a.emit("0f af cf")                                        # imul   ecx,edi
    a.emit("31 db")                                           # xor    ebx,ebx
    a.rel("e9", "CHROMA_ROW_RESUME", 4)                       # jmp CHROMA_ROW_RESUME
    a.label("ON_USE_NATIVE_BUFFER")
    # Enter the buffer metadata hook.
    a.rel("e9", "READ_NATIVE_LAYOUT", 4)                      # jmp READ_NATIVE_LAYOUT
    a.label("NATIVE_PLANE_BASE")
    a.emit("50")                                              # push eax; keep source plane
    a.emit("8b 45 0c")                                        # mov eax,[ebp+0xc]; already used at the hook
    a.emit("83 78 54 01")                                     # cmp dword [eax+0x54],1; valid metadata?
    a.rel("75", "PLANE_OFFSETS_FALLBACK", 1)                  # jne use the original offsets
    a.emit("8b 48 48")                                        # mov ecx,[eax+0x48]; mapped Cb offset
    a.emit("8b 58 4c")                                        # mov ebx,[eax+0x4c]; mapped Cr offset
    a.rel("eb", "PLANE_OFFSETS_STORE", 1)                     # jmp apply the offsets
    a.label("PLANE_OFFSETS_FALLBACK")
    a.emit("89 f9")                                           # mov ecx,edi; original Cb offset
    a.label("PLANE_OFFSETS_STORE")
    a.emit("01 d1")                                           # add ecx,edx; Cb relative to Y
    a.emit("01 d3")                                           # add ebx,edx; Cr relative to Y
    a.emit("89 4c 24 20")                                     # mov [esp+0x20],ecx
    a.emit("89 5c 24 24")                                     # mov [esp+0x24],ebx
    a.emit("58")                                              # pop eax; restore source plane
    a.emit("31 ff")                                           # xor edi,edi; first chroma row
    a.emit("89 44 24 14")                                     # mov [esp+0x14],eax
    a.rel("e9", "NATIVE_PLANES_RESUME")                       # jmp original copy loop
    a.label("NATIVE_LUMA_STRIDE")
    a.emit("89 44 24 18")                                     # mov [esp+0x18],eax; original stride
    a.emit("8b 4d 0c")                                        # mov ecx,[ebp+0xc]; OMX header
    a.emit("8b 49 58")                                        # mov ecx,[ecx+0x58]; validated packed geometry
    a.emit("85 c9")                                           # test ecx,ecx
    a.rel("74", "NATIVE_LUMA_READY", 1)                       # jz original layout
    a.emit("0f b7 d1")                                        # movzx edx,cx; native stride
    a.emit("3b 56 54")                                        # cmp edx,[esi+0x54]; coded width
    a.rel("0f 82", "NATIVE_COPY_DONE")                        # jb old buffer no longer fits
    a.emit("c1 e9 10")                                        # shr ecx,16; native height
    a.emit("3b 4e 58")                                        # cmp ecx,[esi+0x58]; coded height
    a.rel("0f 82", "NATIVE_COPY_DONE")                        # jb old buffer no longer fits
    a.emit("89 54 24 18")                                     # mov [esp+0x18],edx; mapper row stride
    a.label("NATIVE_LUMA_READY")
    a.emit("83 7e 58 00")                                     # cmp dword [esi+0x58],0; replay original branch
    a.rel("0f 84", "NATIVE_Y_DONE")                           # je no luma rows
    a.rel("e9", "NATIVE_COPY_Y_LOOP")                        # jmp original luma copy
    a.label("NATIVE_SLICE_HEIGHT")
    # Use the native buffer height to find the start of chroma.
    a.emit("89 c1")                                           # mov    ecx,eax
    a.emit("8b 55 0c")                                        # mov    edx,DWORD PTR [ebp+0xc]
    a.emit("85 d2")                                           # test   edx,edx
    a.rel("74", "NATIVE_SLICE_READY", 1)                      # je NATIVE_SLICE_READY
    a.emit("8b 52 58")                                        # mov    edx,DWORD PTR [edx+0x58]
    a.emit("85 d2")                                           # test   edx,edx
    a.rel("74", "NATIVE_SLICE_READY", 1)                      # je NATIVE_SLICE_READY
    a.emit("50")                                              # push   eax
    a.emit("89 d0")                                           # mov    eax,edx
    a.emit("c1 e8 10")                                        # shr    eax,0x10
    a.emit("81 e2 ff ff 00 00")                               # and    edx,0xffff
    a.emit("39 c8")                                           # cmp    eax,ecx
    a.rel("72", "NATIVE_SLICE_POP", 1)                        # jb NATIVE_SLICE_POP
    a.emit("3d 00 10 00 00")                                  # cmp    eax,0x1000
    a.rel("77", "NATIVE_SLICE_POP", 1)                        # ja NATIVE_SLICE_POP
    a.emit("a8 01")                                           # test   al,0x1
    a.rel("75", "NATIVE_SLICE_POP", 1)                        # jne NATIVE_SLICE_POP
    a.emit("83 fa 10")                                        # cmp    edx,0x10
    a.rel("72", "NATIVE_SLICE_POP", 1)                        # jb NATIVE_SLICE_POP
    a.emit("f6 c2 01")                                        # test   dl,0x1
    a.rel("75", "NATIVE_SLICE_POP", 1)                        # jne NATIVE_SLICE_POP
    a.emit("89 c1")                                           # mov    ecx,eax
    a.label("NATIVE_SLICE_POP")
    a.emit("58")                                              # pop    eax
    a.label("NATIVE_SLICE_READY")
    a.emit("8b 44 24 18")                                     # mov    eax,DWORD PTR [esp+0x18]
    a.emit("f7 e1")                                           # mul    ecx
    a.rel("0f 80", "COPY_ARITHMETIC_ERROR", 4)                # jo COPY_ARITHMETIC_ERROR
    a.rel("e9", "NATIVE_SLICE_RESUME", 4)                     # jmp NATIVE_SLICE_RESUME
    a.label("READ_NATIVE_LAYOUT")
    a.emit("8b 10")                                           # mov edx,[eax]; OMX header
    a.emit("85 d2")                                           # test edx,edx
    a.rel("0f 84", "RESUME_BUFFER_REGISTRATION")              # jz no buffer
    a.emit("51")                                              # push ecx; keep decoder this
    a.emit("53")                                              # push ebx; keep GOT
    a.emit("57")                                              # push edi; keep original list head
    a.emit("89 d6")                                           # mov esi,edx; preserve the header across calls
    a.emit("8b 4d 10")                                        # mov ecx,[ebp+0x10]; OMX extension parameters
    a.emit("8b 49 14")                                        # mov ecx,[ecx+0x14]; reference to sp<ANativeWindowBuffer>
    a.emit("85 c9")                                           # test ecx,ecx
    a.rel("74", "LAYOUT_EXIT", 1)                             # jz no strong pointer
    a.emit("8b 09")                                           # mov ecx,[ecx]; ANativeWindowBuffer, passed by OMXNode
    a.emit("85 c9")                                           # test ecx,ecx
    a.rel("74", "LAYOUT_EXIT", 1)                             # jz no native buffer
    a.emit("81 39 72 66 62 5f")                               # cmp dword [ecx],'_bfr'
    a.rel("75", "LAYOUT_EXIT", 1)                             # jne wrong magic
    a.emit("83 79 04 60")                                     # cmp dword [ecx+4],0x60; i386 buffer ABI
    a.rel("75", "LAYOUT_EXIT", 1)                             # jne wrong ABI
    a.emit("8b 41 28")                                        # mov eax,[ecx+0x28]; native row stride
    a.emit("8b 59 24")                                        # mov ebx,[ecx+0x24]; native buffer height
    a.emit("3b 41 20")                                        # cmp eax,[ecx+0x20]; stride must cover width
    a.rel("72", "LAYOUT_EXIT", 1)                             # jb does not fit
    a.emit("3d 00 10 00 00")                                  # cmp eax,4096
    a.rel("77", "LAYOUT_EXIT", 1)                             # ja unsupported pitch
    a.emit("81 fb 00 10 00 00")                               # cmp ebx,4096
    a.rel("77", "LAYOUT_EXIT", 1)                             # ja unsupported height
    a.emit("c1 e3 10")                                        # shl ebx,16
    a.emit("09 d8")                                           # or eax,ebx
    a.emit("89 46 58")                                        # mov [esi+0x58],eax; do not reuse OMX nTickCount
    a.rel("eb", "LAYOUT_CALL", 1)                             # jmp query mapped planes
    a.label("LAYOUT_EXIT")
    a.emit("83 7e 54 01")                                     # cmp dword [esi+0x54],1
    a.rel("74", "LAYOUT_RESTORE", 1)                          # je keep verified geometry
    a.emit("c7 46 58 00 00 00 00")                            # mov dword [esi+0x58],0; keep original copy geometry
    a.label("LAYOUT_RESTORE")
    a.emit("89 f2")                                           # mov edx,esi; restore live header
    a.emit("5f")                                              # pop edi
    a.emit("5b")                                              # pop ebx
    a.emit("59")                                              # pop ecx
    a.label("RESUME_BUFFER_REGISTRATION")
    a.emit("85 ff")                                           # test edi,edi; replay original list branch
    a.rel("0f 84", "REGISTER_WITHOUT_LIST")                   # je empty list
    a.rel("e9", "REGISTER_WITH_LIST")                         # jmp existing list
    a.label("LAYOUT_CALL")
    a.emit("8b 41 18")                                        # mov eax,[ecx+0x18]; ANativeWindowBuffer.common.incRef
    a.rel("e8", "RESOLVE_LIBUI")                              # call checked ABI selector
    a.emit("85 c0")                                           # test eax,eax
    a.rel("74", "LAYOUT_EXIT", 1)                             # jz unknown libui; never call it
    a.emit("83 ec 48")                                        # sub esp,0x48; 0x38 result, unlock ptr and alignment
    a.emit("89 54 24 38")                                     # mov [esp+0x38],edx; verified unlock address
    a.emit("8d 59 f8")                                        # lea ebx,[ecx-8]; GraphicBuffer this
    a.emit("89 e7")                                           # mov edi,esp; aligned result storage
    a.emit("57")                                              # push edi; android_ycbcr*
    a.emit("6a 33")                                           # push 0x33; SW_READ_OFTEN | SW_WRITE_OFTEN
    a.emit("53")                                              # push ebx; this, aligned i386 call
    a.emit("ff d0")                                           # call eax; GraphicBuffer::lockYCbCr
    a.emit("83 c4 0c")                                        # add esp,12
    a.emit("85 c0")                                           # test eax,eax
    a.rel("0f 85", "LAYOUT_RELEASE_STACK")                    # jnz lock failed; no unlock
    a.emit("83 7f 14 01")                                     # cmp dword [edi+0x14],1; chroma_step
    a.rel("0f 85", "LAYOUT_UNLOCK")                           # jne not planar 8-bit
    a.emit("8b 07")                                           # mov eax,[edi]; Y pointer
    a.emit("85 c0")                                           # test eax,eax
    a.rel("0f 84", "LAYOUT_UNLOCK")                           # jz no Y plane
    # The mapper contract supplies the full planes for this width and height.
    # Require byte-planar output, a matching Y pitch, and Cb and Cr large enough
    # for half-width rows. Do not use partial metadata or negative plane offsets.
    a.emit("0f b7 56 58")                                     # movzx edx,word [esi+0x58]; buffer stride
    a.emit("3b 57 0c")                                        # cmp edx,[edi+0xc]; mapped Y stride
    a.rel("75", "LAYOUT_UNLOCK", 1)                           # jne inconsistent Y strides
    a.emit("8b 4f 10")                                        # mov ecx,[edi+0x10]; C pitch
    a.emit("81 f9 00 10 00 00")                               # cmp ecx,4096; conservative pitch limit
    a.rel("77", "LAYOUT_UNLOCK", 1)                           # ja unsupported pitch
    a.emit("01 c9")                                           # add ecx,ecx; twice C pitch
    a.emit("39 d1")                                           # cmp ecx,edx; at least one half-width row
    a.rel("72", "LAYOUT_UNLOCK", 1)                           # jb short chroma row
    a.emit("8b 4f 04")                                        # mov ecx,[edi+4]; Cb address
    a.emit("29 c1")                                           # sub ecx,eax; Cb - Y
    a.rel("76", "LAYOUT_UNLOCK", 1)                           # jbe Cb is absent or precedes Y
    a.emit("81 f9 00 00 00 02")                               # cmp ecx,32 MiB; reject outliers
    a.rel("73", "LAYOUT_UNLOCK", 1)                           # jae unsupported layout
    a.emit("8b 57 08")                                        # mov edx,[edi+8]; Cr address
    a.emit("29 c2")                                           # sub edx,eax; Cr - Y
    a.rel("76", "LAYOUT_UNLOCK", 1)                           # jbe Cr is absent or precedes Y
    a.emit("81 fa 00 00 00 02")                               # cmp edx,32 MiB
    a.rel("73", "LAYOUT_UNLOCK", 1)                           # jae unsupported layout
    # Require both chroma planes to follow all Y rows and not overlap, even
    # when the allocator uses padded pitches. The mapper owns the buffer bounds.
    a.emit("0f b7 46 5a")                                     # movzx eax,word [esi+0x5a]; native height
    a.emit("0f af 47 0c")                                     # imul eax,[edi+0xc]; complete luma extent
    a.emit("39 c1")                                           # cmp ecx,eax; Cb offset >= Y extent
    a.rel("72", "LAYOUT_UNLOCK", 1)                           # jb plane overlaps luma
    a.emit("39 c2")                                           # cmp edx,eax; Cr offset >= Y extent
    a.rel("72", "LAYOUT_UNLOCK", 1)                           # jb plane overlaps luma
    a.emit("0f b7 46 5a")                                     # movzx eax,word [esi+0x5a]; native height
    a.emit("40")                                              # inc eax
    a.emit("d1 e8")                                           # shr eax,1; ceil(height/2)
    a.emit("0f af 47 10")                                     # imul eax,[edi+0x10]; chroma plane extent
    a.emit("51")                                              # push ecx; keep Cb offset
    a.emit("29 d1")                                           # sub ecx,edx; signed separation
    a.rel("73", "CHROMA_SEPARATION", 1)                      # jae Cb is after Cr
    a.emit("f7 d9")                                           # neg ecx; Cr is after Cb
    a.label("CHROMA_SEPARATION")
    a.emit("39 c1")                                           # cmp ecx,eax; separation >= one chroma plane
    a.emit("59")                                              # pop ecx; original Cb offset
    a.rel("72", "LAYOUT_UNLOCK", 1)                           # jb overlapping chroma planes
    a.emit("89 4e 48")                                        # mov [esi+0x48],ecx; Cb offset
    a.emit("89 56 4c")                                        # mov [esi+0x4c],edx; Cr offset
    a.emit("8b 4f 10")                                        # mov ecx,[edi+0x10]; verified C pitch
    a.emit("89 4e 50")                                        # mov [esi+0x50],ecx
    a.emit("c6 46 54 01")                                     # mov byte [esi+0x54],1; publish all fields together
    a.label("LAYOUT_UNLOCK")
    a.emit("8b 47 38")                                        # mov eax,[edi+0x38]; checked unlock address
    a.emit("83 ec 08")                                        # sub esp,8; align the next call
    a.emit("53")                                              # push ebx; this
    a.emit("ff d0")                                           # call eax; GraphicBuffer::unlock
    a.emit("83 c4 0c")                                        # add esp,12
    a.label("LAYOUT_RELEASE_STACK")
    a.emit("83 c4 48")                                        # add esp,0x48
    a.rel("e9", "LAYOUT_EXIT")                                # jmp restore registers
    a.label("CHROMA_ROW_RESUME")
    a.emit("8b 44 24 20")                                     # mov eax,[esp+0x20]; Cr base
    a.rel("e9", "NATIVE_CHROMA_ROW_RESUME")                    # jmp original plane row loop
    a.label("RESOLVE_VNDK")
    a.emit("81 78 15 5e 4a 01 00")                            # cmp dword [eax+0x15],0x14a5e; VNDK 33 thunk
    a.rel("75", "RESOLVE_FAIL", 1)                            # jne unknown library
    a.emit("8d 90 d0 f4 ff ff")                               # lea edx,[eax-0xb30]; v33 unlock
    a.emit("2d 70 0c 00 00")                                  # sub eax,0xc70; v33 lockYCbCr
    a.emit("c3")                                              # ret
    a.label("RESOLVE_SYSTEM")
    a.emit("8d 90 d0 f6 fd ff")                               # lea edx,[eax-0x20930]; system unlock
    a.emit("2d 00 10 00 00")                                  # sub eax,0x1000; system lockYCbCr
    a.emit("c3")                                              # ret
    a.label("RESOLVE_FAIL")
    a.emit("31 c0")                                           # xor eax,eax
    a.emit("c3")                                              # ret; neither pinned libui matches
    a.label("INIT_HEADER_FIELDS")
    a.emit("0f 11 40 2c")                                     # movups [eax+0x2c],xmm0; original
    a.emit("0f 11 40 1c")                                     # movups [eax+0x1c],xmm0; original
    a.emit("0f 11 40 48")                                     # movups [eax+0x48],xmm0; offsets and validity
    a.emit("0f 11 40 50")                                     # movups [eax+0x50],xmm0; pitch, geometry and padding
    a.rel("e9", "INIT_HEADER_RESUME")                        # jmp original constructor
    a.pad_to(0xf000)
    a.finish()
    a = Patch(data, 0x10fff, bytes.fromhex("0f47c8"), "PORT_WIDTH")
    a.label("PORT_WIDTH")
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x11039, bytes.fromhex("0f47c8"), "PORT_HEIGHT")
    a.label("PORT_HEIGHT")
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x123b0, bytes.fromhex("5589e583e4fc8b450831c98078490074038b484c8b405439c10f47c189ec5dc3"), "GET_CODED_WIDTH")
    a.label("GET_CODED_WIDTH")
    # Return coded width, not the adaptive allocation limit.
    a.emit("8b 44 24 04")                                     # mov    eax,DWORD PTR [esp+0x4]
    a.emit("31 c9")                                           # xor    ecx,ecx
    a.emit("80 78 49 00")                                     # cmp    BYTE PTR [eax+0x49],0x0
    a.rel("74", "WIDTH_CODED_VALUE", 1)                       # je WIDTH_CODED_VALUE
    a.emit("8b 48 4c")                                        # mov    ecx,DWORD PTR [eax+0x4c]
    a.label("WIDTH_CODED_VALUE")
    a.emit("8b 40 54")                                        # mov    eax,DWORD PTR [eax+0x54]
    a.emit("39 c1")                                           # cmp    ecx,eax
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("c3")                                              # ret
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x123e9, bytes.fromhex("0f47c1"), "GET_CODED_HEIGHT")
    a.label("GET_CODED_HEIGHT")
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x1254d, bytes.fromhex("20c1"), "ALLOW_RECONFIGURE_ADAPTIVE")
    a.label("ALLOW_RECONFIGURE_ADAPTIVE")
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x16e10, bytes.fromhex("6a48"), "HEADER_ALLOCATION")
    a.label("HEADER_ALLOCATION")
    # Give the private buffer metadata room without changing OMX nSize.
    a.emit("6a 60")                                           # push   0x60
    a.finish()

    a = Patch(data, 0x16e4f, bytes.fromhex("0f11402c0f11401c"), "INIT_HEADER_HOOK")
    a.rel("e9", "INIT_HEADER_FIELDS")                        # jmp zero the private extension
    a.nops(3)
    a.finish()

    a = Patch(data, 0x192e4, bytes.fromhex("8b1085ff0f8499000000"), "USE_NATIVE_BUFFER_HOOK")
    a.label("USE_NATIVE_BUFFER_HOOK")
    a.rel("e9", "ON_USE_NATIVE_BUFFER", 4)                    # jmp ON_USE_NATIVE_BUFFER
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x1b54a, bytes.fromhex("89442418745b"), "NATIVE_LUMA_HOOK")
    a.label("NATIVE_LUMA_HOOK")
    a.rel("e9", "NATIVE_LUMA_STRIDE", 4)                      # jmp NATIVE_LUMA_STRIDE
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x1b5dd, bytes.fromhex("89c18b442418f7e10f8004010000"), "NATIVE_SLICE_HOOK")
    a.label("NATIVE_SLICE_HOOK")
    a.rel("e9", "NATIVE_SLICE_HEIGHT", 4)                     # jmp NATIVE_SLICE_HEIGHT
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x1b62d, bytes.fromhex("01d301fa31ff895c24208954241c89442414"), "NATIVE_PLANES_HOOK")
    a.label("NATIVE_PLANES_HOOK")
    a.rel("e9", "NATIVE_PLANE_BASE", 4)                       # jmp NATIVE_PLANE_BASE
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    a = Patch(data, 0x1b66e, bytes.fromhex("89c131dbc1e91f01c18b442420d1f9"), "NATIVE_CHROMA_ROW_HOOK")
    a.label("NATIVE_CHROMA_ROW_HOOK")
    a.rel("e9", "NATIVE_CHROMA_ROW", 4)                       # jmp NATIVE_CHROMA_ROW
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.emit("90")                                              # nop
    a.finish()

    return apply(original, data, {
    "PORT_WIDTH": 0x10fff,
    "PORT_STRIDE_RESUME": 0x11005,
    "PORT_HEIGHT": 0x11039,
    "GET_CODED_WIDTH": 0x123b0,
    "WIDTH_CODED_VALUE": 0x123bf,
    "GET_CODED_HEIGHT": 0x123e9,
    "ALLOW_RECONFIGURE_ADAPTIVE": 0x1254d,
    "LINEAR_LUMA_HOOK": 0x12aa0,
    "LINEAR_LUMA_RESUME": 0x12aa5,
    "LINEAR_CHROMA_HOOK": 0x12adf,
    "LINEAR_CHROMA_RESUME": 0x12ae6,
    "LINEAR_PLANES_HOOK": 0x12bb5,
    "LINEAR_PLANES_RESUME": 0x12bdf,
    "LINEAR_PLANES_DONE": 0x12c1f,
    "HEADER_ALLOCATION": 0x16e10,
    "USE_NATIVE_BUFFER_HOOK": 0x192e4,
    "REGISTER_WITH_LIST": 0x192ee,
    "REGISTER_WITHOUT_LIST": 0x19387,
    "NATIVE_LUMA_HOOK": 0x1b54a,
    "NATIVE_COPY_Y_LOOP": 0x1b550,
    "NATIVE_Y_DONE": 0x1b5ab,
    "NATIVE_SLICE_HOOK": 0x1b5dd,
    "NATIVE_SLICE_RESUME": 0x1b5eb,
    "NATIVE_FALLBACK_HOOK": 0x1b61f,
    "NATIVE_FALLBACK_RESUME": 0x1b624,
    "NATIVE_PLANES_HOOK": 0x1b62d,
    "NATIVE_PLANES_RESUME": 0x1b63f,
    "NATIVE_CHROMA_ROW_HOOK": 0x1b66e,
    "NATIVE_CHROMA_ROW_RESUME": 0x1b67d,
    "COPY_ARITHMETIC_ERROR": 0x1b6ef,
    "NATIVE_COPY_DONE": 0x1b611,
    "INIT_HEADER_RESUME": 0x16e57,
    })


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

