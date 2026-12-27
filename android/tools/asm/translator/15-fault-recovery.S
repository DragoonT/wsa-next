/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 15: an app's own handler gets every memory fault, not only those of plain loads and stores.
   berberis in libndk_translation.so, x86_64-36_r07.

   For a load or store of a general register the translator notes where to go on when it faults: the
   guest's registers are saved and the app's SIGSEGV or SIGBUS handler runs. LiteTranslator, which
   translates all code first, had no such place for SIMD loads and stores, the heavy optimizer none
   for a SIMD load of one or two bytes, and the interpreter none for what it reads and writes itself.
   A fault there ended the process although the app had a handler. An app that makes its pages
   readable at the first touch is hit by that, because memcpy uses SIMD registers.

   Still without one: swp, cas, ldadd and their family and the exclusive loads and stores. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  arena_block, 0x136bf0       /* allocates a block of block_size for an arena */
    symbol  emit_jmp, 0x1426b0          /* Assembler: Jmp(Label*) */
    symbol  recovery_point, 0x3345b0    /* Assembler: SetRecoveryPoint(Label*) */
    symbol  exit_generated_code, 0x45e220 /* LiteTranslator::ExitGeneratedCode(pc)@plt */
    symbol  find_recovery_code, 0x45e740 /* FindRecoveryCode(pc, ThreadState*)@plt */
    symbol  load_simd_body, 0x334746
    symbol  store_simd_body, 0x334ab6
    symbol  load_without_recovery, 0x45d3a0 /* HeavyOptimizerFrontend::LoadWithoutRecovery@plt */
    symbol  recovery_block, 0x45d3d0    /* HeavyOptimizerFrontend::GenRecoveryBlockForLastInsn()@plt */
    symbol  interpreted, 0x45b006       /* berberis_entry_Interpret after the call of InterpretInsn */
    symbol  exchange_locked, 0x45b254   /* ReservationExchange: from here to exchange_end it holds the lock */
    symbol  exchange_end, 0x45b28d
    symbol  text_start, 0x134000
    symbol  text_end, 0x45cd2a
    .set    lite_assembler, 8           /* LiteTranslator */
    .set    lite_code, 0x28             /* its machine code: an arena, start and current pointer */
    .set    lite_pc, 0x48
    .set    arena_block_list, 0
    .set    arena_current, 8
    .set    arena_end, 0x10
    .set    code_start, 0x18
    .set    code_current, 0x20
    .set    block_size, 0x20000
    .set    state_residence, 0x341      /* ThreadState: 1 in generated code */
    .set    uc_r10, 0x38
    .set    uc_rdi, 0x68
    .set    uc_rbp, 0x78
    .set    uc_rsp, 0xa0
    .set    uc_rip, 0xa8
    .set    longest_sequence, 96        /* bytes of x86_64 code for one instruction */
    .set    deepest_frame, 0x4000

    patch   0x133d80                    /* after patch 14's code, before .text */
load_simd:
    lea     r11, [rip + 1f]
    jmp     with_recovery
1:  push    rbp                         /* as LoadSimd began */
    mov     rbp, rsp
    push    r14
    jmp     load_simd_body
store_simd:
    lea     r11, [rip + 1f]
    jmp     with_recovery
1:  push    rbp
    mov     rbp, rsp
    push    r15
    jmp     store_simd_body

load_small:                             /* rdi: HeavyOptimizerFrontend; the load gets the recovery block */
    push    rbx
    push    r12
    sub     rsp, 8
    mov     rbx, rdi
    call    load_without_recovery
    mov     r12d, eax
    mov     rdi, rbx
    call    recovery_block
    mov     eax, r12d
    add     rsp, 8
    pop     r12
    pop     rbx
    ret

with_recovery:                          /* r11: a function of LiteTranslator that emits one access */
    push    rbp
    mov     rbp, rsp
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r9
    push    r8
    push    rcx
    push    rdx
    push    rsi
    push    r11
    mov     rbx, rdi
    call    new_label
    mov     r12, rax                    /* where to go on after a fault */
    lea     rdi, [rbx + lite_assembler]
    mov     rsi, r12
    call    recovery_point
    pop     r11
    pop     rsi
    pop     rdx
    pop     rcx
    pop     r8
    pop     r9
    mov     rdi, rbx
    call    r11
    mov     r14, rax
    call    new_label
    mov     r13, rax                    /* the code after the access */
    lea     rdi, [rbx + lite_assembler]
    mov     rsi, r13
    call    emit_jmp
    mov     rax, r12
    call    bind_label
    mov     rdi, rbx
    mov     rsi, [rbx + lite_pc]
    call    exit_generated_code
    mov     rax, r13
    call    bind_label
    mov     rax, r14
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    pop     rbp
    ret

bind_label:                             /* rax: the label, rbx: LiteTranslator */
    mov     rdx, [rbx + lite_code]
    mov     ecx, [rdx + code_current]
    sub     ecx, [rdx + code_start]
    mov     [rax], ecx
    ret

new_label:                              /* rbx: LiteTranslator; a label from its arena, as Load takes one */
    push    r14
    mov     r14, [rbx + lite_code]
    mov     rax, [r14 + arena_current]
    add     rax, 3
    and     rax, -4
    lea     rcx, [rax + 4]
    cmp     rcx, [r14 + arena_end]
    jbe     1f
    call    arena_block
    mov     qword ptr [rax], block_size
    mov     rcx, [r14 + arena_block_list]
    mov     [rax + 8], rcx
    mov     [r14 + arena_block_list], rax
    lea     rcx, [rax + block_size]
    mov     [r14 + arena_end], rcx
    add     rax, 0x10
    lea     rcx, [rax + 4]
1:  mov     [r14 + arena_current], rcx
    mov     dword ptr [rax], -1
    pop     r14
    ret

find_recovery:                          /* rdi: the pc, rsi: ThreadState, r15: ucontext_t of the fault */
    push    rbx
    push    r13
    push    r14
    mov     rbx, rdi
    mov     r13, rsi
    call    find_recovery_code
    test    rax, rax
    jnz     9f
    cmp     byte ptr [r13 + state_residence], 1
    jne     3f
    mov     r14d, 1                     /* with_recovery notes the first instruction of a sequence */
1:  mov     rdi, rbx
    sub     rdi, r14
    mov     rsi, r13
    call    find_recovery_code
    test    rax, rax
    jnz     2f
    inc     r14d
    cmp     r14d, longest_sequence
    jb      1b
    jmp     8f
2:  lea     rcx, [rax - 5]              /* the jump over the recovery code ends the sequence */
    cmp     rbx, rcx
    jae     8f
    sub     rcx, rbx
    cmp     rcx, longest_sequence
    ja      8f
    cmp     byte ptr [rax - 5], 0xe9
    jne     8f
    jmp     9f
3:  lea     rcx, [rip + text_start]     /* the interpreter: return to its caller */
    cmp     rbx, rcx
    jb      8f
    lea     rcx, [rip + text_end]
    cmp     rbx, rcx
    jae     8f
    lea     rax, [rip + interpreted]
    mov     rdx, [r15 + uc_rsp]
    lea     rsi, [rdx + deepest_frame]
    mov     rcx, [r15 + uc_rbp]
4:  cmp     rcx, rdx
    jb      8f
    cmp     rcx, rsi
    jae     8f
    cmp     [rcx + 8], rax
    je      5f
    lea     rdx, [rcx + 8]
    mov     rcx, [rcx]
    jmp     4b
5:  cmp     [rcx], r13
    jne     8f
    lea     rdx, [rip + exchange_locked]
    cmp     rbx, rdx
    jb      6f
    lea     rdx, [rip + exchange_end]
    cmp     rbx, rdx
    jae     6f
    mov     rdx, [r15 + uc_r10]         /* unlock the reservation */
    mov     rsi, [r15 + uc_rdi]
    mov     qword ptr [rdx + rsi * 8], 0
6:  add     rcx, 0x10
    mov     [r15 + uc_rsp], rcx
    mov     [r15 + uc_rbp], r13
    jmp     9f
8:  xor     eax, eax
9:  pop     r14
    pop     r13
    pop     rbx
    ret
    end_patch

    patch   0x13bf17                    /* HeavyOptimizerFrontend::LoadSimd, one or two bytes */
    call    load_small                  /* was: call LoadWithoutRecovery */
    end_patch
    patch   0x334740                    /* LiteTranslator::LoadSimd */
    jmp     load_simd
    nop
    end_patch
    patch   0x334ab0                    /* LiteTranslator::StoreSimd */
    jmp     store_simd
    nop
    end_patch
    patch   0x343c5e                    /* the host's signal handler */
    call    find_recovery               /* was: call FindRecoveryCode */
    end_patch
