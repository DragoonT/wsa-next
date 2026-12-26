/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's x64 WsaClient.exe (WSA 2407). ../patch-wsaclient.py says what they
   fix, under the same numbers.

   1. InstanceManagerRun::StartNewSession starts WSACrashUploader.exe suspended, moves it to efficiency
   mode and below normal priority, and lets it run. Each of the four calls threw on failure. */
    .include "patch.inc"
    .intel_syntax noprefix

    patch   0x27ad0                     /* CreateProcessW, was: je to the throw at line 0x977 */
    .nops   6
    end_patch

    patch   0x27b12                     /* SetProcessInformation, was: je to line 0x979 */
    .nops   6
    end_patch

    patch   0x27b31                     /* SetPriorityClass, was: je to line 0x97a */
    .nops   6
    end_patch

    patch   0x27b4b                     /* ResumeThread, was: je to line 0x97b */
    .nops   6
    end_patch

/* 2. Touchpad scrolling. WsaClient plays the wheel to Android as a finger that moves. The field at
      [rdi + 0xf4] (what is left to scroll) holds wheel units now, 120 to a notch, not pixels.

   GestureInjector::InjectPan(), instead of two searches for this pan among the running gestures
   and the sum in pixels. rdi: the injector, ebx: 0 a vertical pan, 1 a horizontal one, ebp: the
   wheel's movement. [rdi + 0xb8]: the std::set of running gestures, pans come first in it. */
    symbol  cancel_gestures, 0x1771d0
    symbol  start_pan, 0x1742c6
    symbol  pan_done, 0x1743e6
    .set    least_units, 30             /* a quarter of a notch: less waits for more */

    patch   0x174210
    mov     qword ptr [rsp + 0x78], rsi /* pan_done restores it */
    mov     rcx, qword ptr [rdi + 0xb8]
    mov     rax, qword ptr [rcx]        /* the first gesture */
    cmp     byte ptr [rax + 0x19], 0    /* none? */
    jne     not_running
    mov     eax, dword ptr [rax + 0x1c]
    xor     eax, ebx
    je      running
    cmp     eax, 1                      /* the other pan: fingers do not move quite straight */
    je      pan_done
not_running:
    add     ebp, dword ptr [rdi + 0xf4]
    mov     dword ptr [rdi + 0xf4], ebp
    lea     eax, [rbp + least_units - 1]
    cmp     eax, 2 * (least_units - 1)
    jbe     pan_done
    mov     rcx, rdi
    call    cancel_gestures             /* this clears the units too */
    mov     dword ptr [rdi + 0xf4], ebp
    jmp     start_pan
running:                                /* its end looks at what is left */
    add     dword ptr [rdi + 0xf4], ebp
    jmp     pan_done
    .org    0x1742c6, 0xcc
    end_patch

/* 2. GestureInjector::InjectPanResidualOffset(): how far the finger goes. The original took at
      least 100 points whatever there was to scroll, and downwards for 0. Now 100 points for a
      notch and in proportion below it, as before above it: 64 points a notch, at least 100. In
      1/30 of a point: max(16 * units, min(25 * units, 3000)). The room comes from a check of the
      gesture's type, which both callers get right. rsi: the injector, edx: the gesture. */
    symbol  get_dpi_for_window, 0x4d0368

    patch   0x174445                    /* edx: 0 */
    mov     ebx, dword ptr [rsi + 0xf4]
    mov     dword ptr [rsi + 0xf4], edx
    mov     rax, qword ptr [rsi]
    mov     rcx, qword ptr [rax + 0x20]
    call    qword ptr [rip + get_dpi_for_window]
    mov     edx, ebx
    neg     edx
    cmovs   edx, ebx                    /* the units without their sign */
    imul    ecx, edx, 25
    mov     r8d, 3000
    cmp     ecx, r8d
    cmova   ecx, r8d
    shl     edx, 4
    cmp     ecx, edx
    cmovb   ecx, edx
    imul    eax, ecx                    /* to pixels: dpi / 96 / 30 */
    xor     edx, edx
    mov     ecx, 96 * 30
    div     ecx
    test    ebx, ebx
    jns     downwards_or_right
    neg     eax
downwards_or_right:
    mov     ebx, eax
    .org    0x1744a1, 0x90
    end_patch

/* 2. The end of a pan starts the next one only when enough is left (was: anything), and keeps the
      rest for the next movement of the wheel. rdi: the injector, eax: the units left. */
    symbol  pan_over, 0x17ac5f
    symbol  leave, 0x17ac54

    patch   0x17abd6
    lea     ecx, [rax + least_units - 1]
    cmp     ecx, 2 * (least_units - 1)
    .nops   2                           /* so that a short jump reaches */
    jbe     pan_over
    .org    0x17abe1, 0x90
    end_patch

    patch   0x17ac48                    /* was: je to the end of the code below, also a way out */
    je      leave
    end_patch

    patch   0x17ac5f
    mov     ebx, eax
    mov     rcx, rdi
    call    cancel_gestures
    mov     dword ptr [rdi + 0xf4], ebx
    jmp     leave
    .org    0x17ac72, 0xcc
    end_patch
