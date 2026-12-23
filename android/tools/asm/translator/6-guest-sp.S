/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 6: a guest call that returns with another stack pointer goes on with the one it was called
   with (#99). berberis::ExecuteGuestCall in libndk_translation.so, x86_64-36_r07.

   rax is the thread's outermost guest call record ([0] the next one, [8] its sp) or 0, r8 the
   guest's sp now, rcx its sp before the call and rbx the ThreadState. The original loop used rbx as
   its cursor and aborted when no record matched. The call to __stack_chk_fail after this block
   stays where it is. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  return_to_caller, 0x355520  /* the stack check and the return */
    symbol  longjmp_to_call, 0x35559d   /* siglongjmp to the call in rbx */

    patch   0x35555b
    mov     rdx, rax
next_call:
    test    rdx, rdx
    je      not_found
    cmp     qword ptr [rdx + 8], r8
    je      found
    mov     rdx, qword ptr [rdx]
    jmp     next_call
found:
    mov     rbx, rdx
    jmp     longjmp_to_call             /* the guest left this call with longjmp, as before */
not_found:
    mov     qword ptr [rbx + 0x108], rcx /* the sp from before the call */
    jmp     return_to_caller
    .org    0x355598, 0xcc
    end_patch
