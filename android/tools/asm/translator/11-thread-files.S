/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 11: the CPU's features and the memory map are ARM64's by every name (#288).
   berberis::PrctlForGuest and OpenatForGuest in libndk_translation.so, x86_64-36_r07.

   Patch 7 gives ARM64 code its own /proc/self/auxv. Two more ways to the same data still led to the
   host's, whose AT_HWCAP holds x86 CPUID bits: prctl(PR_GET_AUXV), which the kernel has since 6.4,
   and the files of a thread, /proc/thread-self/auxv and /proc/<pid>/task/<tid>/auxv. ReStrike's own
   loader asks prctl, hands AT_HWCAP to libc's ifunc resolvers, and memmove's reads MIDR_EL1, because
   bit 11 is HWCAP_CPUID on ARM64: SIGILL in the translator right after the sign-in.

   PR_GET_AUXV now reads /system/etc/auxv.arm64 straight into the guest's buffer, so a bad pointer is
   EFAULT as before, and returns the size of the whole vector, as the kernel does. Wrong arguments go
   to the kernel. Without the file the answer is EINVAL, the one of every kernel before 6.4.

   For the thread's files, patch 7's code comes here for each path that starts with "/proc/" and
   exists. When the last part is "auxv" or "maps", the file is opened with O_PATH and the kernel says
   which one it is: "/proc/<this process>/task/<any thread>/..." is this process's own file, the
   threads share both. auxv becomes the ARM64 one, maps starts OpenatForGuest over with
   /proc/self/maps, which the translator writes itself. Other processes' files stay the host's. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  syscall_plt, 0x45cf60       /* syscall@plt */
    symbol  strlen_plt, 0x45cfb0        /* strlen@plt */
    symbol  open_plt, 0x45f5b0          /* __open_2@plt */
    symbol  close_plt, 0x45ec90         /* close@plt */
    symbol  auxv_resume, 0x133084       /* patch 7 after the first instruction of "proc" */
    symbol  auxv_done, 0x1330b9         /* patch 7's "done": rsp back, open r12 */
    symbol  proc_auxv, 0x133104         /* patch 7's "/proc/self/auxv" */
    symbol  openat_again, 0x443083      /* OpenatForGuest: r12 path, r14d folder, r15d flags, ebx mode */
    symbol  prctl_resume, 0x4443a8      /* PrctlForGuest after push r14 */
    .set    nr_lseek, 8
    .set    nr_pread64, 17
    .set    nr_readlink, 89
    .set    pr_get_auxv, 0x41555856
    .set    o_cloexec, 0x80000
    .set    o_path, 0x200000
    .set    seek_end, 2
    .set    name, 0                     /* "/proc/self/fd/<n>", then the file's own name */
    .set    name_size, 0x40             /* "/proc/<pid>/task/<tid>/auxv" has at most 32 characters */
    .set    pid, 0x40                   /* where /proc/self leads: the pid as text */
    .set    pid_size, 0x10
    .set    frame, 0x50

    patch   0x13307d                    /* patch 7, was: lea rdi, [rip + proc_auxv] */
    jmp     own_thread
    nop
    nop
    end_patch

    patch   0x133540                    /* after patch 10's code, before .text */
prctl_entry:                            /* edi option, rsi buffer, rdx its size, rcx and r8 must be 0 */
    cmp     edi, pr_get_auxv
    jne     prctl_original
    mov     rax, rcx
    or      rax, r8
    jne     prctl_original
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15
    mov     r12, rsi
    mov     r13, rdx
    lea     rdi, [rip + guest_auxv]
    mov     esi, o_cloexec
    call    open_plt
    mov     ebx, eax
    test    eax, eax
    js      no_auxv
    mov     edi, nr_lseek
    mov     esi, ebx
    xor     edx, edx
    mov     ecx, seek_end
    xor     eax, eax                    /* syscall() takes a variable number of arguments */
    call    syscall_plt
    mov     r14, rax                    /* the size of the whole vector */
    mov     rcx, r13
    cmp     rcx, r14
    cmova   rcx, r14
    mov     edi, nr_pread64
    mov     esi, ebx
    mov     rdx, r12
    xor     r8d, r8d
    xor     eax, eax
    call    syscall_plt
    mov     r15, rax
    mov     edi, ebx
    call    close_plt                   /* leaves errno alone when it succeeds */
    mov     rax, r14
    test    r15, r15
    cmovs   rax, r15                    /* -1, errno EFAULT */
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret
no_auxv:
    mov     edi, pr_get_auxv
    mov     rsi, r12
    mov     rdx, r13
    mov     ecx, 1                      /* the kernel answers EINVAL */
    xor     r8d, r8d
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
prctl_original:
    push    rbp
    mov     rbp, rsp
    push    r15
    push    r14
    jmp     prctl_resume

own_thread:                             /* r12: the guest's path, it exists and starts with "/proc/" */
    mov     rdi, r12
    call    strlen_plt                  /* at least 6 */
    cmp     byte ptr [r12 + rax - 5], 0x2f
    jne     not_own
    mov     eax, dword ptr [r12 + rax - 4]
    cmp     eax, 0x76787561             /* "auxv" */
    je      whose
    cmp     eax, 0x7370616d             /* "maps" */
    jne     not_own
whose:
    push    rbx
    push    r13
    sub     rsp, frame
    mov     r13d, eax
    mov     rdi, r12
    mov     esi, o_path | o_cloexec
    call    open_plt
    test    eax, eax
    js      not_ours
    mov     ebx, eax
    lea     rdi, [rsp + name]
    lea     rsi, [rip + own_descriptors]
prefix:
    mov     dl, byte ptr [rsi]
    test    dl, dl
    je      number
    mov     byte ptr [rdi], dl
    inc     rsi
    inc     rdi
    jmp     prefix
number:                                 /* the descriptor in decimal: digits on the stack, then out */
    mov     ecx, 10
    xor     r8d, r8d
digit:
    xor     edx, edx
    div     ecx
    add     dl, 0x30
    mov     byte ptr [rsp + pid + r8], dl
    inc     r8d
    test    eax, eax
    jne     digit
digit_out:
    dec     r8d
    mov     al, byte ptr [rsp + pid + r8]
    mov     byte ptr [rdi], al
    inc     rdi
    test    r8d, r8d
    jne     digit_out
    mov     byte ptr [rdi], 0
    lea     rsi, [rsp + name]
    mov     rdx, rsi
    mov     ecx, name_size - 1
    call    read_link
    mov     byte ptr [rsp + name + rax], 0
    mov     edi, ebx
    mov     ebx, eax
    call    close_plt
    test    ebx, ebx
    je      not_ours
    lea     rsi, [rip + proc_self]
    lea     rdx, [rsp + pid]
    mov     ecx, pid_size - 1
    call    read_link
    test    eax, eax
    je      not_ours
    mov     byte ptr [rsp + pid + rax], 0
    lea     rdi, [rsp + name]
    lea     rsi, [rip + proc]           /* "/proc/" */
    call    skip
    jne     not_ours
    lea     rsi, [rsp + pid]
    call    skip
    jne     not_ours
    lea     rsi, [rip + task]           /* "/task/" */
    call    skip
    jne     not_ours
    mov     eax, r13d
    add     rsp, frame
    pop     r13
    pop     rbx
    cmp     eax, 0x7370616d
    je      own_maps
    lea     r12, [rip + guest_auxv]
    jmp     auxv_done
own_maps:
    lea     r12, [rip + proc_maps]
    add     rsp, 0x130                  /* patch 7's two struct stat */
    jmp     openat_again
not_ours:
    add     rsp, frame
    pop     r13
    pop     rbx
not_own:
    lea     rdi, [rip + proc_auxv]
    jmp     auxv_resume
read_link:                              /* rax: the length of readlink(rsi, rdx, ecx), 0 when it fails */
    sub     rsp, 8
    mov     edi, nr_readlink
    xor     eax, eax
    call    syscall_plt
    xor     ecx, ecx
    test    rax, rax
    cmovs   rax, rcx
    add     rsp, 8
    ret
skip:                                   /* ZF: the text at rdi starts with the one at rsi, rdi goes past it */
    mov     al, byte ptr [rsi]
    test    al, al
    je      skipped
    cmp     al, byte ptr [rdi]
    jne     skipped
    inc     rsi
    inc     rdi
    jmp     skip
skipped:
    ret
guest_auxv:
    .asciz  "/system/etc/auxv.arm64"
own_descriptors:
    .asciz  "/proc/self/fd/"
proc_self:
    .asciz  "/proc/self"
proc_maps:
    .asciz  "/proc/self/maps"
proc:
    .asciz  "/proc/"
task:
    .asciz  "/task/"
    end_patch

    patch   0x4443a0                    /* was: push rbp / mov rbp, rsp / push r15 / push r14 */
    jmp     prctl_entry
    nop
    nop
    nop
    end_patch
