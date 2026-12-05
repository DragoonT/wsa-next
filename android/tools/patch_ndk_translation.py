#!/usr/bin/env python3
# WSA-Next — Patch Google's x86_64-36_r07 libndk_translation.so for zero-arg JNI va_list
# calls and CheckMachineIR heavy-optimizer graceful fallback.
"""Binary-patch x86_64-36_r07 libndk_translation.so with SHA-256 & byte verification.

1. Lazy GuestVAListParams(GuestAddr) (fixes zero-arg JNI *MethodV / NewObjectV aborts):
   Under JNI / AAPCS64, zero-argument methods (shorty "()Z", "()V", etc.) never read their
   va_list and ART does not dereference it. GuestVAListParams(GuestAddr) (0x351740) writes a
   -1 sentinel into gr_offs and stashes va_ptr in x_ without dereferencing guest memory;
   ConvertVAList (0x351390) returns early at len == 0, and only validates/parses on len > 0.

2. CheckMachineIR graceful fallback (fixes GenCode code_gen.cc:38 CHECK failed: 1 == 0):
   In two-gear mode, HeavyOptimizeRegion -> berberis::x86_64::GenCode aborts when
   CheckMachineIR returns non-zero (kMachineIRCheckFail). Instead of aborting:
     - GenCode (0x37096e, 0x370aa2) jumps cleanly to its epilogue (0x370d9b) leaving
       MachineCode empty;
     - HeavyOptimizeRegion(GuestAddr) (0x355fa4) checks for empty MachineCode via cave
       0x3517eb and skips CodePool::Add, returning HostCodePiece=0;
     - HandleLiteCounterThresholdReached (0x356407) detects HostCodePiece=0 via cave
       0x351807 and falls back to TryLiteTranslateAndInstallRegion (0x356326);
     - TranslateRegionAtFirstGear (0x35623f) falls back via dead assert block 0x370de0 to
       kInterpreted (0x35618c).

All offsets and bytes are verified by SHA-256 and exact byte checks; unrecognized builds are
left untouched so an updated emulator image is never corrupted.
"""
import hashlib
import os
import sys

ORIG_SHA256 = "fbadc774c989534a567e6af8fd16d2c00727b1f1d9cc778bf538d6b59ed9776d"
PATCHED_SHA256 = "edcfeb63a1e90734f168458541aef0ccdecbed175124d4f9f35e6c55bf445ab3"

CONVERT_LEN_GT0 = 0x351450
CONVERT_RESUME = 0x351457
CTOR = 0x351740
CAVE = 0x351750
CAVE_END = 0x351830

LOG_ASSERT_PLT = 0x45CDB0
STR_TAG = 0xA7867
STR_FILE = 0xABB7A
STR_CHK_GR_AL = 0xB3E92
STR_CHK_GR_MSG = 0xACFC6

GENCODE_CHK1_JNE = 0x37096E
GENCODE_CHK2_JNE = 0x370AA2
GENCODE_EPILOGUE = 0x370D9B
GENCODE_DEAD_ASSERT = 0x370DE0

HEAVY_CALL_CODEPOOL = 0x355FA4
HEAVY_AFTER_CALL = 0x355FA9
HEAVY_PACK_RESULT = 0x355FD2
GET_CODEPOOL_PLT = 0x45EDD0

FIRSTGEAR_CALL_HEAVY = 0x35623F
FIRSTGEAR_SET_TRANS = 0x35624B
FIRSTGEAR_INTERPRET = 0x35618C

GEARUP_AFTER_HEAVY = 0x356407
GEARUP_SET_TRANS = 0x356427
GEARUP_TRY_LITE = 0x356326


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

    assert CAVE + len(cave) == 0x3517EB
    cave_pad_start = len(cave)

    # Cave 1 at 0x3517eb (28 bytes): skip CodePool::Add when MachineCode is empty
    cave1_addr = CAVE + len(cave)
    assert cave1_addr == 0x3517EB
    emit("48 8b 45 90")              # movq -0x70(%rbp), %rax
    emit("48 3b 45 88")              # cmpq -0x78(%rbp), %rax
    emit("75 08")                    # jne +8
    emit("45 31 e4")                 # xorl %r12d, %r12d
    jmp_pack = CAVE + len(cave)
    emit("e9 00 00 00 00")           # jmp HEAVY_PACK_RESULT
    call_pool = CAVE + len(cave)
    emit("e8 00 00 00 00")           # callq GET_CODEPOOL_PLT
    jmp_after_pool = CAVE + len(cave)
    emit("e9 00 00 00 00")           # jmp HEAVY_AFTER_CALL
    cave[jmp_pack - CAVE + 1:jmp_pack - CAVE + 5] = rel32(jmp_pack + 5, HEAVY_PACK_RESULT)
    cave[call_pool - CAVE + 1:call_pool - CAVE + 5] = rel32(call_pool + 5, GET_CODEPOOL_PLT)
    cave[jmp_after_pool - CAVE + 1:jmp_after_pool - CAVE + 5] = rel32(jmp_after_pool + 5, HEAVY_AFTER_CALL)

    # Cave 2 at 0x351807 (26 bytes): HandleLiteCounterThresholdReached fallback on HostCodePiece == 0
    cave2_addr = CAVE + len(cave)
    assert cave2_addr == 0x351807
    emit("4c 8b 4d 98")              # movq -0x68(%rbp), %r9
    emit("4d 85 c9")                 # testq %r9, %r9
    je_lite = CAVE + len(cave)
    emit("0f 84 00 00 00 00")        # je GEARUP_TRY_LITE
    emit("48 8b 4d a0")              # movq -0x60(%rbp), %rcx
    emit("44 8b 45 a8")              # movl -0x58(%rbp), %r8d
    jmp_gearup_set = CAVE + len(cave)
    emit("e9 00 00 00 00")           # jmp GEARUP_SET_TRANS
    cave[je_lite - CAVE + 2:je_lite - CAVE + 6] = rel32(je_lite + 6, GEARUP_TRY_LITE)
    cave[jmp_gearup_set - CAVE + 1:jmp_gearup_set - CAVE + 5] = rel32(jmp_gearup_set + 5, GEARUP_SET_TRANS)

    assert len(cave) <= (CAVE_END - CAVE)
    data[CAVE:CAVE_END] = cave + b"\xcc" * ((CAVE_END - CAVE) - len(cave))

    # GenCode CheckMachineIR failure -> jump to clean epilogue (leaving MachineCode empty)
    expect(data, GENCODE_CHK1_JNE, bytes.fromhex("0f 85 6c 04 00 00"), "GenCode chk1 jne")
    expect(data, GENCODE_CHK2_JNE, bytes.fromhex("0f 85 57 03 00 00"), "GenCode chk2 jne")
    data[GENCODE_CHK1_JNE:GENCODE_CHK1_JNE + 6] = b"\x0f\x85" + rel32(GENCODE_CHK1_JNE + 6, GENCODE_EPILOGUE)
    data[GENCODE_CHK2_JNE:GENCODE_CHK2_JNE + 6] = b"\x0f\x85" + rel32(GENCODE_CHK2_JNE + 6, GENCODE_EPILOGUE)

    # HeavyOptimizeRegion(GuestAddr) -> cave1
    expect(data, HEAVY_CALL_CODEPOOL, b"\xe8" + rel32(HEAVY_CALL_CODEPOOL + 5, GET_CODEPOOL_PLT), "HeavyOptimizeRegion call CodePool")
    data[HEAVY_CALL_CODEPOOL:HEAVY_CALL_CODEPOOL + 5] = b"\xe9" + rel32(HEAVY_CALL_CODEPOOL + 5, cave1_addr)

    # HandleLiteCounterThresholdReached -> cave2
    expect(data, GEARUP_AFTER_HEAVY, bytes.fromhex("4c 8b 4d 98 48 8b 4d a0 44 8b 45 a8 eb 12"), "HandleLiteCounterThresholdReached unpack")
    data[GEARUP_AFTER_HEAVY:GEARUP_AFTER_HEAVY + 14] = b"\xe9" + rel32(GEARUP_AFTER_HEAVY + 5, cave2_addr) + b"\x90" * 9

    # Cave 3 in dead GenCode CheckMachineIR assert block (0x370de0): TranslateRegionAtFirstGear fallback
    expect(data, GENCODE_DEAD_ASSERT, bytes.fromhex("48 89 df e8 68 e2 0e 00"), "GenCode dead assert block")
    cave3 = bytearray()
    cave3 += bytes.fromhex("4c 8b 4d c0 4d 85 c9")  # movq -0x40(%rbp), %r9; testq %r9, %r9
    cave3 += b"\x0f\x84" + rel32(GENCODE_DEAD_ASSERT + len(cave3) + 6, FIRSTGEAR_INTERPRET)
    cave3 += bytes.fromhex("48 8b 4d c8 44 8b 45 d0")  # movq -0x38(%rbp), %rcx; movl -0x30(%rbp), %r8d
    cave3 += b"\xe9" + rel32(GENCODE_DEAD_ASSERT + len(cave3) + 5, FIRSTGEAR_SET_TRANS)
    assert len(cave3) == 26
    data[GENCODE_DEAD_ASSERT:GENCODE_DEAD_ASSERT + 26] = cave3

    expect(data, FIRSTGEAR_CALL_HEAVY, bytes.fromhex("4c 8b 4d c0 48 8b 4d c8 44 8b 45 d0"), "TranslateRegionAtFirstGear unpack")
    data[FIRSTGEAR_CALL_HEAVY:FIRSTGEAR_CALL_HEAVY + 12] = b"\xe9" + rel32(FIRSTGEAR_CALL_HEAVY + 5, GENCODE_DEAD_ASSERT) + b"\x90" * 7

    _ = cave_pad_start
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
