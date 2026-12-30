/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 16: translated code gets the free address space below 3 GB (#323).
   berberis in libndk_translation.so, x86_64-36_r07.

   ExecRegionAnonymousFactory::Create takes room for translated code in blocks of 4 MB, with
   kMmapBerberis32Bit because the translation cache keeps 32-bit addresses. On x86_64 that flag
   becomes MAP_32BIT, and the kernel then looks only between 1 and 2 GB. About 740 MB of it are free
   in an app, and the translator never gives a block back: code a game loads again or writes anew is
   translated into new room. Once the window is full, MmapImplOrDie aborts the app with "CHECK
   failed: 0xffffffffffffffff != 0xffffffffffffffff" at mmap_posix.cc:127.

   Now it tries every multiple of 4 MB below 3 GB before it gives up, from the top down: ART takes
   its low memory from the bottom up. The cache's entries are zero extended, so 4 GB would do for
   them, but translated code also jumps to the translator's entry points with a 32-bit displacement.
   Their stubs are in the first block, taken between 1 and 2 GB when the translator starts, and
   from any place below 3 GB they are at most 2 GB away. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  mmap, 0x45f640              /* mmap@plt */
    symbol  check_message, 0xaf4c0      /* "%s:%d: CHECK failed: ..." */
    symbol  check_failed, 0x4500ae      /* MmapImplOrDie: the rest of its CHECK */
    .set    arg_size, 0x18              /* MmapImplArgs, passed on the stack */
    .set    arg_prot, 0x20
    .set    arg_flags, 0x24
    .set    arg_fd, 0x28
    .set    arg_offset, 0x30
    .set    arg_berberis_flags, 0x38
    .set    kMmapBerberis32Bit, 1
    .set    MAP_FIXED_NOREPLACE, 0x100000
    .set    step, 0x400000
    .set    limit, 0xc0000000

    patch   0x133fa8                    /* after patch 15's code, before .text */
search:                                 /* rbp: MmapImplOrDie's frame, rsp = rbp */
    test    byte ptr [rbp + arg_berberis_flags], kMmapBerberis32Bit
    je      2f
    push    rbx
    push    rbx                         /* keeps the stack aligned */
    mov     eax, [rbp + arg_size]
    dec     eax
    and     eax, -step
    mov     ebx, limit - step
    sub     ebx, eax                    /* the highest multiple of 4 MB where it fits */
1:  mov     edi, ebx
    mov     esi, [rbp + arg_size]
    mov     edx, [rbp + arg_prot]
    mov     ecx, [rbp + arg_flags]
    or      ecx, MAP_FIXED_NOREPLACE
    mov     r8d, [rbp + arg_fd]
    mov     r9, [rbp + arg_offset]
    call    mmap
    cmp     rax, rbx
    je      3f
    sub     ebx, step
    jnz     1b
2:  lea     rdi, [rip + check_message]
    jmp     check_failed
3:  mov     rbx, [rbp - 8]
    leave
    ret
    end_patch

    patch   0x4500a7                    /* MmapImplOrDie: mmap failed; was: lea rdi, check_message */
    jmp     search
    nop
    nop
    end_patch
