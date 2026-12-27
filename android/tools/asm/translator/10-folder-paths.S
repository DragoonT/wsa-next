/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 10: the guest's files are the same ones through their folder and in stat() (#288).
   berberis::OpenatForGuest, ReadLinkAtForGuest and the guest's newfstatat in
   libndk_translation.so, x86_64-36_r07.

   The translator gives ARM64 code its own /proc/self/maps, /proc/cpuinfo and /proc/self/exe, and
   patches 1 and 7 its own linker and /proc/self/auxv. All of them look the guest's path up with
   stat(path), without the folder descriptor openat() and readlinkat() take: a file named relative
   to an open folder is not found there, and the guest gets the host's file. ReStrike (#288) takes
   "/apex/com.android.runtime/bin/linker64" from its maps, opens the folder and then "linker64" in
   it, and got the x86_64 linker: not the file that is in its memory, so it does not start.

   Both functions start with the same 8 bytes (push rbp / mov rbp, rsp / push r15 / push r14) and
   take (folder, path, ...). They come here first. When the path is relative to a folder descriptor
   and names a file in /proc or the host's linker, the function runs with
   "/proc/self/fd/<folder>/<path>" instead, the same file by a name of its own. Everything else goes
   on as it was: absolute paths, AT_FDCWD, files that are not there, other files.

   newfstatat() looks at the guest's path first and keeps invalid guest pointers harmless (EFAULT);
   after it succeeded the path is read one byte at a time, never past its end. A path longer than
   the buffer is left alone, the names that matter are short.

   stat() gave the guest the host linker's inode and size, also by the full path, while its maps and
   open() have the ARM64 one. The guest's newfstatat (0x442830) now looks again after it succeeded:
   when the path ends with "linker64" and the file is the host's linker, the guest gets the ARM64
   linker's stat. No other path costs a system call more. lstat() of the symlink stays a symlink. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  syscall_plt, 0x45cf60       /* syscall@plt */
    symbol  stat_plt, 0x45f580          /* stat@plt */
    symbol  strlen_plt, 0x45cfb0        /* strlen@plt */
    symbol  newfstatat_resume, 0x4428d6 /* the guest's newfstatat before ConvertHostStatToGuestArch */
    symbol  openat_resume, 0x443058     /* OpenatForGuest after push r14 */
    symbol  readlinkat_resume, 0x4445e8 /* ReadLinkAtForGuest after push r14 */
    .set    nr_newfstatat, 262
    .set    at_symlink_nofollow, 0x100
    .set    at_fdcwd, -100
    .set    file, 0                     /* struct stat (0x90) of the guest's file */
    .set    other, 0x90                 /* struct stat of /proc, then of the host's linker */
    .set    name, 0x120                 /* the path with the folder in it */
    .set    name_size, 0x200
    .set    frame, name + name_size     /* rsp is 16-byte aligned after the seven pushes */

    patch   0x1332c0                    /* after patch 8's code, before .text */
openat_entry:
    lea     rax, [rip + openat_original]
    jmp     through_folder
readlinkat_entry:
    lea     rax, [rip + readlinkat_original]
through_folder:                         /* rdi, rsi, rdx, rcx: the function's arguments */
    test    edi, edi
    js      as_it_was                   /* AT_FDCWD, or not a descriptor */
    push    rbp
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15
    push    rax
    sub     rsp, frame
    mov     ebx, edi
    mov     r12, rsi
    mov     r13, rdx
    mov     r14, rcx
    mov     r15, rax
    mov     r8d, at_symlink_nofollow    /* /proc/self/exe itself, not the file it leads to */
    call    stat_guest
    jne     plain
    cmp     byte ptr [r12], 0x2f        /* '/': the folder does not matter */
    je      plain
    lea     rdi, [rip + proc]
    call    stat_other
    jne     linker
    mov     rax, qword ptr [rsp + file] /* st_dev: anything in /proc */
    cmp     rax, qword ptr [rsp + other]
    je      with_folder
linker:
    xor     r8d, r8d
    call    stat_guest
    jne     plain
    lea     rdi, [rip + host_linker]
    call    stat_other
    jne     plain
    mov     rax, qword ptr [rsp + file]
    cmp     rax, qword ptr [rsp + other]
    jne     plain
    mov     rax, qword ptr [rsp + file + 8] /* st_ino */
    cmp     rax, qword ptr [rsp + other + 8]
    jne     plain
with_folder:
    lea     rdi, [rsp + name]
    lea     rsi, [rip + own_descriptors]
prefix:
    mov     al, byte ptr [rsi]
    test    al, al
    je      number
    mov     byte ptr [rdi], al
    inc     rsi
    inc     rdi
    jmp     prefix
number:                                 /* the descriptor in decimal: digits on the stack, then out */
    mov     eax, ebx
    mov     ecx, 10
    xor     r8d, r8d
digit:
    xor     edx, edx
    div     ecx
    add     dl, 0x30
    mov     byte ptr [rsp + other + r8], dl
    inc     r8d
    test    eax, eax
    jne     digit
digit_out:
    dec     r8d
    mov     al, byte ptr [rsp + other + r8]
    mov     byte ptr [rdi], al
    inc     rdi
    test    r8d, r8d
    jne     digit_out
    mov     byte ptr [rdi], 0x2f
    inc     rdi
    lea     rcx, [rsp + name + name_size]
    mov     rsi, r12
copy:
    cmp     rdi, rcx
    je      plain                       /* too long */
    mov     al, byte ptr [rsi]
    mov     byte ptr [rdi], al
    inc     rsi
    inc     rdi
    test    al, al
    jne     copy
    lea     rsi, [rsp + name]
    jmp     run
plain:
    mov     rsi, r12
run:
    mov     edi, ebx
    mov     rdx, r13
    mov     rcx, r14
    call    r15
    add     rsp, frame + 8
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    pop     rbp
    ret
as_it_was:
    jmp     rax
stat_guest:                             /* ZF: newfstatat(folder, path, &file, r8d) succeeded */
    lea     rcx, [rsp + 8 + file]
    sub     rsp, 8
    mov     edi, nr_newfstatat
    mov     esi, ebx
    mov     rdx, r12
    xor     eax, eax                    /* syscall() takes a variable number of arguments */
    call    syscall_plt
    add     rsp, 8
    test    eax, eax
    ret
stat_other:                             /* ZF: stat(rdi, &other) succeeded */
    lea     rsi, [rsp + 8 + other]
    sub     rsp, 8
    call    stat_plt
    add     rsp, 8
    test    eax, eax
    ret
openat_original:
    push    rbp
    mov     rbp, rsp
    push    r15
    push    r14
    jmp     openat_resume
readlinkat_original:
    push    rbp
    mov     rbp, rsp
    push    r15
    push    r14
    jmp     readlinkat_resume
linker_stat:                            /* r15: the path, [rbp - 0xc0]: its struct stat, rsp aligned */
    test    r15, r15                    /* a null path with AT_EMPTY_PATH is a valid call */
    je      stat_as_it_was
    mov     rdi, r15
    call    strlen_plt
    cmp     rax, 8
    jb      stat_as_it_was
    movabs  rcx, 0x343672656b6e696c     /* "linker64" */
    cmp     rcx, qword ptr [r15 + rax - 8]
    jne     stat_as_it_was
    sub     rsp, 0x90
    lea     rdi, [rip + host_linker]
    mov     rsi, rsp
    call    stat_plt
    test    eax, eax
    jne     not_the_linker
    mov     rax, qword ptr [rsp]        /* st_dev */
    cmp     rax, qword ptr [rbp - 0xc0]
    jne     not_the_linker
    mov     rax, qword ptr [rsp + 8]    /* st_ino */
    cmp     rax, qword ptr [rbp - 0xb8]
    jne     not_the_linker
    mov     edi, nr_newfstatat
    mov     esi, at_fdcwd
    lea     rdx, [rip + guest_linker]
    lea     rcx, [rbp - 0xc0]
    xor     r8d, r8d
    xor     eax, eax
    call    syscall_plt                 /* writes the struct only when it succeeds */
not_the_linker:
    add     rsp, 0x90
stat_as_it_was:
    lea     rdi, [rbp - 0xc0]
    jmp     newfstatat_resume
proc:
    .asciz  "/proc"
host_linker:
    .asciz  "/system/bin/linker64"
guest_linker:
    .asciz  "/system/bin/arm64/linker64"
own_descriptors:
    .asciz  "/proc/self/fd/"
    end_patch

    patch   0x4428cf                    /* was: lea rdi, [rbp - 0xc0] */
    jmp     linker_stat
    nop
    nop
    end_patch

    patch   0x443050                    /* was: push rbp / mov rbp, rsp / push r15 / push r14 */
    jmp     openat_entry
    nop
    nop
    nop
    end_patch

    patch   0x4445e0                    /* was: push rbp / mov rbp, rsp / push r15 / push r14 */
    jmp     readlinkat_entry
    nop
    nop
    nop
    end_patch
