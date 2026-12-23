/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 1: translated code that opens the host linker gets the ARM64 one (#67).
   berberis::OpenatForGuest in libndk_translation.so, x86_64-36_r07.

   Entered from 0x4433aa instead of "test rax, rax / cmovne r12, rax", where rax is the path the
   translator already chose (the main executable's real path or the guest /proc/cpuinfo) or 0, and
   r12 the guest's path. When the guest opens the host linker (/system/bin/linker64 or any name of
   the same file), it gets the guest's own linker instead: AT_BASE and dl_iterate_phdr already name
   the ARM64 linker "/system/bin/linker64", and hooking libraries (ByteHook, xDL) read its section
   headers and .symtab from that path (#67). stat() keeps invalid guest pointers harmless (EFAULT),
   as the translator's own /proc/cpuinfo check does. Only callee-saved registers are live here. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  stat_plt, 0x45f580          /* stat@plt */
    symbol  resume, 0x4433b1            /* OpenatForGuest after the cmovne */

    patch   0x4433aa                    /* was: test rax, rax / cmovne r12, rax */
    jmp     choose_path
    nop
    nop
    end_patch

    patch   0x45ff00                    /* zero padding after .plt; the segment grows over it */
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
    jne     done
    mov     rax, qword ptr [rsp]        /* st_dev */
    cmp     rax, qword ptr [rsp + 0x90]
    jne     done
    mov     rax, qword ptr [rsp + 8]    /* st_ino */
    cmp     rax, qword ptr [rsp + 0x98]
    jne     done
    lea     r12, [rip + guest_linker]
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
    end_patch
