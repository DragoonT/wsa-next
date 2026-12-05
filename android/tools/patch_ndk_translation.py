#!/usr/bin/env python3
# WSA-Next — Patch Google's x86_64-36_r07 libndk_translation.so for zero-arg JNI va_list calls.
"""Defer GuestVAListParams(GuestAddr) until ConvertVAList confirms shorty arg len > 0.

Under JNI / AAPCS64, zero-argument methods (shorty "()Z", "()V", etc.) never read their
va_list and ART does not dereference it. In the x86_64-36_r07 build of libndk_translation.so,
the *MethodV / NewObjectV trampolines construct GuestVAListParams(va_ptr) eagerly before
ConvertVAList inspects the method shorty, causing CHECK_LE(va_list->__gr_offs, 0) to abort.

This patch mirrors the lazy-evaluation fix:
  1. GuestVAListParams(GuestAddr) (0x351740) writes a -1 sentinel into gr_offs and stashes
     va_ptr in x_ without dereferencing guest memory.
  2. ConvertVAList (0x351390) returns early at 0x35144a when len == 0 without touching params.
  3. On the len > 0 path (0x351450), if the -1 sentinel is present, execution runs the real
     GuestVAListParams validation and parsing inside 0x351750..0x3517e5 before resuming
     ConvertVAList at 0x351457. Variadic (...) callers pass inline gr_offs >= 0 and bypass.

All offsets and bytes are verified by SHA-256 and exact byte checks; unrecognized builds are
left untouched so an updated emulator image is never corrupted.
"""
import hashlib
import os
import sys

ORIG_SHA256 = "fbadc774c989534a567e6af8fd16d2c00727b1f1d9cc778bf538d6b59ed9776d"
PATCHED_SHA256 = "7485ae66959b5e77699945829b4dcc59e3f08af0560c3f8616c2c53c9c178c8a"

CONVERT_LEN_GT0 = 0x351450
CONVERT_RESUME = 0x351457
CTOR = 0x351740
CAVE = 0x351750
CAVE_END = 0x351829

LOG_ASSERT_PLT = 0x45CDB0
STR_TAG = 0xA7867
STR_FILE = 0xABB7A
STR_CHK_GR_AL = 0xB3E92
STR_CHK_GR_MSG = 0xACFC6


def sha256_bytes(blob: bytes) -> str:
    return hashlib.sha256(blob).hexdigest()


def rel32(next_ip: int, target: int) -> bytes:
    return ((target - next_ip) & 0xFFFFFFFF).to_bytes(4, "little")


def rel8(next_ip: int, target: int) -> bytes:
    d = target - next_ip
    assert -128 <= d <= 127, f"rel8 out of range: {d}"
    return bytes([d & 0xFF])


def expect(data: bytearray, off: int, blob: bytes, what: str) -> None:
    got = bytes(data[off:off + len(blob)])
    if got != blob:
        raise ValueError(f"byte mismatch for {what} @0x{off:x}: expected {blob.hex(' ')}, got {got.hex(' ')}")


def patch_so(path: str) -> int:
    with open(path, "rb") as f:
        raw = f.read()

    digest = sha256_bytes(raw)
    if digest == PATCHED_SHA256:
        print(f"[ndk_translation] already patched ({PATCHED_SHA256[:12]})", file=sys.stderr)
        return 0
    if digest != ORIG_SHA256:
        print(
            f"[ndk_translation] sha256 {digest[:12]} != {ORIG_SHA256[:12]}; skipping binary patch",
            file=sys.stderr,
        )
        return 0

    data = bytearray(raw)
    expect(data, CONVERT_LEN_GT0, bytes.fromhex("41 81 e6 ff ff ff 7f"), "andl $0x7fffffff, %r14d")
    expect(data, CONVERT_RESUME, bytes.fromhex("48 8b 43 20"), "movq 0x20(%rbx), %rax")
    expect(data, CTOR, bytes.fromhex("55 48 89 e5 8b 4e 18"), "GuestVAListParams ctor")
    expect(data, 0x351824, bytes.fromhex("e8 87 b5 10 00"), "end of original ctor assert")

    stub = bytearray()
    stub += bytes.fromhex("c7 07 ff ff ff ff")  # movl $-1, (%rdi)
    stub += bytes.fromhex("48 89 77 10")        # movq %rsi, 0x10(%rdi)
    stub += bytes.fromhex("c3")                 # retq
    assert CTOR + len(stub) <= CAVE
    data[CTOR:CAVE] = stub + b"\xcc" * (CAVE - (CTOR + len(stub)))

    data[CONVERT_LEN_GT0:CONVERT_RESUME] = b"\xe9" + rel32(CONVERT_LEN_GT0 + 5, CAVE) + b"\x90\x90"

    cave = bytearray()

    def emit(hex_str: str) -> None:
        cave.extend(bytes.fromhex(hex_str))

    emit("41 81 e6 ff ff ff 7f")  # andl $0x7fffffff, %r14d
    emit("83 3b ff")              # cmpl $-1, (%rbx)
    jne_pos = len(cave)
    emit("0f 85 00 00 00 00")     # jne CONVERT_RESUME

    emit("48 8b 73 10")           # movq 0x10(%rbx), %rsi
    emit("8b 4e 18")              # movl 0x18(%rsi), %ecx
    emit("85 c9")                 # testl %ecx, %ecx
    jg1_pos = len(cave)
    emit("7f 00")                 # jg assert_fail
    emit("f7 d9")                 # negl %ecx
    emit("f6 c1 07")              # testb $7, %cl
    jne1_pos = len(cave)
    emit("75 00")                 # jne assert_fail
    emit("8b 46 1c")              # movl 0x1c(%rsi), %eax
    emit("85 c0")                 # testl %eax, %eax
    jg2_pos = len(cave)
    emit("7f 00")                 # jg assert_fail
    emit("f7 d8")                 # negl %eax
    emit("a8 0f")                 # testb $0xf, %al
    jne2_pos = len(cave)
    emit("75 00")                 # jne assert_fail

    emit("c1 e9 03")              # shrl $3, %ecx
    emit("ba 08 00 00 00")        # movl $8, %edx
    emit("41 b8 08 00 00 00")     # movl $8, %r8d
    emit("41 29 c8")              # subl %ecx, %r8d
    emit("c1 e8 04")              # shrl $4, %eax
    emit("29 c2")                 # subl %eax, %edx
    emit("44 89 03")              # movl %r8d, (%rbx)
    emit("89 53 04")              # movl %edx, 0x4(%rbx)
    emit("c7 43 08 00 00 00 00")  # movl $0, 0x8(%rbx)
    emit("48 8b 46 08")           # movq 0x8(%rsi), %rax
    emit("48 83 c0 c0")           # addq $-0x40, %rax
    emit("48 89 43 10")           # movq %rax, 0x10(%rbx)
    emit("48 8b 46 10")           # movq 0x10(%rsi), %rax
    emit("48 83 c0 80")           # addq $-0x80, %rax
    emit("48 89 43 18")           # movq %rax, 0x18(%rbx)
    emit("48 8b 06")              # movq (%rsi), %rax
    emit("48 89 43 20")           # movq %rax, 0x20(%rbx)
    jmp_back_pos = len(cave)
    emit("e9 00 00 00 00")        # jmp CONVERT_RESUME

    assert_addr = CAVE + len(cave)
    rdi_lea = CAVE + len(cave)
    emit("48 8d 3d 00 00 00 00")  # leaq STR_CHK_GR_AL(%rip), %rdi
    rsi_lea = CAVE + len(cave)
    emit("48 8d 35 00 00 00 00")  # leaq STR_TAG(%rip), %rsi
    rdx_lea = CAVE + len(cave)
    emit("48 8d 15 00 00 00 00")  # leaq STR_FILE(%rip), %rdx
    rcx_lea = CAVE + len(cave)
    emit("48 8d 0d 00 00 00 00")  # leaq STR_CHK_GR_MSG(%rip), %rcx
    emit("31 c0")                 # xorl %eax, %eax
    call_assert = CAVE + len(cave)
    emit("e8 00 00 00 00")        # callq __android_log_assert@plt
    emit("0f 0b")                 # ud2

    cave[jne_pos + 2:jne_pos + 6] = rel32(CAVE + jne_pos + 6, CONVERT_RESUME)
    cave[jg1_pos + 1:jg1_pos + 2] = rel8(CAVE + jg1_pos + 2, assert_addr)
    cave[jne1_pos + 1:jne1_pos + 2] = rel8(CAVE + jne1_pos + 2, assert_addr)
    cave[jg2_pos + 1:jg2_pos + 2] = rel8(CAVE + jg2_pos + 2, assert_addr)
    cave[jne2_pos + 1:jne2_pos + 2] = rel8(CAVE + jne2_pos + 2, assert_addr)
    cave[jmp_back_pos + 1:jmp_back_pos + 5] = rel32(CAVE + jmp_back_pos + 5, CONVERT_RESUME)
    cave[rdi_lea - CAVE + 3:rdi_lea - CAVE + 7] = rel32(rdi_lea + 7, STR_CHK_GR_AL)
    cave[rsi_lea - CAVE + 3:rsi_lea - CAVE + 7] = rel32(rsi_lea + 7, STR_TAG)
    cave[rdx_lea - CAVE + 3:rdx_lea - CAVE + 7] = rel32(rdx_lea + 7, STR_FILE)
    cave[rcx_lea - CAVE + 3:rcx_lea - CAVE + 7] = rel32(rcx_lea + 7, STR_CHK_GR_MSG)
    cave[call_assert - CAVE + 1:call_assert - CAVE + 5] = rel32(call_assert + 5, LOG_ASSERT_PLT)

    assert len(cave) <= (CAVE_END - CAVE)
    data[CAVE:CAVE_END] = cave + b"\xcc" * ((CAVE_END - CAVE) - len(cave))

    out_bytes = bytes(data)
    out_digest = sha256_bytes(out_bytes)
    assert out_digest == PATCHED_SHA256, f"unexpected output sha256: {out_digest}"

    tmp = f"{path}.tmp"
    with open(tmp, "wb") as f:
        f.write(out_bytes)
    os.replace(tmp, path)
    print(f"[ndk_translation] patched {path} ({ORIG_SHA256[:12]} -> {out_digest[:12]})", file=sys.stderr)
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <path/to/libndk_translation.so>", file=sys.stderr)
        sys.exit(2)
    sys.exit(patch_so(sys.argv[1]))
