/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 13: the ARMv8.0 instructions the translator does not know.
   berberis::UndefinedInsn, and UndefinedInsn of LiteTranslator and HeavyOptimizerFrontend, in
   libndk_translation.so, x86_64-36_r07.

   A comparison of about 15000 ARM64 instructions with a Cortex-A76 found these that every ARM64
   CPU has and that ended an app with SIGILL here:

     fcvtzs, fcvtzu  Sd, Sn, #fbits and Dd, Dn, #fbits (a fixed-point result in a SIMD register)
     frecpe          Dd, Dn and Vd.2D, Vn.2D
     frecpx          Sd, Sn and Dd, Dn
     dc zva          (DCZID_EL0 says that it is not there, but not every app asks)
     mrs             Xt, tpidrro_el0 (always 0 in a 64-bit app)

   For an instruction the translator does not know, the interpreter calls UndefinedInsn with its
   address, and generated code does the same and ends the region with the pc still on it. The code
   here does the instruction on the guest's registers and moves the guest's pc behind it. The
   interpreter leaves both alone after this call, and the regions now end with the pc behind an
   instruction that is one of these. Everything else goes on to raise SIGILL as before.

   Generated code has the guest's state in rbp. The heavy optimizer's calls UndefinedInsn itself, the
   lite translator's through a function that saves rbp first. The interpreter's callers have it in
   different places, so for them it comes from the current thread.

   NaN results and the estimates are the ones of the ARM manual (FPRecipEstimate, FPRecpX) for the
   default FPCR. The exception flags in FPSR stay as they are, as in the rest of the translator. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  current_thread, 0x45d020    /* berberis::GetCurrentGuestThread()@plt */
    symbol  undefined_resume, 0x45b2b8  /* UndefinedInsn after push r14 */
    symbol  lite_return, 0x336b8e       /* after the call in the lite translator's function */
    symbol  text_start, 0x134000
    symbol  text_end, 0x45cd2a
    .set    thread_state, 0x48          /* GuestThread: ThreadState* */
    .set    state_v, 0x110              /* ThreadState: v0 to v31 */
    .set    state_pc, 0x310
    .set    fixed_mask, 0xdf80fc00      /* all but U, immh:immb, Rn and Rd */
    .set    fixed_insn, 0x5f00fc00
    .set    fixed_sizes, 0x600000       /* immh is 1xxx for D and 01xx for S; 001x is FP16 */
    .set    register_mask, 0xfffffc00   /* all but Rn and Rd */
    .set    frecpe_d, 0x5ee1d800
    .set    frecpe_2d, 0x4ee1d800
    .set    frecpx_d, 0x5ee1f800
    .set    frecpx_s, 0x5ea1f800
    .set    dc_zva, 0xd50b7420          /* these two: all but Rt */
    .set    mrs_tpidrro, 0xd53bd060
    .set    zva_block, 64
    .set    bit_fixed, 24
    .set    bit_scalar, 28
    .set    bit_unsigned, 29
    .set    bit_double, 22
    .set    bit_frecpx, 13

    patch   0x133850                    /* after patch 12's code, before .text */
undefined_entry:                        /* rdi: the instruction */
    mov     eax, [rdi]
    call    is_known
    jc      1f
    push    rbp                         /* as UndefinedInsn began */
    mov     rbp, rsp
    push    r15
    push    r14
    jmp     undefined_resume
1:  mov     rsi, [rsp]                  /* who called */
    mov     rdx, rbp
    lea     r8, [rip + text_start]
    cmp     rsi, r8
    jb      2f                          /* the heavy optimizer's code */
    lea     r8, [rip + text_end]
    cmp     rsi, r8
    jae     2f
    mov     rdx, [rbp]
    lea     r8, [rip + lite_return]
    cmp     rsi, r8
    je      2f                          /* the lite translator's code */
    push    rax
    call    current_thread
    mov     rdx, [rax + thread_state]
    pop     rax
2:  mov     ecx, eax
    mov     rax, rdx
    add     qword ptr [rax + state_pc], 4
    mov     esi, ecx
    and     esi, 0x1f
    mov     edx, ecx
    and     edx, 0xffffffe0
    cmp     edx, mrs_tpidrro
    jne     1f
    cmp     esi, 31                     /* xzr */
    je      2f
    mov     qword ptr [rax + rsi * 8], 0
2:  ret
1:  cmp     edx, dc_zva
    jne     1f
    xor     edi, edi
    cmp     esi, 31
    je      2f
    mov     rdi, [rax + rsi * 8]
2:  and     rdi, -zva_block
    xor     eax, eax
    mov     ecx, zva_block / 8
    rep     stosq
    ret
1:
    mov     esi, ecx
    shr     esi, 5
    and     esi, 31
    shl     esi, 4
    lea     rsi, [rax + rsi + state_v]  /* Vn */
    mov     edi, ecx
    and     edi, 31
    shl     edi, 4
    lea     rdi, [rax + rdi + state_v]  /* Vd */
    bt      ecx, bit_fixed
    jnc     reciprocal

    /* fcvtzs, fcvtzu: truncate Vn * 2^fbits. A double holds the product of a single exactly, and that
       of a double unless it is too large for the result anyway. NaN gives 0. */
    mov     edx, ecx
    shr     edx, 16
    and     edx, 0x7f                   /* immh:immb */
    mov     r8d, 1023 + 128
    movsd   xmm0, [rsi]
    bt      ecx, bit_double
    jc      1f
    mov     r8d, 1023 + 64
    cvtss2sd xmm0, xmm0
1:  sub     r8d, edx                    /* fbits, as the exponent of a double */
    shl     r8, 52
    movq    xmm1, r8
    mulsd   xmm0, xmm1
    xor     eax, eax
    ucomisd xmm0, xmm0
    jp      store_scalar
    bt      ecx, bit_double
    jc      2f
    mov     rdx, 0xc1e0000000000000     /* -2^31 */
    mov     r8, 0x41dfffffffc00000      /* 2^31 - 1 */
    bt      ecx, bit_unsigned
    jnc     3f
    xor     edx, edx
    mov     r8, 0x41efffffffe00000      /* 2^32 - 1 */
3:  movq    xmm1, rdx
    maxsd   xmm0, xmm1
    movq    xmm1, r8
    minsd   xmm0, xmm1
    cvttsd2si rax, xmm0
    mov     eax, eax
    jmp     store_scalar
2:  mov     rdx, 0x43e0000000000000     /* 2^63 */
    movq    xmm1, rdx
    bt      ecx, bit_unsigned
    jc      4f
    cvttsd2si rax, xmm0                 /* 0x8000000000000000 when it does not fit */
    ucomisd xmm0, xmm1
    jb      store_scalar
    dec     rax
    jmp     store_scalar
4:  xorps   xmm2, xmm2
    ucomisd xmm0, xmm2
    jbe     store_scalar
    ucomisd xmm0, xmm1
    jae     5f
    cvttsd2si rax, xmm0
    jmp     store_scalar
5:  subsd   xmm0, xmm1
    or      rax, -1
    ucomisd xmm0, xmm1
    jae     store_scalar
    cvttsd2si rax, xmm0
    btc     rax, 63
store_scalar:                           /* the rest of Vd is cleared */
    mov     [rdi], rax
    mov     qword ptr [rdi + 8], 0
    ret

reciprocal:
    bt      ecx, bit_frecpx
    jnc     estimate

    /* frecpx: the sign and the inverted exponent, 1 below the largest one for zeros and denormals */
    mov     rax, [rsi]
    bt      ecx, bit_double
    jnc     1f
    mov     rdx, rax
    btr     rdx, 63
    mov     r8, 0x7ff0000000000000
    cmp     rdx, r8
    ja      quiet_double
    and     rdx, r8
    xor     rdx, r8
    cmp     rdx, r8
    jne     2f
    mov     rdx, 0x7fe0000000000000
2:  shr     rax, 63
    shl     rax, 63
    or      rax, rdx
    jmp     store_scalar
quiet_double:
    bts     rax, 51
    jmp     store_scalar
1:  mov     eax, eax
    mov     edx, eax
    btr     edx, 31
    cmp     edx, 0x7f800000
    ja      3f
    and     edx, 0x7f800000
    xor     edx, 0x7f800000
    cmp     edx, 0x7f800000
    jne     4f
    mov     edx, 0x7f000000
4:  and     eax, 0x80000000
    or      eax, edx
    jmp     store_scalar
3:  bts     eax, 22
    jmp     store_scalar

estimate:
    bt      ecx, bit_scalar
    jnc     1f
    mov     rax, [rsi]
    call    reciprocal_estimate
    jmp     store_scalar
1:  push    qword ptr [rsi + 8]         /* Vd can be Vn */
    mov     rax, [rsi]
    call    reciprocal_estimate
    mov     [rdi], rax
    pop     rax
    call    reciprocal_estimate
    mov     [rdi + 8], rax
    ret

reciprocal_estimate:                    /* rax: a double, then its estimate; keeps rdi */
    mov     rcx, rax
    btr     rcx, 63                     /* the value without its sign */
    mov     rsi, rax
    xor     rsi, rcx                    /* the sign */
    mov     r8, 0x7ff0000000000000
    cmp     rcx, r8
    ja      5f
    mov     rax, rsi
    je      6f                          /* infinity gives zero */
    mov     rdx, rcx
    shr     rdx, 50
    jz      7f                          /* below 2^-1024 gives infinity */
    mov     rdx, rcx
    shr     rdx, 52                     /* the exponent */
    shl     rcx, 12                     /* the fraction, from bit 63 down */
    test    edx, edx
    jnz     2f
    add     rcx, rcx                    /* a denormal: up to its first 1 */
    jc      2f
    add     rcx, rcx
    dec     edx
2:  shr     rcx, 56
    lea     ecx, [rcx * 2 + 0x201]      /* 1.fraction in 9 bits, and a half */
    mov     r9d, 2045
    sub     r9d, edx                    /* the exponent of the result */
    mov     eax, 0x80000
    xor     edx, edx
    div     ecx
    inc     eax
    shr     eax, 1
    movzx   eax, al
    shl     rax, 44
    test    r9d, r9d
    jg      4f
    bts     rax, 52                     /* a denormal result: the leading 1 becomes a digit */
    shr     rax, 1
    test    r9d, r9d
    jz      4f
    shr     rax, 1
    xor     r9d, r9d
4:  shl     r9, 52
    or      rax, r9
    or      rax, rsi
6:  ret
7:  or      rax, r8
    ret
5:  bts     rax, 51                     /* a NaN stays, quiet */
    ret

is_known:                               /* eax: an instruction; carry set for one of the above */
    mov     ecx, eax
    and     ecx, fixed_mask
    cmp     ecx, fixed_insn
    jne     1f
    test    eax, fixed_sizes
    jnz     2f
3:  clc
    ret
1:  mov     ecx, eax
    and     ecx, 0xffffffe0
    cmp     ecx, dc_zva
    je      2f
    cmp     ecx, mrs_tpidrro
    je      2f
    and     ecx, register_mask
    cmp     ecx, frecpe_d
    je      2f
    cmp     ecx, frecpe_2d
    je      2f
    cmp     ecx, frecpx_d
    je      2f
    cmp     ecx, frecpx_s
    jne     3b
2:  stc
    ret

heavy_exit:                             /* rsi: the pc after this region, for ExitGeneratedCode */
    mov     rsi, [rbx]
    mov     rdi, r15
    jmp     1f
lite_exit:
    mov     rsi, [rbx + 0x48]
    mov     rdi, rbx
1:  mov     eax, [rsi]
    call    is_known
    jnc     2f
    add     rsi, 4
2:  ret
    end_patch

    patch   0x1403af                    /* HeavyOptimizerFrontend::UndefinedInsn */
    call    heavy_exit                  /* was: mov rsi, [rbx] / mov rdi, r15 */
    nop
    end_patch

    patch   0x335c53                    /* LiteTranslator::UndefinedInsn */
    call    lite_exit                   /* was: mov rsi, [rbx + 0x48] / mov rdi, rbx */
    nop
    nop
    end_patch

    patch   0x45b2b0                    /* was: push rbp / mov rbp, rsp / push r15 / push r14 */
    jmp     undefined_entry
    nop
    nop
    nop
    end_patch
