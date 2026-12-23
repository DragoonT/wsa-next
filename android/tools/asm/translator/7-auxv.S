/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 7: the guest's /proc/self/auxv holds the ARM64 values (D#117).
   berberis::OpenatForGuest in libndk_translation.so, x86_64-36_r07.

   Takes over from patch 1's code, which stays unused: the jump at 0x4433aa (where "test rax, rax / cmovne r12, rax" was)
   comes here. rax is the path the translator already chose (the main executable's real path or
   the guest /proc/cpuinfo) or 0, r12 the guest's path. As in patch 1, any name of the host linker's
   file becomes the guest's own linker (#67). New: the guest's /proc/self/auxv (any name of this
   process's auxv) becomes /system/etc/auxv.arm64, the ARM64 values the translator gives getauxval
   (D#117). The real file holds the host's x86 AT_HWCAP, whose bit 11 is HWCAP_CPUID on ARM64: Go
   libraries loaded by Android read /proc/self/auxv, believe they may read MIDR_EL1 and die with
   SIGILL in the translator.

   stat() of the guest's path comes first and keeps invalid guest pointers harmless (EFAULT); after
   it succeeded the path is read one byte at a time, never past its end. Only callee-saved
   registers are live here. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  stat_plt, 0x45f580          /* stat@plt */
    symbol  resume, 0x4433b1            /* OpenatForGuest after the cmovne */

    patch   0x133000                    /* zero padding before .text; the segment starts here now */
choose_path:
    test    rax, rax
    jne     translated
    sub     rsp, 0x130                  /* two struct stat (0x90 each), rsp stays 16-byte aligned */
    mov     rdi, r12
    mov     rsi, rsp
    call    stat_plt                    /* stat@plt: the guest's path */
    test    eax, eax
    jne     done
    lea     rdi, [rip + host_linker]
    lea     rsi, [rsp + 0x90]
    call    stat_plt                    /* stat@plt: the host linker */
    test    eax, eax
    jne     auxv
    mov     rax, qword ptr [rsp]        /* st_dev */
    cmp     rax, qword ptr [rsp + 0x90]
    jne     auxv
    mov     rax, qword ptr [rsp + 8]    /* st_ino */
    cmp     rax, qword ptr [rsp + 0x98]
    jne     auxv
    lea     r12, [rip + guest_linker]
    jmp     done
auxv:
    lea     rsi, [rip + proc_prefix]    /* only paths that start with "/proc/" */
    mov     rdi, r12
prefix:
    mov     al, byte ptr [rsi]
    test    al, al
    je      proc
    cmp     al, byte ptr [rdi]          /* stops at the guest string's NUL: it differs */
    jne     done
    inc     rsi
    inc     rdi
    jmp     prefix
proc:
    lea     rdi, [rip + proc_auxv]
    lea     rsi, [rsp + 0x90]
    call    stat_plt                    /* stat@plt: this process's auxv */
    test    eax, eax
    jne     done
    mov     rax, qword ptr [rsp]
    cmp     rax, qword ptr [rsp + 0x90]
    jne     done
    mov     rax, qword ptr [rsp + 8]
    cmp     rax, qword ptr [rsp + 0x98]
    jne     done
    lea     r12, [rip + guest_auxv]
done:
    add     rsp, 0x130
    jmp     resume
translated:
    mov     r12, rax
    jmp     resume
host_linker:
    .asciz  "/system/bin/linker64"
guest_linker:
    .asciz  "/system/bin/arm64/linker64"
proc_prefix:
    .asciz  "/proc/"
proc_auxv:
    .asciz  "/proc/self/auxv"
guest_auxv:
    .asciz  "/system/etc/auxv.arm64"
    end_patch

    patch   0x4433aa                    /* was: patch 1's jump */
    jmp     choose_path
    end_patch
