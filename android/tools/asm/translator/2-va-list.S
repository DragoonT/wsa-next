/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 2: zero-argument JNI calls and CheckMachineIR failures (#29, zoutao212).
   libndk_translation.so, x86_64-36_r07.

   GuestVAListParams(GuestAddr) checked the guest's va_list before ConvertVAList knew that there is
   anything to read. For a method without arguments nobody initialised it, and the check aborted.
   The constructor now only keeps the pointer, and ConvertVAList reads the va_list, with the same
   checks, when there is at least one argument.

   When CheckMachineIR fails, GenCode returns without machine code instead of aborting, and its
   callers fall back to the lite translator or to the interpreter. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  convert_resume, 0x351457    /* ConvertVAList after the replaced and */
    symbol  log_assert_plt, 0x45cdb0    /* __android_log_assert@plt */
    symbol  str_tag, 0xa7867            /* the constructor's own assert strings */
    symbol  str_file, 0xabb7a
    symbol  str_chk_gr_al, 0xb3e92
    symbol  str_chk_gr_msg, 0xacfc6
    symbol  get_code_pool_plt, 0x45edd0 /* GetDefaultCodePool@plt */
    symbol  heavy_after_call, 0x355fa9  /* HeavyOptimizeRegion after GetDefaultCodePool() */
    symbol  heavy_pack_result, 0x355fd2
    symbol  gearup_try_lite, 0x356326   /* HandleLiteCounterThresholdReached */
    symbol  gearup_set_trans, 0x356427
    symbol  firstgear_interpret, 0x35618c /* TranslateRegionAtFirstGear */
    symbol  firstgear_set_trans, 0x35624b
    symbol  gencode_epilogue, 0x370d9b

    patch   0x351450                    /* ConvertVAList, len > 0; was: and r14d, 0x7fffffff */
    jmp     read_va_list
    nop
    nop
    end_patch

    patch   0x351740                    /* GuestVAListParams(GuestAddr) and the code after it */
    mov     dword ptr [rdi], -1         /* not read yet */
    mov     qword ptr [rdi + 0x10], rsi /* the guest's va_list */
    ret
    .org    0x351750, 0xcc

read_va_list:
    and     r14d, 0x7fffffff            /* the instruction replaced */
    cmp     dword ptr [rbx], -1
    jne     convert_resume              /* read already */
    mov     rsi, qword ptr [rbx + 0x10]
    mov     ecx, dword ptr [rsi + 0x18] /* __gr_offs */
    test    ecx, ecx
    jg      bad_va_list
    neg     ecx
    test    cl, 7
    jne     bad_va_list
    mov     eax, dword ptr [rsi + 0x1c] /* __vr_offs */
    test    eax, eax
    jg      bad_va_list
    neg     eax
    test    al, 0xf
    jne     bad_va_list
    shr     ecx, 3
    mov     edx, 8
    mov     r8d, 8
    sub     r8d, ecx                    /* general registers used */
    shr     eax, 4
    sub     edx, eax                    /* vector registers used */
    mov     dword ptr [rbx], r8d
    mov     dword ptr [rbx + 4], edx
    mov     dword ptr [rbx + 8], 0
    mov     rax, qword ptr [rsi + 8]    /* __gr_top */
    add     rax, -0x40
    mov     qword ptr [rbx + 0x10], rax
    mov     rax, qword ptr [rsi + 0x10] /* __vr_top */
    add     rax, -0x80
    mov     qword ptr [rbx + 0x18], rax
    mov     rax, qword ptr [rsi]        /* __stack */
    mov     qword ptr [rbx + 0x20], rax
    jmp     convert_resume
bad_va_list:
    lea     rdi, [rip + str_chk_gr_al]
    lea     rsi, [rip + str_tag]
    lea     rdx, [rip + str_file]
    lea     rcx, [rip + str_chk_gr_msg]
    xor     eax, eax
    call    log_assert_plt
    ud2

heavy_result:                           /* HeavyOptimizeRegion */
    mov     rax, qword ptr [rbp - 0x70]
    cmp     rax, qword ptr [rbp - 0x78] /* any machine code? */
    jne     1f
    xor     r12d, r12d                  /* no: no host code, CodePool::Add is skipped */
    jmp     heavy_pack_result
1:  call    get_code_pool_plt
    jmp     heavy_after_call

gearup_result:                          /* HandleLiteCounterThresholdReached */
    mov     r9, qword ptr [rbp - 0x68]
    test    r9, r9
    je      gearup_try_lite             /* no host code: the lite translator */
    mov     rcx, qword ptr [rbp - 0x60]
    mov     r8d, dword ptr [rbp - 0x58]
    jmp     gearup_set_trans
    .org    0x351830, 0xcc
    end_patch

    patch   0x355fa4                    /* was: call GetDefaultCodePool@plt */
    jmp     heavy_result
    end_patch

    patch   0x35623f                    /* TranslateRegionAtFirstGear; was: the loads in firstgear_result */
    jmp     firstgear_result
    .org    0x35624b, 0x90
    end_patch

    patch   0x356407                    /* was: the loads in gearup_result / jmp gearup_set_trans */
    jmp     gearup_result
    .org    0x356415, 0x90
    end_patch

    patch   0x37096e                    /* GenCode, the first CheckMachineIR; was: jne its assert */
    jne     gencode_epilogue
    end_patch

    patch   0x370aa2                    /* the second one */
    jne     gencode_epilogue
    end_patch

    patch   0x370de0                    /* GenCode's assert block, which nothing reaches now */
firstgear_result:
    mov     r9, qword ptr [rbp - 0x40]
    test    r9, r9
    je      firstgear_interpret         /* no host code: the interpreter */
    mov     rcx, qword ptr [rbp - 0x38]
    mov     r8d, dword ptr [rbp - 0x30]
    jmp     firstgear_set_trans
    end_patch
