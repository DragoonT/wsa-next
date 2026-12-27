/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 14: the signal an app gets after a fault says what an ARM64 kernel would say.
   berberis in libndk_translation.so, x86_64-36_r07.

   For any instruction it does not run the translator called raise(SIGILL). ARM64 Linux raises
   SIGTRAP for brk, and si_code says why a signal came: TRAP_BRKPT and ILL_ILLOPC, both 1. After
   raise() there is SI_TKILL, somebody sent it. An app that sets a SIGTRAP handler and runs brk never
   saw it. The code here queues the signal to its own thread with the siginfo it should have. The
   host's handler takes a SIGILL with a positive si_code for a fault of the translator, so that one
   goes with SI_QUEUE and the pc twice, and gets its si_code when the guest's copy is made. si_addr
   is the instruction now; it was the pc where the translated region began.

   The handler's ucontext had no fault_address and no NZCV in pstate, and a changed pstate was not
   used. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  raise_signal, 0x45b2ef      /* UndefinedInsn: its epilogue and raise(edi) */
    symbol  restore_context, 0x3465ef   /* patch 4: pc and the SIMD registers from the ucontext */
    symbol  to_guest_nzcv, 0x45b760     /* intrinsics::Arm64ToGuestNZCV(uint16_t) */
    symbol  to_host_nzcv, 0x45b790      /* intrinsics::Arm64ToHostNZCV(uint32_t) */
    .set    siginfo_size, 0x80
    .set    si_signo, 0
    .set    si_code, 8
    .set    si_addr, 16
    .set    si_value, 24
    .set    SI_QUEUE, -1
    .set    nr_getpid, 39
    .set    nr_gettid, 186
    .set    nr_rt_tgsigqueueinfo, 297
    .set    SIGILL, 4
    .set    SIGTRAP, 5
    .set    SIGBUS, 7
    .set    SIGSEGV, 11
    .set    brk_mask, 0xffe0001f        /* all but the number in brk #number */
    .set    brk_insn, 0xd4200000
    .set    thread_state, 0x48          /* GuestThread: ThreadState* */
    .set    state_flags, 0xf8           /* ThreadState: the flags as x86_64 has them */
    .set    state_pc, 0x310
    .set    mc_fault_address, -0x1770   /* ProcessGuestSignal: mcontext_t in its frame */
    .set    mc_pstate, -0x1660

    patch   0x133c00                    /* after patch 13's code, before .text */
fault_signal:                           /* rbx: the instruction */
    sub     rsp, siginfo_size
    mov     rdi, rsp
    xor     eax, eax
    mov     ecx, siginfo_size / 8
    rep     stosq
    mov     edx, SIGILL
    mov     ecx, SI_QUEUE
    mov     eax, [rbx]
    and     eax, brk_mask
    cmp     eax, brk_insn
    jne     1f
    mov     edx, SIGTRAP
    mov     ecx, 1
1:  mov     [rsp + si_signo], edx
    mov     [rsp + si_code], ecx
    mov     [rsp + si_addr], rbx
    mov     [rsp + si_value], rbx
    mov     eax, nr_getpid
    syscall
    mov     r8d, eax
    mov     eax, nr_gettid
    syscall
    mov     esi, eax
    mov     edi, r8d
    mov     r10, rsp
    mov     eax, nr_rt_tgsigqueueinfo
    syscall
    add     rsp, siginfo_size
    test    eax, eax
    jnz     2f
    add     rsp, 8                      /* the end of UndefinedInsn, without raise() */
    pop     rbx
    pop     r14
    pop     r15
    pop     rbp
    ret
2:  mov     edi, edx
    jmp     raise_signal

guest_siginfo:                          /* r12: GuestThread, r14: the host's siginfo, rbx: the guest's */
    mov     rax, [r14 + si_addr]
    cmp     dword ptr [r14 + si_signo], SIGILL
    jne     1f
    cmp     dword ptr [r14 + si_code], SI_QUEUE
    jne     1f
    cmp     [r14 + si_value], rax
    jne     1f
    mov     dword ptr [rbx + si_code], 1
    mov     qword ptr [rbx + si_value], 0
    ret
1:  mov     rax, [r12 + thread_state]
    mov     rax, [rax + state_pc]
    ret

fill_context:                           /* rbx: siginfo, r12: the arguments, r14: ThreadState, r15: the action */
    sub     rsp, 8
    mov     eax, [rbx + si_signo]
    cmp     eax, SIGSEGV
    je      1f
    cmp     eax, SIGBUS
    jne     2f
1:  cmp     dword ptr [rbx + si_code], 0
    jle     2f
    mov     rax, [rbx + si_addr]
    mov     [rbp + mc_fault_address], rax
2:  movzx   edi, word ptr [r14 + state_flags]
    call    to_guest_nzcv
    mov     [rbp + mc_pstate], rax
    mov     rdi, [r15]
    mov     rsi, r12
    add     rsp, 8
    ret

read_context:                           /* r14: ThreadState */
    sub     rsp, 8
    call    restore_context
    movzx   edi, word ptr [r14 + state_flags]
    call    to_guest_nzcv
    mov     edi, [rbp + mc_pstate]
    and     edi, 0xf0000000
    cmp     eax, edi
    je      1f
    call    to_host_nzcv
    mov     [r14 + state_flags], ax
1:  add     rsp, 8
    ret
    end_patch

    patch   0x343b92                    /* the host's signal handler: si_addr of SIGILL and SIGFPE */
    call    guest_siginfo               /* was: mov rax, [r12 + 0x48] / mov rax, [rax + 0x310] */
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    end_patch
    patch   0x346716                    /* ProcessGuestSignal, before the guest's handler */
    call    fill_context                /* was: mov rdi, [r15] / mov rsi, r12 */
    nop
    end_patch
    patch   0x34676e                    /* ProcessGuestSignal, after it */
    call    read_context                /* was: call restore_context */
    end_patch
    patch   0x45b2ea                    /* UndefinedInsn */
    jmp     fault_signal                /* was: mov edi, SIGILL */
    end_patch
