#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare x86-64 PREL32 exports of the installed ELF to BASIC_MODVERSIONS modules."""

import struct
import sys
from pathlib import Path


def sections(path):
    data = Path(path).read_bytes()
    if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 62:
        raise ValueError("expected x86-64 ELF, little endian")
    (off,) = struct.unpack_from("<Q", data, 40)
    size, count, names = struct.unpack_from("<HHH", data, 58)
    headers = [struct.unpack_from("<IIQQQQIIQQ", data, off + i * size) for i in range(count)]
    base = headers[names][4]
    return {
        data[base + h[0] : data.index(0, base + h[0])].decode(): (h[3], data[h[4] : h[4] + h[5]])
        for h in headers
        if h[1] != 8
    }


def exports(elf):
    strings, names = elf["__ksymtab_strings"]
    result = {}
    for suffix in ("", "_gpl"):
        addr, syms = elf["__ksymtab" + suffix]
        crcs = elf["__kcrctab" + suffix][1]
        if len(syms) != len(crcs) * 3:
            raise ValueError("unexpected export table layout")
        for i, (crc,) in enumerate(struct.iter_unpack("<I", crcs)):
            field = i * 12 + 4
            pos = addr + field + struct.unpack_from("<i", syms, field)[0] - strings
            if not 0 <= pos < len(names):
                raise ValueError("bad name offset")
            name = names[pos : names.index(0, pos)].decode()
            result[name] = crc
    return result


def check(kernel, core, vhci, symvers):
    image = sections(kernel)
    available = exports(image)
    print("Installed kernel exports:", len(available))
    rodata = image[".rodata"][1]
    if not any(line.startswith(b"Linux version 6.18.64.1+ ") and
               b"#9 SMP PREEMPT_DYNAMIC Mon Dec  7 01:40:42 CET 2026" in line
               for line in rodata.split(b"\0")):
        raise ValueError("wrong installed kernel")
    for module in (core, vhci):
        elf = sections(module)
        meta = elf[".modinfo"][1].split(b"\0")
        expected = b"name=usbip_core" if module == core else b"name=vhci_hcd"
        if expected not in meta:
            raise ValueError("unexpected kernel module")
        magic = next(m for m in meta if m.startswith(b"vermagic=")).decode()
        if magic.split() != ["vermagic=6.18.64.1+", "SMP", "preempt", "mod_unload", "modversions"]:
            raise ValueError(magic)
        versions = dict(
            (name.split(b"\0")[0].decode(), crc)
            for crc, name in struct.iter_unpack("<Q56s", elf["__versions"][1])
        )
        if "module_layout" not in versions:
            raise ValueError("missing module_layout")
        bad = [name for name, crc in versions.items() if available.get(name) != crc]
        if bad:
            raise ValueError("missing or different CRC: " + ", ".join(bad))
        print(Path(module).name, magic, "matched:", len(versions))
        if module == core:
            for line in Path(symvers).read_text().splitlines():
                crc, name, owner, *_ = line.split()
                if owner == "drivers/usb/usbip/usbip-core":
                    available[name] = int(crc, 16)


if __name__ == "__main__":
    if len(sys.argv) != 5:
        sys.exit("usage: verify.py installed.elf usbip-core.ko vhci-hcd.ko Module.symvers")
    check(*sys.argv[1:])
