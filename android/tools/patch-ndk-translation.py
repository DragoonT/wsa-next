#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Patches Google's ARM64 translator (vendor/ndk_translation/system/lib64/libndk_translation.so,
# berberis from the Android 16 emulator image x86_64-36_r07, see fetch_gms.sh step 4) in place.
# Sixteen patches, applied in this order. Their code is in asm/translator, one source file each:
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
# 3. JavaVM calls with a null JNIEnv** return JNI_ERR, as ART does.
#
#    ART answers AttachCurrentThread, AttachCurrentThreadAsDaemon and GetEnv with JNI_ERR when the
#    JNIEnv** is null. The translator's trampolines call the host JavaVM with a local and then store
#    the guest's JNIEnv through the guest's pointer, so a null one is a SIGSEGV at address 0 (Alipay,
#    DoJavaVMTrampoline_AttachCurrentThread+158 in its HomeGrid thread). Each trampoline's call to
#    std::mutex::lock now goes through a check (0x351821, after the CheckMachineIR caves): with a
#    JNIEnv** (r12) it goes on to the lock; without one it leaves with JNI_ERR in the guest's x0
#    through AttachCurrentThread's epilogue (0x351963, in the padding after it), before the lock and
#    before the host call. The three trampolines have the same frame.
#
# 4. ARM64 signal ucontext carries a full fpsimd_context record (#88).
#
#    berberis::ProcessGuestSignal (0x346550) allocates only 0x1e0 bytes on the stack for the guest's
#    ucontext_t (leaving just 16 zero bytes at uc_mcontext.__reserved) and fills only regs[0..30],
#    sp and pc. A real AArch64 ucontext_t is 0x11d0 bytes, with a 0x210-byte struct fpsimd_context
#    (magic 0x46508001, size 0x210, fpsr, fpcr, vregs[0..31]) at __reserved[0] followed by a zero
#    end record. Mono's GC thread-suspend signal handler asserts fpctx->head.magic == FPSIMD_MAGIC
#    (mono-context.c:539) and aborts (Last War: Survival Game, com.fun.lastwar.gp).
#
#    The stack frame grows by 0x11e0 bytes (sub/add rsp 0x618 -> 0x17f8; CFA is rbp+16 in
#    .eh_frame, so unwinding is unaffected), placing a full 0x11d0-byte ucontext_t at [rbp-0x1820]
#    while every existing local keeps its original rbp offset. Before RunGuestCall a cave in the
#    zero padding between .plt and patch 1 (0x45fe70..0x45ff00, already inside the executable LOAD
#    segment) zeroes the 0x11d0-byte ucontext_t, copies x[0..30], sp and pc, writes the
#    fpsimd_context header, fpsr/fpcr (CPUState +0x100/+0xfc) and v[0..31] (CPUState +0x110..+0x310)
#    and leaves the zero end record after it. After RunGuestCall returns, regs[0..30], sp and pc
#    are read back from [rbp-0x1820], and a second cave inside ProcessGuestSignal's replaced setup
#    block (0x3465ef) also restores v[0..31] when the fpsimd_context header is intact.
#
# 5. The guest's /proc/self/maps shows one linker, the ARM64 one, by the name it has on a phone (#94).
#
#    After patch 1 the guest has one linker in AT_BASE, dl_iterate_phdr and the file
#    /system/bin/linker64, but its /proc/self/maps (emulated in OpenatForGuest, which already turns
#    the x bits of guest and host code around) still lists the host's x86_64 linker as
#    /apex/com.android.runtime/bin/linker64 and the ARM64 one as /system/bin/arm64/linker64. The
#    MSA OAID SDK (libmsaoaidsec.so, in miHoYo's HoYoLAB CN) takes the linker's base from the /apex
#    line, reads solist's offset from /system/bin/linker64 (the ARM64 file) and followed x86_64
#    code as a pointer: SIGSEGV (#94). Without patch 1 the file matched the /apex line by chance,
#    and ByteHook failed instead (#67).
#
#    The emulation adds every line with std::string::append (0x136760): a whole line at 0x443b17,
#    the rest of a line after its address range at 0x4438a6. Both calls go to a cave right after
#    patch 1's (0x45ff9b) that looks at how the text ends: the ARM64 linker's name becomes
#    /apex/com.android.runtime/bin/linker64, the /apex name (now only the host linker's) becomes
#    "[anon:host linker]", anything else is added as it was. The names are [length][text] records
#    in the zero padding after the read-only segment (0x131720), which grows over them; the
#    executable segment grows over the cave.
#
# 6. A guest call that returns with another stack pointer goes on with the one it was called with (#99).
#
#    berberis::ExecuteGuestCall (0x355490) remembers the guest's sp before it runs guest code and
#    compares it afterwards. A different sp that belongs to an outer guest call is a longjmp out of
#    this one and is handled; any other value aborts the process ("Guest call didn't restore sp").
#    Soul Knight Prequel starts a thread whose function returns with sp 16 bytes lower and every
#    register cleared; on an ARM64 CPU the thread simply ends. The search for the outer call is
#    rewritten in place (0x35555b, 61 bytes) with rdx as the cursor, so rbx keeps the ThreadState:
#    found -> rbx = that call, on to the longjmp path (0x35559d) as before; not found -> the guest's
#    sp (ThreadState + 0x108) gets the value from before the call, and the function returns
#    normally (0x355520). The call to __stack_chk_fail at 0x355598 stays where it is.
#
# 7. The guest's /proc/self/auxv holds the ARM64 values getauxval gives it (D#117).
#
#    The kernel's /proc/self/auxv is the host's: AT_HWCAP 0x1f8bfbff is x86 CPUID bits, and read
#    as ARM64 bits it claims HWCAP_CPUID (bit 11), SHA512, SB and more. Go libraries loaded by
#    Android read that file (runtime sysargs, golang.org/x/sys/cpu), then run "mrs MIDR_EL1",
#    which the translator does not emulate: SIGILL. getauxval in translated code already gives
#    AT_HWCAP 0x19b. The jump at 0x4433aa now goes to a cave in the zero padding before .text
#    (0x133000; the executable segment starts there instead of 0x134000, file offset = vaddr),
#    which does what patch 1's cave did and then, for a path under /proc/ that names the same
#    file as /proc/self/auxv (stat: st_dev, st_ino), opens /system/etc/auxv.arm64 instead
#    (device/wsa/wsa_x86_64/ndk_translation/auxv.arm64). Patch 1's cave stays, unused.
#    Another process's auxv is not this process's file and is left alone.
#
# 8. ARM64 code that calls libnativebridge's state queries gets the host's answer (#147).
#
#    Anti-fraud SDKs (Shumei's libsmsdk.so in WePlay) find libnativebridge.so in /proc/self/maps,
#    look its exports up in the file and call them from ARM64 code. On an ARM64 phone the library
#    is ARM64 and the call works; here it is the host's x86_64 library, the guest pc lands in code
#    that is not guest code, and berberis_HandleNoExec (0x3555f0) raises SIGSEGV: WePlay closes two
#    seconds after it starts. HandleNoExec's first 6 bytes (push rbp / mov rbp, rsp / push r15)
#    become a jump to a cave right after patch 7's (0x133140), which asks dladdr (found with
#    dlsym(RTLD_DEFAULT, "dladdr"), it is not in the PLT) what the guest pc is. When it is exactly
#    NativeBridgeError, NativeBridgeAvailable, NativeBridgeInitialized or NativeBridgeGetVersion of
#    a library named libnativebridge.so, the host function runs, its result goes to x0
#    (zero-extended) and the guest goes on at lr. These four take no arguments and only read
#    libnativebridge's own state; the app gets the true answer, nothing is hidden.
#    NativeBridgeGetError stays out: it calls into the bridge's guest loader. Every other address
#    gets SIGSEGV as before, and only addresses that got it before reach the cave.
#
# 9. An old x86_64 sigaction's restorer is not part of the ARM64 action (#188).
#
#    GuestSignalAction::Change asks host sigaction for the previous action. If there is no
#    saved guest action but the guest wants oldact, the translator wraps the old host handler.
#    It then reads the host restorer's instructions and aborts unless they match one exact
#    encoding. Blockman GO hits this in its crash reporter when installing the SIGSEGV handler.
#    The next block already clears SA_RESTORER and writes a null restorer to guest oldact:
#    that is the translation between the two ABIs, regardless of the previous host code.
#    Go straight there without reading or calling the host restorer. The check of an incoming
#    guest restorer, the host sigaction call, and the handler and mask conversions stay intact.
#
# 10. The guest's files are the same ones through their folder and in stat() (#288).
#
#    The translator's own /proc/self/maps, /proc/cpuinfo and /proc/self/exe, and the files of
#    patches 1 and 7, are found with stat(path), which leaves out the folder descriptor of openat()
#    and readlinkat(). A file named relative to an open folder went to the host: ReStrike takes the
#    linker's name from its maps, opens that folder and "linker64" in it, and got the x86_64 linker,
#    which is not the one in its memory. OpenatForGuest (0x443050) and ReadLinkAtForGuest
#    (0x4445e0) now go through a cave right after patch 8's (0x1332c0): for a relative path in /proc
#    or of the host's linker they run with "/proc/self/fd/<folder>/<path>", so every check above
#    sees the file the guest named. All other opens go on with the arguments they came with.
#    The guest's newfstatat gives the ARM64 linker's stat for the linker (0x4428cf), as maps and
#    open() already did.
#
# 11. The CPU's features and the memory map are ARM64's by every name (#288).
#
#    Patch 7 covers /proc/self/auxv only. prctl(PR_GET_AUXV) (Linux 6.4 and newer) and a thread's
#    auxv (/proc/thread-self/auxv, /proc/<pid>/task/<tid>/auxv) still gave ARM64 code the host's
#    AT_HWCAP. ReStrike's own loader asks prctl and hands the value to libc's ifunc resolvers, and
#    memmove's reads MIDR_EL1: SIGILL right after the sign-in. PrctlForGuest (0x4443a0) now goes
#    through a cave right after patch 10's (0x133540), which answers PR_GET_AUXV from
#    /system/etc/auxv.arm64. Patch 7's code (0x13307d) asks the same cave whether an auxv or maps
#    file under /proc/ belongs to a thread of this process, by the name the kernel gives it: auxv is
#    then the ARM64 one, and maps the one the translator writes for /proc/self/maps.
#
# 12. SWPB, SWPH, CASB and CASH leave no old bits in their result
#
#    These swap a byte or halfword between threads, and ARM64 clears the rest of the register that
#    gets the old value. The code both translators generate is one xchg or lock cmpxchg of that
#    size, and it left the rest as it was. A lock that swaps in a byte and tests the whole register,
#    or a loop that compares it with the zero-extended value it expected, could wait forever. The
#    interpreter does it right. Found by running the same instructions on a Raspberry Pi 5.
#
#    The calls that generate them, two in LiteTranslator::CompareAndSwapImpl (0x335a20, 0x335a56),
#    two in SwapImpl (0x336904, 0x336938) and the tail jumps of four Emit functions (0x3c77c3,
#    0x3c7d83, 0x3d490f, 0x3d4eaf), go through a cave right after patch 11's (0x1337d0), which
#    generates the same instruction and a movzx of the result behind it.
#
# 13. ARMv8.0 instructions the translator does not know
#
#    The same comparison found fcvtzs and fcvtzu with a fixed-point result in a SIMD register,
#    frecpe on doubles, frecpx, dc zva and mrs tpidrro_el0: SIGILL here, although every ARM64 phone
#    runs them. berberis::UndefinedInsn (0x45b2b0) now goes to a cave right after patch 12's
#    (0x133850), which does them on the guest's registers. Generated code ends its region with the pc still on such an
#    instruction; LiteTranslator::UndefinedInsn (0x335c53) and HeavyOptimizerFrontend::UndefinedInsn
#    (0x1403af) now end it behind one of these. Any other instruction raises a signal.
#
# 14. A signal after a fault says what an ARM64 kernel would say
#
#    brk raised SIGILL and not SIGTRAP, and any SIGILL had the si_code of a signal that somebody
#    sent, and as si_addr the pc where the translated region began. The handler's ucontext had no
#    fault_address and no NZCV in pstate, and a pstate the handler changed was not used.
#    UndefinedInsn (0x45b2ea) now queues the signal with the right siginfo, the host's handler
#    (0x343b92) hands it on, and ProcessGuestSignal (0x346716, 0x34676e) fills and reads the rest.
#    The code is in a cave right after patch 13's (0x133c00).
#
# 15. The app's handler gets the faults of SIMD loads and stores too
#
#    A fault needs recovery code that saves the guest's registers before the app's handler can run.
#    LiteTranslator, which translates all code first, generated it for loads and stores of general
#    registers only. For a SIMD register the host's handler found none, and the process ended with
#    SIGSEGV although the app had a handler. An app that makes its pages readable at the first touch
#    is hit by that, because memcpy uses SIMD registers.
#
#    LoadSimd (0x334740) and StoreSimd (0x334ab0) now generate it as Load and Store do, and the heavy
#    optimizer's LoadSimd (0x13bf17) also for one and two bytes. The host's handler (0x343c5e) also
#    finds it when the fault is not in the first instruction of the sequence, and returns from the
#    interpreter when the fault is there. The code is in a cave right after patch 14's (0x133d80).
#
#    Still without recovery: swp, cas, ldadd and their family and the exclusive loads and stores.
#
# 16. Translated code gets the free address space below 3 GB (#323)
#
#    Room for translated code is taken 4 MB at a time with MAP_32BIT, which on x86_64 means between
#    1 and 2 GB. About 740 MB of that are free in an app, and no block is ever given back: code that
#    a game loads again or writes anew is translated into new room. When the window was full,
#    MmapImplOrDie aborted the app ("CHECK failed" at mmap_posix.cc:127; Honor of Kings after 27
#    minutes). Its failure path (0x4500a7) now tries every multiple of 4 MB below 3 GB first, in a
#    cave right after patch 15's (0x133fa8). Not up to 4 GB, where the 32-bit addresses of the
#    translation cache end: translated code reaches the stubs of the translator's entry points,
#    which are in the first block between 1 and 2 GB, with a 32-bit displacement.
#
# Usage: patch-ndk-translation.py <libndk_translation.so>
#   a translator with some of the patches (the original, or one from an older build) gets the ones
#   it is missing, a fully patched one is left as it is, anything else is an error
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python3 -I leaves it out
import asmpatch  # noqa: E402

# SHA-256 prefixes: x86_64-36_r07's libndk_translation.so, then after each patch.
ORIGINAL = "fbadc774c989534a"
LINKER_ONLY = "72428dccf2d5be15"     # patch 1 (WSA-Next 0.2.4 / 15.0.20261205.3)
LINKER_VA_LIST = "f9649e9d2aef4093"  # patches 1 and 2
LINKER_VA_JVM = "40d2fd13d789405c"   # patches 1 to 3 (WSA-Next 0.2.5 - 0.2.7)
LINKER_VA_JVM_FPSIMD = "88c80ab1b4e1e74f"  # patches 1 to 4 (WSA-Next 0.2.8 - 0.2.9)
LINKER_VA_JVM_FPSIMD_MAPS = "e242aabd1dcba947"  # patches 1 to 5 (WSA-Next 0.3.0 - 0.3.2)
LINKER_VA_JVM_FPSIMD_MAPS_SP = "8e2801e2dbe6c6ab"  # patches 1 to 6 (WSA-Next 0.3.3)
LINKER_VA_JVM_FPSIMD_MAPS_SP_AUXV = "ed4d39f6b6351ed5"  # patches 1 to 7 (WSA-Next 0.3.4 - 0.3.5)
NATIVE_BRIDGE = "eace4fb10bbd804f"   # patches 1 to 8
HOST_RESTORER = "88a14df5a23a3f40"   # patches 1 to 9 (WSA-Next 0.4.8 - 0.6.0)
FOLDER_PATHS = "656d679669d33c22"    # patches 1 to 10
THREAD_FILES = "b904d0f70fa712c4"    # patches 1 to 11
BYTE_SWAPS = "159da94de7295f94"      # patches 1 to 12
MISSING_INSNS = "df66e65d1b9c0b48"   # patches 1 to 13
FAULT_SIGNALS = "9cdce286c9b97394"   # patches 1 to 14
FAULT_RECOVERY = "732b73005f75d6ad"  # patches 1 to 15
PATCHED = "7e8c5b6ee3df3f87"


def expect(data, off, blob, what):
    if bytes(data[off:off + len(blob)]) != blob:
        sys.exit(f"unexpected code for {what} at 0x{off:x}")


def write(data, source, originals):
    """Writes the patches of asm/translator/<source> (file offset = address) and returns their ranges.
    originals: {address: the original bytes there}; a range that is not listed must be padding."""
    ranges = {}
    for address, code in asmpatch.assemble(f"translator/{source}", "x86_64"):
        old = bytes(data[address:address + len(code)])
        if address in originals:
            expect(data, address, bytes.fromhex(originals[address]), source)
        elif old.strip(b"\0") and old.strip(b"\xcc"):
            sys.exit(f"{source}: no free padding at 0x{address:x}")
        data[address:address + len(code)] = code
        ranges[address] = address + len(code)
    return ranges


def load_segment(data, flags, vaddr):
    """Offset of the program header of the LOAD segment with these flags at vaddr."""
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    for off in range(phoff, phoff + phnum * phentsize, phentsize):
        if struct.unpack_from("<II", data, off) == (1, flags) and struct.unpack_from("<Q", data, off + 0x10)[0] == vaddr:
            return off
    sys.exit(f"LOAD segment at 0x{vaddr:x} not found")


def resize_load(data, flags, vaddr, old_end, new_end):
    """Grows the LOAD segment with these flags at vaddr from old_end to new_end."""
    off = load_segment(data, flags, vaddr)
    if struct.unpack_from("<QQ", data, off + 0x20) != (old_end - vaddr, old_end - vaddr):
        sys.exit(f"unexpected size of the LOAD segment at 0x{vaddr:x}")
    struct.pack_into("<QQ", data, off + 0x20, new_end - vaddr, new_end - vaddr)


def move_load_start(data, flags, old_vaddr, new_vaddr):
    """Starts the LOAD segment with these flags at old_vaddr earlier, at new_vaddr (offset = vaddr)."""
    off = load_segment(data, flags, old_vaddr)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<6Q", data, off + 8)
    if p_offset != old_vaddr or (new_vaddr - p_offset) % 0x1000 or old_vaddr - new_vaddr >= p_align:
        sys.exit(f"the LOAD segment at 0x{old_vaddr:x} cannot start at 0x{new_vaddr:x}")
    grow = old_vaddr - new_vaddr
    struct.pack_into("<5Q", data, off + 8, new_vaddr, new_vaddr, new_vaddr, p_filesz + grow, p_memsz + grow)


# The code is in asm/translator, one file per patch. Here: the original bytes each patch replaces,
# further checks of the code around them, and the ELF segments that grow over the padding they use.
RO_VADDR, RO_END = 0x0, 0x131714                # the read-only LOAD segment
TEXT_VADDR, TEXT_END = 0x134000, 0x45FE70       # the executable one
TEXT_LIMIT = 0x460000                           # the next LOAD segment
LINKER_CODE = 0x45FF00                          # patch 1, in the padding after .plt
RECORDS, MAPS_CODE = 0x131720, 0x45FF9B         # patch 5: the names, and the code after patch 1's
AUXV_CODE = 0x133000                            # patch 7, in the padding before .text


def patch_linker(data):
    ranges = write(data, "1-host-linker.S", {0x4433AA: "4885c04c0f45e0"})
    if ranges[LINKER_CODE] > TEXT_LIMIT:
        sys.exit("patch 1 does not fit before the next segment")
    resize_load(data, 5, TEXT_VADDR, TEXT_END, ranges[LINKER_CODE])


def patch_va_list_and_gencode(data):
    expect(data, 0x351457, bytes.fromhex("488b4320"), "ConvertVAList resume")
    expect(data, 0x351824, bytes.fromhex("e887b51000"), "end of the constructor's assert")
    write(data, "2-va-list.S", {
        0x351450: "4181e6ffffff7f",             # ConvertVAList, len > 0
        0x351740: "554889e58b4e18",             # GuestVAListParams constructor
        0x355FA4: "e8278e1000",                 # HeavyOptimizeRegion: GetDefaultCodePool()
        0x35623F: "4c8b4dc0488b4dc8448b45d0",   # TranslateRegionAtFirstGear
        0x356407: "4c8b4d98488b4da0448b45a8eb12",  # HandleLiteCounterThresholdReached
        0x37096E: "0f856c040000",               # GenCode, both checks and its assert block
        0x370AA2: "0f8557030000",
        0x370DE0: "4889dfe868e20e00",
    })


def patch_null_env(data):
    calls = {0x3518D1: "e82ab51000", 0x351A11: "e8eab31000", 0x351AE1: "e81ab31000"}  # std::mutex::lock
    for call in calls:
        trampoline = call - 0x31                # frame and rbx = guest state, then r12 = JNIEnv**
        expect(data, trampoline, bytes.fromhex("554889e5415741564154534883ec104889f3"), "JavaVM trampoline")
        expect(data, trampoline + 0x22, bytes.fromhex("4c8b6608"), "JNIEnv** load")
    expect(data, 0x351942, bytes.fromhex("64488b042528000000483b45d8750d4883c4105b415c415e415f5dc3"),
           "AttachCurrentThread's epilogue")
    write(data, "3-null-jnienv.S", calls)


def patch_signal_fpsimd(data):
    write(data, "4-signal-fpsimd.S", {
        0x34655D: "4881ec18060000",             # sub rsp
        0x3465E8: "488dbdc0faffffbae001000031f6e835981100",  # the short ucontext
        0x346707: "488db5c0faffff",             # its address for the handler
        0x346754: "488db578fbffff",             # x[0..30], sp and pc back from it
        0x346760: "488b8570fcffff",
        0x34676E: "488b8578fcffff49898610030000",
        0x3467B4: "4881c418060000",             # add rsp
    })


def patch_maps_linker(data):
    ranges = write(data, "5-maps-linker.S", {0x4438A6: "e8b52ecfff", 0x443B17: "e8442ccfff"})  # append
    if ranges[RECORDS] > TEXT_VADDR or ranges[MAPS_CODE] > TEXT_LIMIT:
        sys.exit("patch 5 does not fit before the next segment")
    resize_load(data, 4, RO_VADDR, RO_END, ranges[RECORDS])
    resize_load(data, 5, TEXT_VADDR, MAPS_CODE, ranges[MAPS_CODE])


def patch_guest_sp(data):
    write(data, "6-guest-sp.S", {0x35555B: "4885c074214889c3666666662e0f1f8400000000004c3943087427488b034889c3"
                                           "4885c075ef488d35df22d5ff488d156ba4d5ff31c089c7e818781000"})


def patch_auxv(data):
    expect(data, AUXV_CODE, bytes(TEXT_VADDR - AUXV_CODE), "padding between the read-only and the executable segment")
    ranges = write(data, "7-auxv.S", {0x4433AA: "e951cb0100"})  # patch 1's jump
    if ranges[AUXV_CODE] > TEXT_VADDR:
        sys.exit("patch 7 does not fit before .text")
    move_load_start(data, 5, TEXT_VADDR, AUXV_CODE)


def patch_native_bridge(data):
    write(data, "8-native-bridge.S", {0x3555F0: "554889e54157"})  # berberis_HandleNoExec


def patch_host_restorer(data):
    expect(data, 0x3430D0, bytes.fromhex(
        "a9000000047423488b4da84885c9741a48ba48c7c00f0000000f4833110fb649084883f1054809d17550"), "old host restorer check")
    expect(data, 0x3430FA, bytes.fromhex("4825fffffffb4989450849c7451000000000488b45a049894518"),
           "old action conversion for ARM64")
    write(data, "9-host-restorer.S", {0x3430D0: "a900000004"})


def patch_folder_paths(data):
    prologue = "554889e541574156"                # push rbp / mov rbp, rsp / push r15 / push r14
    write(data, "10-folder-paths.S", {0x4428CF: "488dbd40ffffff", 0x443050: prologue, 0x4445E0: prologue})


def patch_thread_files(data):
    write(data, "11-thread-files.S", {0x13307D: "488d3d80000000",  # patch 7's look at /proc/self/auxv
                                      0x4443A0: "554889e541574156"})  # as in patch 10


def patch_byte_swaps(data):
    write(data, "12-byte-swaps.S", {0x335A20: "e82b00e3ff", 0x335A56: "e8054fe3ff",
                                    0x336904: "e8d7a10000", 0x336938: "e8e3a20000",
                                    0x3C77C3: "e988e2d9ff", 0x3C7D83: "e9d82bdaff",
                                    0x3D490F: "e9ccc1f6ff", 0x3D4EAF: "e96cbdf6ff"})


def patch_missing_insns(data):
    write(data, "13-missing-insns.S", {0x1403AF: "488b334c89ff", 0x335C53: "488b73484889df",
                                       0x45B2B0: "554889e541574156"})  # as in patch 10


def patch_fault_signals(data):
    write(data, "14-fault-signals.S", {0x343B92: "498b442448488b8010030000", 0x346716: "498b3f4c89e6",
                                       0x34676E: "e87cfeffff", 0x45B2EA: "bf04000000"})


def patch_fault_recovery(data):
    write(data, "15-fault-recovery.S", {0x13BF17: "e884143200", 0x334740: "554889e54156", 0x334AB0: "554889e54157",
                                        0x343C5E: "e8ddaa1100"})


def patch_code_space(data):
    write(data, "16-code-space.S", {0x4500A7: "488d3d12f4c5ff"})


STAGES = (ORIGINAL, LINKER_ONLY, LINKER_VA_LIST, LINKER_VA_JVM, LINKER_VA_JVM_FPSIMD, LINKER_VA_JVM_FPSIMD_MAPS,
          LINKER_VA_JVM_FPSIMD_MAPS_SP, LINKER_VA_JVM_FPSIMD_MAPS_SP_AUXV, NATIVE_BRIDGE, HOST_RESTORER, FOLDER_PATHS,
          THREAD_FILES, BYTE_SWAPS, MISSING_INSNS, FAULT_SIGNALS, FAULT_RECOVERY,
          PATCHED)
PATCHES = (patch_linker, patch_va_list_and_gencode, patch_null_env, patch_signal_fpsimd,
           patch_maps_linker, patch_guest_sp, patch_auxv, patch_native_bridge, patch_host_restorer,
           patch_folder_paths, patch_thread_files, patch_byte_swaps, patch_missing_insns,
           patch_fault_signals, patch_fault_recovery, patch_code_space)


def main(path):
    data = bytearray(open(path, "rb").read())
    digest = hashlib.sha256(data).hexdigest()
    stage = next((i for i, prefix in enumerate(STAGES) if digest.startswith(prefix)), None)
    if stage is None:
        sys.exit(f"{path}: SHA-256 {digest[:16]} is not the translator these patches were made for; "
                 "the new build needs the patches worked out again")
    if stage == len(PATCHES):
        print(f"{path}: patched already")
        return
    for patch in PATCHES[stage:]:
        patch(data)
    digest = hashlib.sha256(data).hexdigest()
    if not digest.startswith(PATCHED):
        sys.exit(f"{path}: patched file has SHA-256 {digest[:16]}, expected {PATCHED}")
    open(path, "wb").write(data)
    print(f"{path}: ARM64 linker for translated code (#67), zero-argument JNI calls and "
          "CheckMachineIR fallback (#29), JNI_ERR for a null JNIEnv**, "
          "fpsimd_context in ARM64 signal ucontext (#88), one linker in /proc/self/maps (#94), "
          "guest calls that change sp (#99), ARM64 /proc/self/auxv (D#117), "
          "libnativebridge state queries from ARM64 code (#147), old host sigaction conversion (#188), "
          "files opened through their folder, CPU features and maps of a thread (#288), "
          "clean results of byte swaps, fixed-point fcvtz, frecpe, frecpx, dc zva and tpidrro_el0, "
          "SIGTRAP and full signal details, faults of SIMD loads and stores for the app's handler, "
          "room for translated code below 3 GB (#323)")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: patch-ndk-translation.py <libndk_translation.so>")
    main(sys.argv[1])
