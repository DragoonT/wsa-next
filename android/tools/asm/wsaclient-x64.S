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

/* 3. The time zone of British Columbia (#301). Windows has "British Columbia Standard Time", its ICU
      has no name for it, and Android got Etc/Unknown. The code below runs only for Etc/Unknown,
      after the branch at 0x4c1ad. It takes the place of a trace event that ICU knows no zone.

      The key names of Windows' time zones start with "Brit" only for this one. The string at
      [rbp - 0x30] holds Etc/Unknown and goes to Android next. */
    symbol  get_dynamic_time_zone, 0x316200
    symbol  make_string, 0x1eab0        /* rcx: the std::string, rdx: the text, r8: its length */
    symbol  send_zone, 0x4c1ce

    patch   0x4c1b3
    lea     rcx, [rbp + 0x20]           /* DYNAMIC_TIME_ZONE_INFORMATION, free on this path */
    call    qword ptr [rip + get_dynamic_time_zone]
    jmp     is_it_bc
assign_zone:                            /* calls stay in here, where the unwind data is right */
    call    make_string                 /* Etc/Unknown was short, so nothing to free */
    .org    0x4c1ce, 0x90
    end_patch

/* 4. The window procedure of WSA's windows, right after IsWindow(): was je to the throw at line 503.
      Now to its own way out for a message it does not handle, DefWindowProcW with the same four
      arguments, which are in their registers from here on (r13, r12d, rdi, rsi). */
    symbol  default_message, 0xf992a

    patch   0xf80ca
    je      default_message
    end_patch

/* 2. Touchpad scrolling. WsaClient plays the wheel to Android as a finger that moves. The field at
      [rdi + 0xf4] (what is left to scroll) holds wheel units now, 120 to a notch, not pixels.
      The free byte behind the bool at 0x100 says whether they come from a touchpad: a wheel moves
      by whole notches. The finger of a touchpad goes on for as long as units come (follow, at the
      end of the file), the finger of a wheel moves as Microsoft wrote it.

   GestureInjector::InjectPan(), instead of two searches for this pan among the running gestures
   and the sum in pixels. rdi: the injector, ebx: 0 a vertical pan, 1 a horizontal one, ebp: the
   wheel's movement. [rdi + 0xb8]: the std::set of running gestures, pans come first in it. */
    symbol  cancel_gestures, 0x1771d0
    symbol  start_pan, 0x1742c6
    symbol  pan_done, 0x1743e6
    .set    least_units, 30             /* a quarter of a notch: less waits for more */
    .set    notch, 120
    .set    touchpad, 0x101             /* in the injector */

    patch   0x174210
    mov     eax, ebp
    cdq
    mov     ecx, notch
    idiv    ecx
    test    edx, edx
    setne   byte ptr [rdi + touchpad]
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
is_it_bc:                               /* 3. The rest of the time zone code, from 0x4c1b3 */
    movabs  rcx, 0x0074006900720042     /* "Brit" in UTF-16 */
    cmp     rcx, qword ptr [rbp + 0x20 + 0xac] /* TimeZoneKeyName */
    jne     send_zone
    lea     rcx, [rbp - 0x30]
    lea     rdx, [rip + vancouver]
    mov     r8d, 17                     /* its length */
    jmp     assign_zone
vancouver:
    .ascii  "America/Vancouver"
    .org    0x1742c6, 0xcc
    end_patch

/* 2. GestureInjector::InjectPanResidualOffset(): how far the finger goes. The original took at
      least 100 points whatever there was to scroll, and downwards for 0. Now 100 points for a
      notch and in proportion below it, as before above it: 64 points a notch, at least 100. In
      1/30 of a point: max(16 * units, min(25 * units, 3000)). A touchpad's finger sets out for a
      notch at most, and its first step adds the rest. The room comes from a check of the
      gesture's type, which both callers get right. rsi: the injector, ebp: the gesture. */
    symbol  get_dpi_for_window, 0x4d0368
    symbol  now, 0x3fe40                /* std::chrono::steady_clock, nanoseconds */
    symbol  finger_down, 0x177dd0
    symbol  operator_new, 0x2294a0

    /* The state of a pan, which its timer's steps get in rbx. Microsoft's part: */
    .set    pan_start, 0x00             /* when it began */
    .set    pan_injector, 0x08
    .set    pan_end, 0x10               /* POINT: where the finger goes up */
    .set    pan_gesture, 0x18
    /* Added, floats, in pixels along the way of the pan: */
    .set    pan_scale, 0x1c             /* pixels for a unit of a touchpad */
    .set    pan_from, 0x28
    .set    pan_to, 0x2c
    .set    pan_low, 0x30               /* the window's edges */
    .set    pan_high, 0x34

    patch   0x174445
    mov     ebx, dword ptr [rsi + 0xf4]
    cmp     byte ptr [rsi + touchpad], 0
    je      all_units
    mov     ecx, notch
    cmp     ebx, ecx
    cmovg   ebx, ecx
    neg     ecx
    cmp     ebx, ecx
    cmovl   ebx, ecx
all_units:
    sub     dword ptr [rsi + 0xf4], ebx
    mov     rax, qword ptr [rsi]
    mov     rcx, qword ptr [rax + 0x20]
    call    qword ptr [rip + get_dpi_for_window]
    cvtsi2ss xmm0, eax
    divss   xmm0, dword ptr [rip + units_per_dpi]
    movss   dword ptr [rsp + 0x38 + pan_scale], xmm0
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
    mov     ebx, eax
    jns     downwards_or_right
    neg     ebx
downwards_or_right:
    mov     rdi, qword ptr [rsi + 0xf8] /* the start, a POINT */
    mov     qword ptr [rsp + 0x38 + pan_end], rdi
    .org    0x1744cb, 0x90
    end_patch

/*    xmm1: the window, ebx: the way to go, rdi: the start. Was: the end of the pan moved into the
      window, the time, the finger down, and the state for the timer. */
    patch   0x174527
    test    ebp, ebp
    jne     sideways
    shr     rdi, 32
    psrldq  xmm1, 4
sideways:
    cvtdq2ps xmm1, xmm1
    movhlps xmm2, xmm1
    subss   xmm2, dword ptr [rip + one]
    cvtsi2ss xmm3, edi
    add     edi, ebx
    cvtsi2ss xmm4, edi
    maxss   xmm4, xmm1
    minss   xmm4, xmm2
    cvttss2si eax, xmm4
    mov     ecx, ebp
    neg     rcx
    mov     dword ptr [rsp + 0x38 + pan_end + 4 + 4 * rcx], eax
    unpcklps xmm3, xmm4                 /* pan_from, pan_to */
    movlps  qword ptr [rsp + 0x58], xmm3
    unpcklps xmm1, xmm2                 /* pan_low, pan_high */
    movlps  qword ptr [rsp + 0x68], xmm1
    lea     rcx, [rsp + 0x38 + pan_start]
    call    now
    mov     r8, qword ptr [rsi + 0xf8]
    mov     edx, dword ptr [rsi + 0xec]
    mov     rcx, rsi
    call    finger_down
    mov     qword ptr [rsp + 0x38 + pan_injector], rsi
    mov     dword ptr [rsp + 0x38 + pan_gesture], ebp
    mov     ecx, 0x40                   /* was: 0x30 */
    call    operator_new
    movups  xmm0, xmmword ptr [rsp + 0x38]
    movups  xmmword ptr [rax + 8], xmm0
    movups  xmm1, xmmword ptr [rsp + 0x48]
    movups  xmmword ptr [rax + 0x18], xmm1
    mov     rcx, qword ptr [rsp + 0x58]
    mov     qword ptr [rax + 8 + pan_from], rcx
    mov     rcx, qword ptr [rsp + 0x68]
    mov     qword ptr [rax + 8 + pan_low], rcx
    .org    0x1745c9, 0x90
    end_patch

/* 2. A step of a pan, every 10 ms. rbx: its state, rax: the time since it began. The finger goes
      from pan_from to pan_to in 150 ms, as before. Was: the same for x and y. */
    symbol  finger_move, 0x177e90
    .set    ms, 1000000
    .set    pan_time, 150 * ms

    patch   0x17ab14
    mov     rcx, qword ptr [rbx + pan_injector]
    cmp     byte ptr [rcx + touchpad], 0
    je      step
    call    follow
    test    rax, rax
    js      leave                       /* the finger rests */
step:
    cmp     rax, pan_time
    jge     finger_up
    xorps   xmm4, xmm4
    cvtsi2ss xmm4, rax
    divss   xmm4, dword ptr [rip + image + 0x3bb050]
    mulss   xmm4, dword ptr [rip + image + 0x3bb04c]
    divss   xmm4, dword ptr [rip + image + 0x3bb048]
    movss   xmm1, dword ptr [rbx + pan_from]
    movss   xmm3, dword ptr [rbx + pan_to]
    subss   xmm3, xmm1
    mulss   xmm3, xmm4
    addss   xmm3, xmm1
    cvttss2si eax, xmm3
    mov     r8, qword ptr [rbx + pan_end]
    mov     qword ptr [rsp + 0x60], r8
    mov     edx, dword ptr [rbx + pan_gesture]
    neg     rdx
    mov     dword ptr [rsp + 0x64 + 4 * rdx], eax
    mov     r8, qword ptr [rsp + 0x60]
    mov     edx, dword ptr [rcx + 0xec]
    mov     rbx, qword ptr [rsp + 0x50]
    add     rsp, 0x40
    pop     rdi
    jmp     finger_move
units_per_dpi:
    .float  115.2                       /* 96 * 30 / 25 */
one:
    .float  1.0
whole_time:
    .float  150000000.0                 /* pan_time */
whole_way:
    .float  5.0                         /* pan_time / catch_up */
    .org    0x17abb9, 0xcc
finger_up:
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

/* 2. The finger of a touchpad, in the unused end of .text. Units that came since the last step
      move pan_to on, 100 points for a notch, and the finger is there 30 ms later, unless more
      come. Then it rests for 60 ms before it goes up: Android takes a finger that did not move
      for 40 ms as stopped, so a list stays where the fingers left it, and Windows sends the
      momentum of a touchpad as units anyway. At the edge of the window it goes up at once, and
      the units that did not fit are for the next pan, three notches at most: a list must not go on
      for long without the fingers.
      rbx: the pan, rcx: the injector, rax: the time since the pan began. Returns the time that
      gives the finger's place in rax, or less than 0 for a finger that rests. Keeps rcx. */
    .set    catch_up, 30 * ms
    .set    rest, 60 * ms
    .set    most_waiting, 3 * notch

    patch   0x315514
follow:
    movss   xmm5, dword ptr [rbx + pan_to]
    mov     edx, dword ptr [rcx + 0xf4]
    cvtsi2ss xmm0, edx
    mulss   xmm0, dword ptr [rbx + pan_scale]
    addss   xmm0, xmm5
    movaps  xmm1, xmm0
    maxss   xmm1, dword ptr [rbx + pan_low]
    minss   xmm1, dword ptr [rbx + pan_high]
    subss   xmm0, xmm1
    divss   xmm0, dword ptr [rbx + pan_scale]
    cvtss2si edx, xmm0                  /* beyond the edge of the window */
    mov     r8d, most_waiting
    cmp     edx, r8d
    cmovg   edx, r8d
    neg     r8d
    cmp     edx, r8d
    cmovl   edx, r8d
    mov     dword ptr [rcx + 0xf4], edx
    ucomiss xmm1, xmm5
    je      nothing_new
    cvtsi2ss xmm2, rax                  /* where the finger is */
    divss   xmm2, dword ptr [rip + whole_time]
    minss   xmm2, dword ptr [rip + one]
    movss   xmm3, dword ptr [rbx + pan_from]
    subss   xmm5, xmm3
    mulss   xmm5, xmm2
    addss   xmm5, xmm3
    movaps  xmm0, xmm1                  /* 30 ms of 150 are left for the way from there */
    subss   xmm0, xmm5
    mulss   xmm0, dword ptr [rip + whole_way]
    movss   dword ptr [rbx + pan_to], xmm1
    cvttss2si edx, xmm1
    mov     r8d, dword ptr [rbx + pan_gesture]
    neg     r8
    mov     dword ptr [rbx + pan_end + 4 + 4 * r8], edx
    subss   xmm1, xmm0
    movss   dword ptr [rbx + pan_from], xmm1
    sub     rax, pan_time - catch_up
    add     qword ptr [rbx + pan_start], rax
    mov     eax, pan_time - catch_up
    ret
nothing_new:
    cmp     rax, pan_time
    jl      as_it_is
    lea     edx, [rdx + least_units - 1]
    cmp     edx, 2 * (least_units - 1)
    ja      as_it_is                    /* the edge: the finger goes up */
    cmp     rax, pan_time + rest
    jge     as_it_is
    ucomiss xmm5, dword ptr [rbx + pan_from]
    je      resting
    movss   dword ptr [rbx + pan_from], xmm5
    mov     eax, pan_time - 1           /* the last step of the way */
as_it_is:
    ret
resting:
    or      rax, -1
    ret
    .org    0x315600, 0
    end_patch
