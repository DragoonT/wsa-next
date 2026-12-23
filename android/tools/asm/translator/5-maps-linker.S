/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 5: the guest's /proc/self/maps shows one linker, as on a phone (#94).
   The emulation in berberis::OpenatForGuest, libndk_translation.so, x86_64-36_r07.

   Takes the place of std::string::append(guest_maps, text, len) at the two places that add a maps
   line or the rest of one after its address range, so it takes only those arguments and uses only
   scratch registers.

   The guest sees one linker, as on a phone (#94): AT_BASE and dl_iterate_phdr already show the
   ARM64 linker, and the linker cave gives guest opens of the host linker's file the ARM64 file.
   Code that takes the linker's base from /proc/self/maps finds /apex/com.android.runtime/bin/
   linker64 there, which was the host (x86_64) linker; the MSA OAID SDK read x86_64 code as its
   solist and crashed. Now the ARM64 linker's lines carry that name and the host linker's lines a
   name without "linker64".

   The records are [length][text], in this order: the ARM64 linker's name (26), the /apex name
   (38), the host linker's new name (18). Text that ends with a record's
   text gets the next record's text in its place; the last record (length 18) ends the search. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  append, 0x136760            /* std::string::append(const char*, size_t) */

    .macro  record text
    .byte   1f - 0f
0:  .ascii  "\text"
1:
    .endm

    patch   0x131720                    /* zero padding; the read-only segment grows over it */
records:
    record  "/system/bin/arm64/linker64"
    record  "/apex/com.android.runtime/bin/linker64"
    record  "[anon:host linker]"
    end_patch

    patch   0x4438a6                    /* was: call append, the rest of a line after its range */
    call    add_text
    end_patch

    patch   0x443b17                    /* was: call append, a whole line */
    call    add_text
    end_patch

    patch   0x45ff9b                    /* right after patch 1's code; the segment grows over it */
add_text:
    lea     r8, [rip + records]
    mov     r10, rdi                    /* guest_maps */
    mov     r11, rsi                    /* the text */
next_record:
    movzx   ecx, byte ptr [r8]
    cmp     rdx, rcx
    jb      skip
    lea     rdi, [r8 + 1]
    lea     rsi, [r11 + rdx]
    sub     rsi, rcx
    repe cmpsb                          /* the end of the text against the record's text */
    je      rename                      /* rdi: the next record */
skip:
    movzx   ecx, byte ptr [r8]
    lea     r8, [r8 + rcx + 1]
    cmp     byte ptr [r8], 18           /* the host's name is only a replacement */
    jne     next_record
    mov     rdi, r10
    mov     rsi, r11
    jmp     append                      /* any other text: as it was */
rename:
    movzx   ecx, byte ptr [r8]
    sub     rdx, rcx                    /* the text without the old name */
    push    r10
    push    rdi                         /* the replacement record */
    push    rdi                         /* 16-byte stack alignment for the call */
    mov     rdi, r10
    mov     rsi, r11
    call    append
    pop     rax
    pop     rsi
    pop     rdi
    movzx   edx, byte ptr [rsi]
    inc     rsi
    jmp     append                      /* then the new name */
    end_patch
