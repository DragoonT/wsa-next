#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline host checks. No Android, root, USB hardware or listening port required."""

from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import unittest


# Expose the exact production parser to a host process. No test mode in the shipped binary.
HARNESS = r"""
#define main android_main
#include "attach.c"
#undef main
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "identity")) {
        unsigned char a[INFO_LEN] = {0}, b[INFO_LEN] = {0};
        b[309] = 1;
        b[311] = 3;
        require(same_device(a, b), "live configuration fields");
        for (size_t i = 0; i < INFO_LEN; i++) {
            if (i == 309 || i == 311) continue;
            b[i] = 1;
            require(!same_device(a, b), "stable identity field changed");
            b[i] = 0;
        }
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "port")) {
        printf("%d", port_for(stdin, atoi(argv[2]), 8, strtoul(argv[3], NULL, 16)));
        return 0;
    }
    require(argc == 5, "usage");
    struct target t = parse_target(argv[1], argv[2]);
    unsigned char token[64], info[INFO_LEN];
    read_token(token);
    printf("%u", exchange(atoi(argv[3]), &t, atoi(argv[4]), info, token));
    return 0;
}
"""

FREE = "hub port sta spd dev sockfd local_busid\nhs  0000 004 000 00000000 000000 0-0\nss  0008 004 000 00000000 000000 0-0\n"
TOKEN = b"a1" * 32


class ImportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = Path(cls.tmp.name) / "parser"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I",
                        str(Path(__file__).resolve().parent), "-x", "c", "-", "-o", cls.exe],
                       input=HARNESS.encode(), check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def port(self, speed, table=FREE, expected=None):
        r = subprocess.run([self.exe, "port", str(speed), "000c0022"],
                           input=table, text=True, capture_output=True)
        self.assertEqual(r.returncode, int(expected is None), r.stderr)
        if expected is not None:
            self.assertEqual(int(r.stdout), expected)

    def wire(self, speed=3, importing=False, count=1, bus="12-34", ids="abcd:7654",
             version=273, status=0, iface=3, ok=False, token=TOKEN):
        rx, tx = socket.socketpair()
        with rx, tx:
            op = 3 if importing else 5
            answer = struct.pack("!HHI", version, op, status)
            if not importing:
                answer += struct.pack("!I", count)
            answer += struct.pack("!256s32sIIIHHH6B", b"synthetic", b"12-34", 12, 34,
                                  speed, 0xabcd, 0x7654, 0x100, 0, 0, 0, 1, 1, 1)
            if not importing:
                answer += bytes([iface, 0, 0, 0])
            tx.sendall(answer)
            tx.shutdown(socket.SHUT_WR)
            r = subprocess.run([self.exe, bus, ids, str(rx.fileno()), str(int(importing))],
                               input=token, capture_output=True, pass_fds=(rx.fileno(),), timeout=2)
            self.assertEqual(r.returncode, int(not ok), r.stderr)
            if ok:
                self.assertEqual(int(r.stdout), speed)
                req = TOKEN + struct.pack("!HHI", 273, 0x8000 | op, 0)
                if importing:
                    req += b"12-34".ljust(32, b"\0")
                self.assertEqual(tx.recv(128), req)

    def test_snapshot_identity(self):
        subprocess.run([self.exe, "identity"], check=True)

    def test_speed_and_hub(self):
        for speed in (1, 2, 3, 5, 6):
            self.wire(speed, ok=True)
            self.wire(speed, importing=True, ok=True)
            self.port(speed, expected=0 if speed < 5 else 8)
        for speed in (0, 4, 7):
            self.wire(speed)

    def test_reject_mismatch(self):
        for bus in ("3-4", "0-1", "100-1", "012-34", "12-34x", "12-34;id"):
            self.wire(bus=bus)
        for ids in ("1050:0407", "abcd:", "abcd:7654x", "gggg:7654"):
            self.wire(ids=ids, importing=True)
        self.wire(count=2)
        self.wire(count=0)
        self.wire(iface=9)
        self.wire(version=272)
        self.wire(status=2, importing=True)
        self.wire(token=b"x" * 64)
        self.wire(token=TOKEN[:-1])

    def test_detach_ownership_and_busy(self):
        used = FREE.replace("0008 004 000 00000000", "0008 006 005 000c0022")
        self.port(0, used, expected=8)
        self.port(0, expected=-1)
        self.port(0, used.replace("000c0022", "00030004"))
        self.port(0, FREE.replace("0008 004", "0008 005"))
        self.port(3, used)
        self.port(5, FREE.split("ss ")[0])
        self.port(2, "garbage\n")


if __name__ == "__main__":
    unittest.main()
