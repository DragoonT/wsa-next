#!/usr/bin/env python3
"""Reject a stale or mismatched vendor library before packaging.

    check-soft-attestation.py <x64|arm64> <libsoft_attestation_cert.so>
"""

from hashlib import sha256
from pathlib import Path
import struct
import sys


# SHA-256 of the DER arrays in AOSP system/keymaster contexts/soft_attestation_cert.cpp.
# EC comes from f9007833c668b90f0c0f9b78808788cb86275113. RSA stays at android-15.0.0_r36.
# Both signing keys are public software fixtures shared by every build.
FIXTURES = {
    "EC key": (121, "547bc637a6b741ec2d5866e8b7ebcf152f89ba72605cb7513fb4f04df4c018d5"),
    "EC intermediate": (679, "801dfcfb4ad720c0b7c20d3be300935617843a2c20a306ae775bbb958c46500a"),
    "EC root": (670, "73b59654132f0d1c496b70bd1929d0f4d7c95ea7ac83285048a7061b3a0dff31"),
    "RSA key": (609, "1767629a191c188260adc269148400fe1f13ad712371f52710ed8bfe075cba0f"),
    "RSA intermediate": (698, "2d124b566d625cf3f560ffc233f46221b788f0ab0e2da2f781cc405e9a9d7369"),
    "RSA root": (683, "4e42730efd521b21d77b109b7532a0b664ddfefc73e129111936200c5e58cce0"),
}


MACHINES = {"x64": 62, "arm64": 183}  # EM_X86_64, EM_AARCH64


def check(arch, data):
    # ELF64, little endian, ET_DYN.
    if data[:7] != b"\x7fELF\x02\x01\x01" or data[16:20] != struct.pack("<HH", 3, MACHINES[arch]):
        raise ValueError(f"expected a shared object for {arch}")
    if b"libc++_shared.so\0" in data:
        raise ValueError("the NDK app runtime is unavailable to the vendor service")
    for name, (size, expected) in FIXTURES.items():
        # The compiler can arrange the arrays in any order, at different offsets.
        header = b"\x30" + (bytes([size - 2]) if size < 130 else struct.pack(">BH", 0x82, size - 4))
        pos = data.find(header)
        while pos >= 0 and sha256(data[pos:pos + size]).hexdigest() != expected:
            pos = data.find(header, pos + 1)
        if pos < 0:
            raise ValueError(f"expected AOSP {name} missing")


if __name__ == "__main__":
    try:
        check(sys.argv[1], Path(sys.argv[2]).read_bytes())
    except (OSError, ValueError) as error:
        sys.exit(f"vendor: libsoft_attestation_cert.so: {error}")
