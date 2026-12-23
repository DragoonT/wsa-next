#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Fixes two faults of Microsoft's wsldevicehost.dll (WSA 2407, x64 and ARM64) that stop Android's
# picture and network or damage files. Patches the file in place.
#
# The library runs the VM's virtio devices: in WsaClient the graphics card, in a DllHost COM
# surrogate both network cards and the five virtiofs shares (/data/media/0/Windows,
# /data/tombstones, /data/anr, /mnt/shared_tmp, /mnt/shared_mem).
#
# 1. A request that cannot be read ends the DllHost
#
# When the virtiofs worker cannot read the 40-byte FUSE header of a request (the event "[virtiofs]
# Invalid FUSE message, error" at virtiofs\src\virtio.rs), it calls the device's
# notify_corruption callback, completes the request without a reply and goes on with the next one.
# WSA's callback is a closure that calls DebugBreak. No debugger is attached, so the breakpoint
# ends the DllHost, and with it Android's network and every share until WSA starts again: the
# guest's virtio-net transmit queue times out and the network stays gone. Nine crash dumps on one
# machine (2026-12-07 to 2026-12-10) all stop there, with the same stack, after 4 to 337 minutes
# of uptime.
#
# The closure returns at once now. Microsoft's own code then completes the request and the device
# keeps serving, which is what OpenVMM's virtiofs does with a callback that does nothing. Only
# this closure is changed: it is the notify_corruption of the virtiofs devices (both of its
# vtables follow the name "hdv::virtiofs"); the network devices do not use it.
#
# 2. The devices look at memory Android no longer uses
#
# A device reads and writes guest memory through windows (HdvCreateGuestMemoryAperture). The first
# one of a process covers 64 MB from the first ring on, the others exactly the pages of a request.
# Up to 128 of them are kept after use, for the next request at the same address.
#
# Android gives free memory back to Windows (free page reporting, blocks of 128 KB and more). When
# it uses such a block again, the guest gets new pages, but a window from before keeps showing the
# old ones, for as long as it exists. The next request in that block then reads what was there
# before, or its data goes into pages nobody looks at:
#
#   - a descriptor table read that way is garbage: the queue reports an error, its worker ends and
#     the device never answers again. With the graphics card Android's picture stands still, with
#     a network card the network is gone. It is also a way to the unreadable header in 1;
#   - file data read or written that way is wrong, and nobody notices. On a share, after 3 GB of
#     memory were used and freed twice, up to 816 of 4096 pages of a new file were wrong.
#
# Measured on T14 on 2026-12-23: guest pages that carry their own address and a round number, read
# through the host's windows. After a reuse 3280 of 3470 pages in the DllHost's windows and 512 of
# 621 in WsaClient's showed the round before, always whole blocks of 128 KB; without page
# reporting none did.
#
# A window that lives only as long as its request cannot go stale, because a block with a page in
# use is never reported. So the cache keeps no unused windows any more: its capacity is 0 instead
# of 128 (the only call to its constructor). Alone, that costs speed, as every packet and every
# file block then needs a window of its own (network about 20 MB/s instead of 105). That is why
# the big window stays: Microsoft's code makes none when the capacity is 0, and that check goes.
# The rings of a device are mapped as long as it runs, and they hold the big window.
#
# The big window is right as long as nothing in it is reported to Windows. WSA-Next's kernel sees
# to that (drivers/virtio/virtio_hv_pool.c, patch 0007): all rings and buffers live in one piece
# of memory that is never reported, and neither is the rest of what the window can cover. With both
# parts together a request needs no new window at all, and the devices are faster than with
# Microsoft's cache: files 400 to 600 MB/s instead of 85 to 90, a round trip to the graphics card
# 100 instead of 160 microseconds.
#
# Usage: patch-wsldevicehost.py <wsldevicehost.dll>
# A file this script already patched is left as it is; any other file (another WSA version) stops
# with an error, so that a new package is looked at before it ships.
import hashlib
import struct
import sys

import asmpatch

# The new code is in asm/wsldevicehost-x64.S and asm/wsldevicehost-arm64.S. Here: the original
# bytes at each address it goes to.
CODE_X64 = {
    0x1FFC4: "ba80000000",      # mov edx, 0x80
    0x21B0F: "0f84e4000000",    # je 0x21bf9
    0x2BB40: "554889e55d",      # push rbp / mov rbp, rsp / pop rbp (jmp DebugBreak)
}
CODE_ARM64 = {
    0x218E4: "00108052",        # mov w0, #0x80
    0x2350C: "680700b4",        # cbz x8, 0x235f8
    0x2D2E0: "fd7bbfa9",        # stp x29, x30, [sp, #-16]! (b DebugBreak)
    0x30620: "fd7bbfa9",
}


def code(source, target, originals):
    new = dict(asmpatch.assemble(source, target))
    if new.keys() != originals.keys():
        raise ValueError(f"{source} does not patch the addresses listed here")
    return [(rva, bytes.fromhex(originals[rva]), new[rva]) for rva in new]


# SHA-256 of Microsoft's file -> (architecture, SHA-256 after the patch, its patches)
KNOWN = {
    # x64, MicrosoftCorporationII.WindowsSubsystemForAndroid 2407.40000.4.0
    "baff0e2654817db224e00268e1b2e637871901678fcedadfb79b164ce0462544": (
        "x64",
        "53e1b046751567975c9c5b3cb41355c210e529c953b1c44226360f8c95eedfab",
        lambda: code("wsldevicehost-x64.S", "x86_64", CODE_X64),
    ),
    # ARM64, the same version
    "72447f6cdbde34e9f9767ed45aa78c2d3d6f5d0b4089e4389c73c5cf68d86cc4": (
        "ARM64",
        "a6ad46139e6ae1f57ece680f9d5e4581939f54abc54aee3603e53fd742de2c72",
        lambda: code("wsldevicehost-arm64.S", "aarch64", CODE_ARM64),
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
    for rva, before, new in patches:
        offset = file_offset(out, rva)
        if out[offset:offset + len(before)] != before:
            raise ValueError(f"unexpected bytes at RVA {rva:#x}")
        out[offset:offset + len(new)] = new
    return bytes(out)


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: patch-wsldevicehost.py <wsldevicehost.dll>", file=sys.stderr)
        return 2
    path = sys.argv[1]
    data = open(path, "rb").read()
    digest = hashlib.sha256(data).hexdigest()
    if digest in {after for _, after, _ in KNOWN.values()}:
        print(f"wsldevicehost: {path} is already patched")
        return 0
    if digest not in KNOWN:
        print(f"wsldevicehost: {path} ({digest}) is not a known WSA 2407 file; look at it before it ships", file=sys.stderr)
        return 1
    arch, expected, patches = KNOWN[digest]
    result = patched(data, patches())
    after = hashlib.sha256(result).hexdigest()
    if after != expected:
        print(f"wsldevicehost: unexpected result {after}", file=sys.stderr)
        return 1
    open(path, "wb").write(result)
    print(f"wsldevicehost: {path} patched ({arch}: no stale windows into guest memory, virtiofs corruption no longer ends the device host)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
