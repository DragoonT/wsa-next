/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 4: the ARM64 signal ucontext carries a full fpsimd_context record (#88).
   berberis::ProcessGuestSignal in libndk_translation.so, x86_64-36_r07.

   The frame grows by 0x11e0 bytes and a whole ucontext_t (0x11d0) sits at rbp - 0x1820. The locals
   keep their rbp offsets. r14 is the CPUState: x[0..30] at 0, sp at 0x108, pc at 0x310, fpcr at
   0xfc, fpsr at 0x100, v[0..31] at 0x110. In the ucontext_t: regs at 0xb8, sp at 0x1b0, pc at
   0x1b8, fpsimd_context at 0x1d0 (head, fpsr, fpcr, vregs at 0x1e0). */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  memcpy_plt, 0x45fe20        /* memcpy@plt */
    symbol  memset_plt, 0x45fe30        /* memset@plt */
    symbol  run_guest_call_setup, 0x34662b /* ProcessGuestSignal after the replaced setup */
    .set    ucontext, -0x1820           /* from rbp */
    .set    fpsimd_head, 0x21046508001  /* FPSIMD_MAGIC, size 0x210 */

    patch   0x34655d                    /* was: sub rsp, 0x618 */
    sub     rsp, 0x17f8
    end_patch

    patch   0x3465e8                    /* was: the setup of the short ucontext */
    call    fill_ucontext
    jmp     run_guest_call_setup
restore_pc_and_vregs:
    mov     rax, qword ptr [rbp + ucontext + 0x1b8]
    mov     qword ptr [r14 + 0x310], rax /* pc */
    movabs  rax, fpsimd_head
    cmp     qword ptr [rbp + ucontext + 0x1d0], rax
    jne     1f                          /* the handler broke the record: v[] stays */
    lea     rdi, [r14 + 0x110]
    lea     rsi, [rbp + ucontext + 0x1e0]
    mov     edx, 0x200
    jmp     memcpy_plt
1:  ret
    .org    0x34662b, 0xcc
    end_patch

    patch   0x346707                    /* the handler's third argument; was: rbp - 0x540 */
    lea     rsi, [rbp + ucontext]
    end_patch

    patch   0x346754                    /* x[0..30] back from the ucontext; was: rbp - 0x488 */
    lea     rsi, [rbp + ucontext + 0xb8]
    end_patch

    patch   0x346760                    /* sp; was: rbp - 0x390 */
    mov     rax, qword ptr [rbp + ucontext + 0x1b0]
    end_patch

    patch   0x34676e                    /* was: pc from the short ucontext */
    call    restore_pc_and_vregs
    .org    0x34677c, 0x90
    end_patch

    patch   0x3467b4                    /* was: add rsp, 0x618 */
    add     rsp, 0x17f8
    end_patch

    patch   0x45fe70                    /* zero padding between .plt and patch 1's code */
fill_ucontext:
    push    rbx                         /* aligns rsp to 16 bytes for the calls */
    lea     rbx, [rbp + ucontext]
    mov     rdi, rbx
    xor     esi, esi
    mov     edx, 0x11d0                 /* sizeof(ucontext_t) */
    call    memset_plt
    lea     rdi, [rbx + 0xb8]
    mov     rsi, r14
    mov     edx, 0xf8                   /* x[0..30] */
    call    memcpy_plt
    mov     rax, qword ptr [r14 + 0x108]
    mov     qword ptr [rbx + 0x1b0], rax /* sp */
    mov     rax, qword ptr [r14 + 0x310]
    mov     qword ptr [rbx + 0x1b8], rax /* pc */
    movabs  rax, fpsimd_head
    mov     qword ptr [rbx + 0x1d0], rax
    mov     rax, qword ptr [r14 + 0xfc] /* low half fpcr, high half fpsr */
    ror     rax, 32                     /* the record has fpsr first */
    mov     qword ptr [rbx + 0x1d8], rax
    lea     rdi, [rbx + 0x1e0]
    lea     rsi, [r14 + 0x110]
    mov     edx, 0x200                  /* v[0..31] */
    pop     rbx
    jmp     memcpy_plt
    end_patch
