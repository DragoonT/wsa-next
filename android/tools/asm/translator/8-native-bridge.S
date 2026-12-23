/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 8: libnativebridge's state queries work from ARM64 code (#147).
   berberis_HandleNoExec in libndk_translation.so, x86_64-36_r07.

   Translated ARM64 code that jumps to an address that is not guest code ends up in
   berberis_HandleNoExec, which raises SIGSEGV for the guest. Anti-fraud SDKs (Shumei's libsmsdk.so
   in WePlay, #147) look up libnativebridge.so in /proc/self/maps, find its exports in the file and
   call them from ARM64 code. On an ARM64 phone that library is ARM64 and the call works; here it is
   the host's x86_64 library and the app dies.

   The jump at 0x3555f0 (HandleNoExec's first 6 bytes: push rbp / mov rbp, rsp / push r15) comes
   here with rdi = ThreadState (CPUState at 0: x[i] at 8 * i, lr = x30 at 0xf0, insn_addr at 0x310).
   If the guest pc is exactly one of the libnativebridge exports listed below, as dladdr() names it,
   the host function runs, its result goes to x0 (zero-extended) and the guest goes on at lr, as
   after a "ret". These four take no arguments and only read libnativebridge's own state.
   NativeBridgeGetError is left out on purpose: it calls into the bridge's guest loader, and in a
   test it returned a pointer into the Java heap. Anything else runs HandleNoExec as before.

   dladdr is not in the translator's PLT: dlsym(RTLD_DEFAULT, "dladdr") finds bionic's. This path
   runs only where the guest would otherwise get SIGSEGV, so nothing is cached. At the jump rsp is
   8 mod 16 (HandleNoExec is reached by a sibling jump from berberis_entry_NoExec); three pushes and
   0x20 bytes of Dl_info keep every call 16-byte aligned. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  dlsym_plt, 0x45ec20         /* dlsym@plt */
    symbol  strcmp_plt, 0x45eb00        /* strcmp@plt */
    symbol  strrchr_plt, 0x45fa30       /* strrchr@plt */
    symbol  resume, 0x3555f6            /* HandleNoExec after push r15 */
    .set    lr_offset, 0xf0             /* CPUState x[30] */
    .set    pc_offset, 0x310            /* CPUState insn_addr */

    patch   0x133140                    /* after patch 7's code, before .text */
no_exec:
    test    rdi, rdi
    je      original                    /* HandleNoExec's own CHECK(state) */
    push    rbx
    push    r12
    push    r13
    sub     rsp, 0x20                   /* Dl_info: dli_fname, dli_fbase, dli_sname, dli_saddr */
    mov     rbx, rdi
    xor     edi, edi                    /* RTLD_DEFAULT */
    lea     rsi, [rip + dladdr_name]
    call    dlsym_plt
    test    rax, rax
    je      not_ours
    mov     rdi, qword ptr [rbx + pc_offset]
    mov     rsi, rsp
    call    rax                         /* dladdr(guest pc, &info) */
    test    eax, eax
    je      not_ours
    mov     rax, qword ptr [rsp + 0x18] /* the symbol starts at the guest pc */
    cmp     rax, qword ptr [rbx + pc_offset]
    jne     not_ours
    mov     rdi, qword ptr [rsp]
    test    rdi, rdi
    je      not_ours
    mov     esi, 0x2f                   /* '/' */
    call    strrchr_plt
    test    rax, rax
    je      not_ours
    mov     rdi, rax
    lea     rsi, [rip + library_name]
    call    strcmp_plt
    test    eax, eax
    jne     not_ours
    mov     r12, qword ptr [rsp + 0x10]
    test    r12, r12
    je      not_ours
    lea     r13, [rip + functions]
next:
    cmp     byte ptr [r13], 0           /* result width; 0 ends the list */
    je      not_ours
    mov     rdi, r12
    lea     rsi, [r13 + 1]
    call    strcmp_plt
    test    eax, eax
    je      found
skip:
    inc     r13
    cmp     byte ptr [r13], 0
    jne     skip
    inc     r13
    jmp     next
found:
    call    qword ptr [rbx + pc_offset] /* the host function, no arguments */
    movzx   ecx, byte ptr [r13]
    cmp     ecx, 1
    jne     not_bool
    movzx   eax, al
not_bool:
    cmp     ecx, 4
    jne     result
    mov     eax, eax
result:
    mov     qword ptr [rbx], rax        /* x0 */
    mov     rax, qword ptr [rbx + lr_offset]
    mov     qword ptr [rbx + pc_offset], rax
    add     rsp, 0x20
    pop     r13
    pop     r12
    pop     rbx
    ret                                 /* back to ExecuteGuest, which goes on at lr */
not_ours:
    mov     rdi, rbx
    add     rsp, 0x20
    pop     r13
    pop     r12
    pop     rbx
original:
    push    rbp
    mov     rbp, rsp
    push    r15
    jmp     resume
dladdr_name:
    .asciz  "dladdr"
library_name:
    .asciz  "/libnativebridge.so"
functions:                              /* [result width][name], bool = 1, uint32_t = 4 */
    .byte   1
    .asciz  "NativeBridgeError"
    .byte   1
    .asciz  "NativeBridgeAvailable"
    .byte   1
    .asciz  "NativeBridgeInitialized"
    .byte   4
    .asciz  "NativeBridgeGetVersion"
    .byte   0
    end_patch

    patch   0x3555f0                    /* was: push rbp / mov rbp, rsp / push r15 */
    jmp     no_exec
    nop
    end_patch
