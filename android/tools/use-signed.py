#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Keeps the Authenticode signatures of the Windows files true while a release is packed.
#
# The patch-*.py scripts change four of Microsoft's files. A signature made before the last change
# no longer matches the file, and such a file is worse than an unsigned one: Windows reports it as
# tampered with (0x80096010) and antivirus programs trust it less (#307). Signing needs Windows and
# the publisher's certificate, packing runs in Linux, so the patched files are signed beforehand and
# this script puts them in the place of the ones patched here:
#
#   use-signed.py <patched file> <signed file>   the signed file must be the patched one and nothing
#                                                else: same Authenticode digest, which leaves out the
#                                                signature, and that digest in its own signature
#   use-signed.py --strip <file>                 without a signed file: a signature that no longer
#                                                matches goes, a good one stays
#   use-signed.py --check <folder>               no .exe or .dll below may carry a signature that
#                                                does not match it
#
# Whether Windows trusts the certificate is not looked at here: only Windows can say.
import hashlib
import struct
import sys
from pathlib import Path

DIGESTS = ("sha256", "sha1", "sha384", "sha512")


class Image:
    """A PE file as Authenticode sees it."""

    def __init__(self, data: bytes):
        pe = struct.unpack_from("<I", data, 0x3C)[0] if len(data) > 0x40 and data[:2] == b"MZ" else 0
        if not pe or data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("not a PE file")
        optional = pe + 24
        magic = struct.unpack_from("<H", data, optional)[0]
        self.data = data
        self.checksum = optional + 64
        self.entry = optional + (112 if magic == 0x20B else 96) + 8 * 4  # the certificate table
        offset, size = struct.unpack_from("<II", data, self.entry)
        if offset and offset + size != len(data):
            raise ValueError("its certificate table is not at the end")
        self.end = offset or len(data)
        self.signature = data[offset:] if offset else b""

    def digest(self, name: str) -> bytes:
        d = self.data
        h = hashlib.new(name)
        for part in (d[:self.checksum], d[self.checksum + 4:self.entry], d[self.entry + 8:self.end]):
            h.update(part)
        if not self.signature:
            h.update(b"\0" * (-self.end % 8))  # a signature starts at a multiple of 8
        return h.digest()

    def stale(self) -> bool:
        """Signed, but for other content: the signature holds the digest of what was signed."""
        return bool(self.signature) and not any(self.digest(name) in self.signature for name in DIGESTS)

    def unsigned(self) -> bytes:
        out = bytearray(self.data[:self.end])
        struct.pack_into("<II", out, self.entry, 0, 0)
        struct.pack_into("<I", out, self.checksum, 0)  # it covered the signature; only drivers need one
        return bytes(out)


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: use-signed.py <patched file> <signed file> | --strip <file> | --check <folder>", file=sys.stderr)
        return 2
    first, second = sys.argv[1], Path(sys.argv[2])
    if first == "--check":
        checked = 0
        for path in sorted(p for p in second.rglob("*") if p.suffix.lower() in (".exe", ".dll") and p.is_file()):
            if Image(path.read_bytes()).stale():
                print(f"signatures: {path} was changed after it was signed", file=sys.stderr)
                return 1
            checked += 1
        if not checked:
            print(f"signatures: no programs in {second}", file=sys.stderr)
            return 1
        print(f"signatures: none of {checked} files was changed after it was signed")
        return 0
    if first == "--strip":
        image = Image(second.read_bytes())
        if image.stale():
            second.write_bytes(image.unsigned())
            print(f"signatures: {second.name}: the signature from before the patches removed")
        return 0
    patched = Path(first)
    if not second.is_file():
        print(f"signatures: no signed {second}: sign the patched file first", file=sys.stderr)
        return 1
    signed = Image(second.read_bytes())
    if not signed.signature or signed.stale():
        print(f"signatures: {second} has no signature that matches it", file=sys.stderr)
        return 1
    if signed.digest("sha256") != Image(patched.read_bytes()).digest("sha256"):
        print(f"signatures: {second} is not the file patched now: sign it again", file=sys.stderr)
        return 1
    patched.write_bytes(signed.data)
    print(f"signatures: {patched.name} signed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
