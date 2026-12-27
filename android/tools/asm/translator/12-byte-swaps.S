/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 12: SWPB, SWPH, CASB and CASH give a clean 32-bit result.
   berberis::LiteTranslator::SwapImpl and CompareAndSwapImpl, and the heavy optimizer's Xchg and
   LockCmpXchg instructions, in libndk_translation.so, x86_64-36_r07.

   ARM64 clears bits 8 to 31 (16 to 31) of the register that gets the old byte (halfword). The code
   the translator generates is one xchg or lock cmpxchg on that size, which leaves the bits above it
   as they were: the ones of the new value for a swap, of the expected value for a compare and swap.
   A lock that swaps in a byte and tests the whole register, or a loop that compares the result with
   the zero-extended value it expected, can then wait forever. The interpreter does it right.

   Each of the eight places that generate one of these now goes through a function here, which
   generates the same instruction and a movzx of the result after it. movzx keeps the flags. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  movzxb, 0x164b00            /* Assembler::Movzxbl(rdi, esi register, edx register) */
    symbol  movzxw, 0x169db0            /* Assembler::Movzxwl */
    symbol  cmpxchgb, 0x165a50          /* Assembler::LockCmpXchgb(rdi, esi register, rdx:ecx memory) */
    symbol  cmpxchgw, 0x16a960
    symbol  xchgb, 0x340ae0             /* Assembler::Xchgb(rdi, esi register, rdx:ecx memory) */
    symbol  xchgw, 0x340c20
    .set    rax_number, 0               /* the assembler's number of rax, where cmpxchg leaves the old value */

    .macro  swap name, exchange, extend
\name:
    push    rdi
    push    rsi
    sub     rsp, 8
    call    \exchange
    add     rsp, 8
    pop     rsi
    pop     rdi
    mov     edx, esi
    jmp     \extend
    .endm

    .macro  compare_and_swap name, exchange, extend
\name:
    push    rdi
    call    \exchange
    pop     rdi
    mov     esi, rax_number
    mov     edx, rax_number
    jmp     \extend
    .endm

    patch   0x1337d0                    /* after patch 11's code, before .text */
    swap    swap_byte, xchgb, movzxb
    swap    swap_half, xchgw, movzxw
    compare_and_swap cas_byte, cmpxchgb, movzxb
    compare_and_swap cas_half, cmpxchgw, movzxw
    end_patch

    patch   0x335a20                    /* LiteTranslator::CompareAndSwapImpl */
    call    cas_byte
    end_patch

    patch   0x335a56
    call    cas_half
    end_patch

    patch   0x336904                    /* LiteTranslator::SwapImpl */
    call    swap_byte
    end_patch

    patch   0x336938
    call    swap_half
    end_patch

    patch   0x3c77c3                    /* x86_64::LockCmpXchgbRegMemBaseDispReg::Emit */
    jmp     cas_byte
    end_patch

    patch   0x3c7d83                    /* x86_64::LockCmpXchgwRegMemBaseDispReg::Emit */
    jmp     cas_half
    end_patch

    patch   0x3d490f                    /* x86_64::XchgbRegMemBaseDisp::Emit */
    jmp     swap_byte
    end_patch

    patch   0x3d4eaf                    /* x86_64::XchgwRegMemBaseDisp::Emit */
    jmp     swap_half
    end_patch
