#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Patches Google's ARM64 translator (vendor/ndk_translation/system/lib64/libndk_translation.so,
# berberis from the Android 16 emulator image x86_64-36_r07, see fetch_gms.sh step 4) in place.
# Two patches, applied in this order:
#
# 1. Translated code that opens the host linker gets its own ARM64 linker (#67).
#
#    In a translated process AT_BASE points at the ARM64 linker (/system/bin/arm64/linker64), and
#    that linker calls itself "/system/bin/linker64" in dl_iterate_phdr, as on a phone. Hooking
#    libraries take the ELF header from memory and the section headers and .symtab from the file
#    /system/bin/linker64, which is the x86_64 linker here: the offsets do not match, ByteHook's
#    init fails with 3 (BYTEHOOK_STATUS_CODE_INITERR_SYM) and Blue Archive exits with
#    System.exit(1). The translator already gives translated code its own /proc/cpuinfo in the
#    same place.
#
#    berberis::OpenatForGuest picks the path it passes to openat() with "test rax, rax / cmovne
#    r12, rax" (rax: a path the translator substitutes, or 0; r12: the guest's path). Those 7 bytes
#    become a jump to code appended after .plt, in the zero padding before the next segment, and
#    the executable LOAD segment grows over it:
#
#        test rax, rax ; jne translated
#        sub rsp, 0x130 ; stat(r12, rsp) ; stat("/system/bin/linker64", rsp + 0x90)
#        both succeeded and st_dev, st_ino equal: r12 = "/system/bin/arm64/linker64"
#        add rsp, 0x130 ; jmp back
#      translated: mov r12, rax ; jmp back
#
#    Any name of the host linker's file matches (the /apex path, the symlink). stat() keeps invalid
#    guest pointers harmless (EFAULT), as the translator's own /proc/cpuinfo check does; only
#    callee-saved registers are live at that point.
#
# 2. Zero-argument JNI calls and CheckMachineIR failures (#29, pull request #61 by zoutao212).
#
#    a. DoTrampoline_JNIEnv_*MethodV builds GuestVAListParams(GuestAddr) (0x351740) before
#       ConvertVAList knows the method's arguments. For a zero-argument method ("()Z") the guest
#       passes a va_list nobody initialised and the constructor's CHECK_LE(__gr_offs, 0) aborts.
#       The constructor now only stores a -1 marker and the pointer; ConvertVAList (0x351390)
#       returns at len == 0 as before and reads the va_list only when len > 0 (cave at 0x351750,
#       in the constructor's old body), with the same checks.
#    b. In two-gear mode berberis::x86_64::GenCode aborts at code_gen.cc:38 when CheckMachineIR
#       fails. Instead GenCode (0x37096e, 0x370aa2) leaves through its epilogue with no code,
#       HeavyOptimizeRegion (0x355fa4) skips CodePool::Add and returns no code (cave 0x3517eb),
#       HandleLiteCounterThresholdReached (0x356407) falls back to the lite translator (cave
#       0x351807) and TranslateRegionAtFirstGear (0x35623f) to the interpreter (cave in GenCode's
#       now dead assert block, 0x370de0).
#
# Usage: patch-ndk-translation.py <libndk_translation.so>
#   the original translator and one with patch 1 only (builds before #29) get what is missing, a
#   fully patched one is left as it is, anything else is an error
import hashlib
import struct
import sys

ORIGINAL = "fbadc774c989534a"   # SHA-256 prefix of x86_64-36_r07's libndk_translation.so
LINKER_ONLY = "72428dccf2d5be15"  # with patch 1 (WSA-Next 0.2.4 / 15.0.20261205.3)
PATCHED = "f9649e9d2aef4093"    # with both patches


def rel32(at, target):
    return struct.pack("<i", target - (at + 5))


def rel32_next(next_ip, target):
    return struct.pack("<i", target - next_ip)


def rel8(next_ip, target):
    d = target - next_ip
    if not -128 <= d <= 127:
        sys.exit(f"rel8 out of range: {d}")
    return bytes([d & 0xFF])


def expect(data, off, blob, what):
    if bytes(data[off:off + len(blob)]) != blob:
        sys.exit(f"unexpected code for {what} at 0x{off:x}")


# --- 1. Host linker -> ARM64 linker (#67) --------------------------------------------------------
SITE = 0x4433AA                 # test rax,rax / cmovne r12,rax in OpenatForGuest
SITE_BYTES = bytes.fromhex("4885c04c0f45e0")
CAVE = 0x45FF00                 # after .plt; the executable segment ends at 0x45fe70
SEGMENT_VADDR, SEGMENT_SIZE = 0x134000, 0x32BE70
SEGMENT_LIMIT = 0x460000        # the next LOAD segment
# Linked at CAVE: stat@plt 0x45f580, back to 0x4433b1, then the two paths.
CAVE_CODE = bytes.fromhex(
    "4885c0755e4881ec300100004c89e74889e6e869f6ffff85c0753c488d3d49000000488db42490000000e851f6"
    "ffff85c07524488b0424483b8424900000007516488b442408483b84249800000075074c8d25290000004881c4"
    "30010000e94e34feff4989c4e94634feff2f73797374656d2f62696e2f6c696e6b65723634002f73797374656d"
    "2f62696e2f61726d36342f6c696e6b6572363400")


def patch_linker(data):
    if data[SITE:SITE + len(SITE_BYTES)] != SITE_BYTES:
        sys.exit("unexpected code at the OpenatForGuest site")
    if data[CAVE:CAVE + len(CAVE_CODE)] != bytes(len(CAVE_CODE)) or CAVE + len(CAVE_CODE) > SEGMENT_LIMIT:
        sys.exit("no free padding for the cave after the executable segment")
    data[CAVE:CAVE + len(CAVE_CODE)] = CAVE_CODE
    data[SITE:SITE + len(SITE_BYTES)] = b"\xe9" + rel32(SITE, CAVE) + b"\x90\x90"
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_flags = struct.unpack_from("<II", data, off)
        p_vaddr = struct.unpack_from("<Q", data, off + 0x10)[0]
        p_filesz, p_memsz = struct.unpack_from("<QQ", data, off + 0x20)
        if p_type == 1 and p_flags == 5 and p_vaddr == SEGMENT_VADDR:
            if p_filesz != SEGMENT_SIZE or p_memsz != SEGMENT_SIZE:
                sys.exit("unexpected executable segment size")
            size = CAVE + len(CAVE_CODE) - SEGMENT_VADDR
            struct.pack_into("<QQ", data, off + 0x20, size, size)
            return
    sys.exit("executable LOAD segment not found")


# --- 2. Zero-argument JNI va_list, CheckMachineIR fallback (#29, zoutao212) ----------------------
CONVERT_LEN_GT0 = 0x351450      # ConvertVAList, len > 0: andl $0x7fffffff, %r14d
CONVERT_RESUME = 0x351457
CTOR = 0x351740                 # GuestVAListParams(GuestAddr)
VA_CAVE, VA_CAVE_END = 0x351750, 0x351830
LOG_ASSERT_PLT = 0x45CDB0       # __android_log_assert@plt
STR_TAG, STR_FILE = 0xA7867, 0xABB7A
STR_CHK_GR_AL, STR_CHK_GR_MSG = 0xB3E92, 0xACFC6
GENCODE_CHK1_JNE, GENCODE_CHK2_JNE = 0x37096E, 0x370AA2
GENCODE_EPILOGUE, GENCODE_DEAD_ASSERT = 0x370D9B, 0x370DE0
HEAVY_CALL_CODEPOOL, HEAVY_AFTER_CALL, HEAVY_PACK_RESULT = 0x355FA4, 0x355FA9, 0x355FD2
GET_CODEPOOL_PLT = 0x45EDD0
FIRSTGEAR_CALL_HEAVY, FIRSTGEAR_SET_TRANS, FIRSTGEAR_INTERPRET = 0x35623F, 0x35624B, 0x35618C
GEARUP_AFTER_HEAVY, GEARUP_SET_TRANS, GEARUP_TRY_LITE = 0x356407, 0x356427, 0x356326


def patch_va_list_and_gencode(data):
    expect(data, CONVERT_LEN_GT0, bytes.fromhex("4181e6ffffff7f"), "ConvertVAList len > 0")
    expect(data, CONVERT_RESUME, bytes.fromhex("488b4320"), "ConvertVAList resume")
    expect(data, CTOR, bytes.fromhex("554889e58b4e18"), "GuestVAListParams constructor")
    expect(data, 0x351824, bytes.fromhex("e887b51000"), "end of the constructor's assert")

    # The constructor: mark "not read yet" (gr_offs = -1) and keep the guest's va_list pointer.
    stub = bytes.fromhex("c707ffffffff" "48897710" "c3")  # movl $-1,(%rdi); movq %rsi,0x10(%rdi); ret
    data[CTOR:VA_CAVE] = stub + b"\xcc" * (VA_CAVE - CTOR - len(stub))
    data[CONVERT_LEN_GT0:CONVERT_RESUME] = b"\xe9" + rel32(CONVERT_LEN_GT0, VA_CAVE) + b"\x90\x90"

    cave = bytearray()
    fix = {}

    def emit(hex_str, label=None):
        if label:
            fix[label] = len(cave)
        cave.extend(bytes.fromhex(hex_str))

    # ConvertVAList with len > 0: read the va_list now, with the constructor's checks.
    emit("4181e6ffffff7f")            # andl $0x7fffffff, %r14d (the instruction replaced)
    emit("833bff")                    # cmpl $-1, (%rbx)
    emit("0f8500000000", "jne")       # jne CONVERT_RESUME (read already)
    emit("488b7310")                  # movq 0x10(%rbx), %rsi
    emit("8b4e18")                    # movl 0x18(%rsi), %ecx (__gr_offs)
    emit("85c9")                      # testl %ecx, %ecx
    emit("7f00", "jg1")               # jg assert
    emit("f7d9")                      # negl %ecx
    emit("f6c107")                    # testb $7, %cl
    emit("7500", "jne1")              # jne assert
    emit("8b461c")                    # movl 0x1c(%rsi), %eax (__vr_offs)
    emit("85c0")                      # testl %eax, %eax
    emit("7f00", "jg2")               # jg assert
    emit("f7d8")                      # negl %eax
    emit("a80f")                      # testb $0xf, %al
    emit("7500", "jne2")              # jne assert
    emit("c1e903")                    # shrl $3, %ecx
    emit("ba08000000")                # movl $8, %edx
    emit("41b808000000")              # movl $8, %r8d
    emit("4129c8")                    # subl %ecx, %r8d
    emit("c1e804")                    # shrl $4, %eax
    emit("29c2")                      # subl %eax, %edx
    emit("448903")                    # movl %r8d, (%rbx)
    emit("895304")                    # movl %edx, 0x4(%rbx)
    emit("c7430800000000")            # movl $0, 0x8(%rbx)
    emit("488b4608")                  # movq 0x8(%rsi), %rax (__gr_top)
    emit("4883c0c0")                  # addq $-0x40, %rax
    emit("48894310")                  # movq %rax, 0x10(%rbx)
    emit("488b4610")                  # movq 0x10(%rsi), %rax (__vr_top)
    emit("4883c080")                  # addq $-0x80, %rax
    emit("48894318")                  # movq %rax, 0x18(%rbx)
    emit("488b06")                    # movq (%rsi), %rax (__stack)
    emit("48894320")                  # movq %rax, 0x20(%rbx)
    emit("e900000000", "back")        # jmp CONVERT_RESUME
    emit("488d3d00000000", "rdi")     # leaq STR_CHK_GR_AL(%rip), %rdi
    emit("488d3500000000", "rsi")     # leaq STR_TAG(%rip), %rsi
    emit("488d1500000000", "rdx")     # leaq STR_FILE(%rip), %rdx
    emit("488d0d00000000", "rcx")     # leaq STR_CHK_GR_MSG(%rip), %rcx
    emit("31c0")                      # xorl %eax, %eax
    emit("e800000000", "assert")      # callq __android_log_assert@plt
    emit("0f0b")                      # ud2

    def at(label):
        return VA_CAVE + fix[label]

    assert_addr = at("rdi")
    cave[fix["jne"] + 2:fix["jne"] + 6] = rel32_next(at("jne") + 6, CONVERT_RESUME)
    for j in ("jg1", "jne1", "jg2", "jne2"):
        cave[fix[j] + 1:fix[j] + 2] = rel8(at(j) + 2, assert_addr)
    cave[fix["back"] + 1:fix["back"] + 5] = rel32(at("back"), CONVERT_RESUME)
    for reg, target in (("rdi", STR_CHK_GR_AL), ("rsi", STR_TAG), ("rdx", STR_FILE), ("rcx", STR_CHK_GR_MSG)):
        cave[fix[reg] + 3:fix[reg] + 7] = rel32_next(at(reg) + 7, target)
    cave[fix["assert"] + 1:fix["assert"] + 5] = rel32(at("assert"), LOG_ASSERT_PLT)
    if VA_CAVE + len(cave) != 0x3517EB:
        sys.exit("va_list cave has an unexpected size")

    # HeavyOptimizeRegion: no machine code -> skip CodePool::Add, return no host code.
    cave1 = VA_CAVE + len(cave)
    emit("488b4590")                  # movq -0x70(%rbp), %rax
    emit("483b4588")                  # cmpq -0x78(%rbp), %rax
    emit("7508")                      # jne +8
    emit("4531e4")                    # xorl %r12d, %r12d
    emit("e900000000", "pack")        # jmp HEAVY_PACK_RESULT
    emit("e800000000", "pool")        # callq GetDefaultCodePool@plt
    emit("e900000000", "after")       # jmp HEAVY_AFTER_CALL
    cave[fix["pack"] + 1:fix["pack"] + 5] = rel32(at("pack"), HEAVY_PACK_RESULT)
    cave[fix["pool"] + 1:fix["pool"] + 5] = rel32(at("pool"), GET_CODEPOOL_PLT)
    cave[fix["after"] + 1:fix["after"] + 5] = rel32(at("after"), HEAVY_AFTER_CALL)

    # HandleLiteCounterThresholdReached: no host code -> the lite translator.
    cave2 = VA_CAVE + len(cave)
    emit("4c8b4d98")                  # movq -0x68(%rbp), %r9
    emit("4d85c9")                    # testq %r9, %r9
    emit("0f8400000000", "lite")      # je GEARUP_TRY_LITE
    emit("488b4da0")                  # movq -0x60(%rbp), %rcx
    emit("448b45a8")                  # movl -0x58(%rbp), %r8d
    emit("e900000000", "gearup")      # jmp GEARUP_SET_TRANS
    cave[fix["lite"] + 2:fix["lite"] + 6] = rel32_next(at("lite") + 6, GEARUP_TRY_LITE)
    cave[fix["gearup"] + 1:fix["gearup"] + 5] = rel32(at("gearup"), GEARUP_SET_TRANS)
    if (cave1, cave2) != (0x3517EB, 0x351807) or VA_CAVE + len(cave) > VA_CAVE_END:
        sys.exit("CheckMachineIR caves have an unexpected layout")
    data[VA_CAVE:VA_CAVE_END] = cave + b"\xcc" * (VA_CAVE_END - VA_CAVE - len(cave))

    # GenCode: CheckMachineIR failed -> the epilogue, with no machine code.
    expect(data, GENCODE_CHK1_JNE, bytes.fromhex("0f856c040000"), "GenCode check 1")
    expect(data, GENCODE_CHK2_JNE, bytes.fromhex("0f8557030000"), "GenCode check 2")
    for site in (GENCODE_CHK1_JNE, GENCODE_CHK2_JNE):
        data[site:site + 6] = b"\x0f\x85" + rel32_next(site + 6, GENCODE_EPILOGUE)

    expect(data, HEAVY_CALL_CODEPOOL, b"\xe8" + rel32(HEAVY_CALL_CODEPOOL, GET_CODEPOOL_PLT), "HeavyOptimizeRegion")
    data[HEAVY_CALL_CODEPOOL:HEAVY_CALL_CODEPOOL + 5] = b"\xe9" + rel32(HEAVY_CALL_CODEPOOL, cave1)

    expect(data, GEARUP_AFTER_HEAVY, bytes.fromhex("4c8b4d98488b4da0448b45a8eb12"), "HandleLiteCounterThresholdReached")
    data[GEARUP_AFTER_HEAVY:GEARUP_AFTER_HEAVY + 14] = b"\xe9" + rel32(GEARUP_AFTER_HEAVY, cave2) + b"\x90" * 9

    # TranslateRegionAtFirstGear: no host code -> the interpreter (cave in the dead assert block).
    expect(data, GENCODE_DEAD_ASSERT, bytes.fromhex("4889dfe868e20e00"), "GenCode's assert block")
    cave3 = bytearray(bytes.fromhex("4c8b4dc04d85c9"))  # movq -0x40(%rbp), %r9; testq %r9, %r9
    cave3 += b"\x0f\x84" + rel32_next(GENCODE_DEAD_ASSERT + len(cave3) + 6, FIRSTGEAR_INTERPRET)
    cave3 += bytes.fromhex("488b4dc8448b45d0")  # movq -0x38(%rbp), %rcx; movl -0x30(%rbp), %r8d
    cave3 += b"\xe9" + rel32(GENCODE_DEAD_ASSERT + len(cave3), FIRSTGEAR_SET_TRANS)
    data[GENCODE_DEAD_ASSERT:GENCODE_DEAD_ASSERT + len(cave3)] = cave3

    expect(data, FIRSTGEAR_CALL_HEAVY, bytes.fromhex("4c8b4dc0488b4dc8448b45d0"), "TranslateRegionAtFirstGear")
    data[FIRSTGEAR_CALL_HEAVY:FIRSTGEAR_CALL_HEAVY + 12] = b"\xe9" + rel32(FIRSTGEAR_CALL_HEAVY, GENCODE_DEAD_ASSERT) + b"\x90" * 7


def main(path):
    data = bytearray(open(path, "rb").read())
    digest = hashlib.sha256(data).hexdigest()
    if digest.startswith(PATCHED):
        print(f"{path}: patched already")
        return
    if digest.startswith(ORIGINAL):
        patch_linker(data)
    elif not digest.startswith(LINKER_ONLY):
        sys.exit(f"{path}: SHA-256 {digest[:16]} is not the translator these patches were made for; "
                 "the new build needs the patches worked out again")
    patch_va_list_and_gencode(data)
    digest = hashlib.sha256(data).hexdigest()
    if not digest.startswith(PATCHED):
        sys.exit(f"{path}: patched file has SHA-256 {digest[:16]}, expected {PATCHED}")
    open(path, "wb").write(data)
    print(f"{path}: ARM64 linker for translated code (#67), zero-argument JNI calls and "
          "CheckMachineIR fallback (#29)")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: patch-ndk-translation.py <libndk_translation.so>")
    main(sys.argv[1])
