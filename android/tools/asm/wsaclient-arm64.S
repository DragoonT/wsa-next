/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's ARM64 WsaClient.exe (WSA 2407). ../patch-wsaclient.py says what
   they fix, wsaclient-x64.S how, under the same numbers.

   1. The same four checks as on x64, each one was: cbz w0, to its throw. */
    .include "patch.inc"

    patch   0x28dcc                     /* CreateProcessW */
    nop
    end_patch

    patch   0x28e00                     /* SetProcessInformation */
    nop
    end_patch

    patch   0x28e1c                     /* SetPriorityClass */
    nop
    end_patch

    patch   0x28e34                     /* ResumeThread */
    nop
    end_patch

/* Windows ICU can return Etc/Unknown for British Columbia Standard Time. Read the Windows
   key before either ICU path. x24 holds ucal_getHostTimeZone or null on older Windows.
   Only BC enters the host result constructor with x24 null. */
    symbol  host_zone, 0x4cf10
    symbol  make_zone, 0x4cf78
    symbol  use_zone, 0x4d0f0
    symbol  read_zone, 0x4d1e4
    symbol  region_zone, 0x4d1f8
    symbol  zone_error, 0x4d56c

    patch   0x4cf0c
    b       check_zone
    end_patch

    patch   0x4cf88
    cbz     x24, copy_zone
    end_patch

    patch   0x4d19c
check_zone:
    ldr     x22, [x25, #0x4d8]
    add     x0, x25, #0x110             /* DYNAMIC_TIME_ZONE_INFORMATION */
    mov     x9, x0
    mov     w8, #27
clear_zone:
    stp     xzr, xzr, [x9], #16
    subs    w8, w8, #1
    b.ne    clear_zone
    b       read_zone                   /* GetDynamicTimeZoneInformation */
other_zone:
    cbnz    x24, host_zone
    cmn     w0, #1
    b.eq    zone_error
    b       region_zone
copy_zone:
    ldr     x9, [x25, #0x80]            /* 17 UTF-16 units: always heap-backed */
    b       write_vancouver
    .org    0x4d1e4
    end_patch

    patch   0x4d1f0
    cmn     w0, #1
    b       match_zone
    end_patch

/* 4. The window procedure of WSA's windows, right after IsWindow(): was cbz to the throw at line 503,
      now to its DefWindowProcW (x24, w22, x21, x20 hold the arguments). */
    symbol  default_message, 0x11235c

    patch   0x110d14
    cbz     w0, default_message
    end_patch

/* 2. Touchpad scrolling. The field at [injector + 0xf4] holds wheel units, 120 to a notch, and the
      free byte behind the bool at 0x100 is not 0 when they come from a touchpad.

   GestureInjector::InjectPan(). x19: the injector, w20: 0 a vertical pan, 1 a horizontal one,
   w22: the wheel's movement, free after start_pan. */
    symbol  cancel_gestures, 0x1a3f88
    symbol  start_pan, 0x1a10fc
    symbol  pan_done, 0x1a1228
    symbol  default_dpi, 0x1a1260       /* 96.0 */
    .set    least_units, 30             /* a quarter of a notch: less waits for more */
    .set    notch, 120
    .set    touchpad, 0x101             /* in the injector */

    patch   0x1a1020
    ldr     s8, default_dpi             /* start_pan uses it */
    mov     w8, #notch
    sdiv    w9, w22, w8
    msub    w9, w9, w8, w22             /* a wheel moves by whole notches */
    strb    w9, [x19, #touchpad]
    ldr     w8, [x19, #0xf4]
    add     w22, w22, w8
    ldr     x9, [x19, #0xb8]
    ldr     x9, [x9]                    /* the first gesture */
    ldrb    w8, [x9, #0x19]             /* none? */
    cbnz    w8, not_running
    ldr     w8, [x9, #0x1c]
    eor     w8, w8, w20
    cbz     w8, running
    cmp     w8, #1                      /* the other pan: fingers do not move quite straight */
    b.eq    pan_done
not_running:
    add     w8, w22, #least_units - 1
    cmp     w8, #2 * (least_units - 1)
    b.hi    enough
running:                                /* its steps or its end look at what is left */
    str     w22, [x19, #0xf4]
    b       pan_done
enough:
    mov     x0, x19
    bl      cancel_gestures             /* this clears the units too */
    str     w22, [x19, #0xf4]
    b       start_pan

/* The unused tail after the unconditional jump fits the two ASCII literals and the
   comparison against TimeZoneKeyName, including its terminating UTF-16 zero. */
match_zone:
    b.eq    not_bc
    add     x9, x25, #0x1bc
    adr     x10, bc_key
compare_key:
    ldrh    w11, [x9], #2
    ldrb    w12, [x10], #1
    cmp     w11, w12
    b.ne    not_bc
    cbnz    w11, compare_key
    mov     x24, xzr
    mov     w23, #17
    b       make_zone
not_bc:
    b       other_zone
write_vancouver:
    adr     x10, vancouver
write_unit:
    ldrb    w11, [x10], #1
    strh    w11, [x9], #2
    cbnz    w11, write_unit
    b       use_zone
bc_key:
    .asciz  "British Columbia Standard Time"
vancouver:
    .asciz  "America/Vancouver"
    .org    0x1a10fc
    end_patch

/* 2. GestureInjector::InjectPanResidualOffset(): how far the finger goes, in 1/30 of a point:
      max(16 * units, min(25 * units, 3000)). A touchpad's finger sets out for a notch at most, and
      its first step adds the rest. The room comes from a check of the gesture's type, which both
      callers get right. x20: the injector, w19: the gesture, x23: the frame. */
    /* The state of a pan, which its timer's steps get in x20. Microsoft's part: */
    .set    pan_start, 0x08             /* when it began */
    .set    pan_injector, 0x10
    .set    pan_point, 0x18             /* POINT: only the other coordinate counts here */
    .set    pan_gesture, 0x20
    /* Added, in pixels along the way of the pan: */
    .set    pan_dpi, 0x24               /* int, the rest are floats */
    .set    pan_from, 0x30
    .set    pan_to, 0x34
    .set    pan_low, 0x38               /* the window's edges */
    .set    pan_high, 0x3c

    patch   0x1a12a4
    ldr     w21, [x20, #0xf4]
    mov     w8, #notch
    cmp     w21, w8
    csel    w22, w8, w21, gt
    ldr     x8, [x20]
    nop
    end_patch

    patch   0x1a12d0                    /* w0: dpi */
    mov     w8, #notch
    cmn     w22, w8
    csneg   w22, w22, w8, ge
    ldrb    w9, [x20, #touchpad]
    cmp     w9, #0
    csel    w22, w21, w22, eq           /* a wheel: all units */
    sub     w21, w21, w22
    str     w21, [x20, #0xf4]
    str     w0, [x23, #0x20 + pan_dpi - pan_point]
    cmp     w22, #0
    cneg    w21, w22, mi                /* the units without their sign */
    mov     w9, #25
    mul     w9, w21, w9
    mov     w10, #3000
    cmp     w9, w10
    csel    w9, w9, w10, lo
    lsl     w8, w21, #4
    cmp     w9, w8
    csel    w9, w9, w8, hs
    mul     w9, w9, w0                  /* to pixels: dpi / 96 / 30 */
    mov     w10, #96 * 30
    udiv    w9, w9, w10
    cmp     w22, #0
    cneg    w22, w9, mi
    ldr     x21, [x20, #0xf8]           /* the start, a POINT */
    end_patch

    patch   0x1a13a4                    /* v16: the window; was: the end moved into the window */
    str     x21, [x23, #0x20]
    cbnz    w19, sideways
    lsr     x21, x21, #32
    ext     v16.16b, v16.16b, v16.16b, #4
sideways:
    scvtf   v16.4s, v16.4s
    mov     s17, v16.s[2]
    fmov    s18, #1.0
    fsub    s17, s17, s18
    scvtf   s18, w21
    add     w21, w21, w22
    scvtf   s19, w21
    fmax    s19, s19, s16
    fmin    s19, s19, s17
    stp     s18, s19, [x23, #0x10]      /* pan_from, pan_to */
    stp     s16, s17, [x23, #0x18]      /* pan_low, pan_high */
    nop
    end_patch

    symbol  operator_new, 0x26aca0

    patch   0x1a1420                    /* the state for the timer */
    ldr     x21, [x23, #0x40]
    mov     x0, #0x40                   /* was: 0x30 */
    str     w19, [x23, #0x28]
    bl      operator_new
    dup     v17.2d, x21
    mov     v17.d[1], x20
    str     x0, [x23, #0x40]
    ldr     q16, [x23, #0x20]
    ldr     q18, [x23, #0x10]
    add     x8, x0, #0x8
    stp     q17, q16, [x8]
    str     q18, [x0, #pan_from]
    end_patch

/* 2. follow, see wsaclient-x64.S. x20: the pan, x0: the injector, x8: the time now, s16: the part of
      the 150 ms that is over, s18: 1, s22: the finger's place, s20, s21: pan_from, pan_to, s17: the
      units that came, s24: pan_dpi. Keeps x0, x1 and x2, the arguments for finger_move. It has
      the place of the check of the gesture's type and the unused end of .text. */
    patch   0x1a14dc
follow:
    scvtf   s24, s24
    ldr     s23, units_per_dpi
    fdiv    s24, s24, s23
    fmadd   s17, s17, s24, s21
    ldp     s19, s23, [x20, #pan_low]
    fmax    s19, s17, s19
    fmin    s19, s19, s23
    fsub    s17, s17, s19               /* beyond the edge of the window */
    b       follow_on
    end_patch

/* 2. A step of a pan, every 10 ms. x20: its state. The finger goes from pan_from to pan_to in
      150 ms, as before. Was: the same for x and y. */
    symbol  finger_move, 0x1a5390

    patch   0x1a8ef0
    ldr     x9, [x20, #pan_start]
    add     x19, x20, #pan_injector     /* the code at finger_up uses it */
    ldr     x8, [x29, #0x10]
    sub     x10, x8, x9
    scvtf   s16, x10
    ldr     s17, pan_time
    fdiv    s16, s16, s17
    fmov    s18, #1.0
    fmin    s17, s16, s18
    ldp     s20, s21, [x20, #pan_from]
    fsub    s22, s21, s20
    fmadd   s22, s22, s17, s20
    fcvtzs  w11, s22
    ldr     w12, [x20, #pan_gesture]
    ldr     x2, [x20, #pan_point]
    str     x2, [x29, #0x10]
    sub     x12, x29, x12, lsl #2
    str     w11, [x12, #0x14]
    ldr     x2, [x29, #0x10]
    ldr     x0, [x19]
    ldr     w1, [x0, #0xec]
    ldrb    w9, [x0, #touchpad]
    ldr     s17, [x0, #0xf4]
    scvtf   s17, s17
    ldr     s24, [x20, #pan_dpi]
    cbnz    w9, follow
    mov     w11, #1000                  /* a wheel does not rest */
nothing_new:                            /* w11: the units that wait */
    fcmp    s16, s18
    b.lt    move
    add     w11, w11, #least_units - 1
    cmp     w11, #2 * (least_units - 1)
    b.hi    finger_up
    ldr     s17, rest_over
    fcmp    s16, s17
    b.ge    finger_up
    fcmp    s20, s21
    b.eq    leave                       /* the finger rests */
    str     s21, [x20, #pan_from]
move:
    bl      finger_move
    b       leave
finger_up:
    end_patch

/* 2. The end of a pan starts the next one only when enough is left, and keeps the rest for the next
      movement of the wheel. x19: the injector, w8: the units left. The three ways out set the
      result 0 where the function reads it back, so its last jump makes room for one more store. */
    symbol  pan_over, 0x1a902c
    symbol  leave, 0x1a9038

    patch   0x1a8f9c
    add     w9, w8, #least_units - 1
    cmp     w9, #2 * (least_units - 1)
    mov     x0, x19
    b.ls    pan_over
    end_patch

    patch   0x1a901c                    /* the next pan begun, nothing to release */
    cbz     x8, leave
    end_patch

    patch   0x1a9028                    /* the next pan begun */
    b       leave
    mov     w20, w8                     /* pan_over */
    bl      cancel_gestures
    str     w20, [x19, #0xf4]
    str     wzr, [x29, #0x10]           /* leave */
    end_patch                           /* ldr w0, [x29, #0x10] */

    patch   0x1a9050                    /* were: 1e9, 1e7 and 1.5e6 */
pan_time:
    .float  150000000.0                 /* nanoseconds */
rest_over:
    .float  1.4                         /* 60 ms after pan_time */
units_per_dpi:
    .float  115.2                       /* 96 * 30 / 25 */
    end_patch

    patch   0x3545b4
follow_on:
    fdiv    s17, s17, s24
    ldr     s23, most_waiting
    fmin    s17, s17, s23
    fneg    s23, s23
    fmax    s17, s17, s23
    fcvtns  w11, s17
    str     w11, [x0, #0xf4]
    fcmp    s19, s21
    b.ne    go_on
    b       nothing_new
go_on:
    fsub    s17, s19, s22               /* 30 ms of 150 are left for the way from s22 */
    fmov    s23, #5.0
    fmsub   s20, s17, s23, s19
    stp     s20, s19, [x20, #pan_from]
    mov     x9, #0x7270000              /* 120 ms */
    sub     x8, x8, x9
    str     x8, [x20, #pan_start]
    b       move
most_waiting:
    .float  360.0                       /* 3 * notch */
    end_patch
