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

/* 2. Touchpad scrolling. The field at [injector + 0xf4] holds wheel units, 120 to a notch.

   GestureInjector::InjectPan(). x19: the injector, w20: 0 a vertical pan, 1 a horizontal one,
   w22: the wheel's movement, free after start_pan. */
    symbol  cancel_gestures, 0x1a3f88
    symbol  start_pan, 0x1a10fc
    symbol  pan_done, 0x1a1228
    symbol  default_dpi, 0x1a1260       /* 96.0 */
    .set    least_units, 30             /* a quarter of a notch: less waits for more */

    patch   0x1a1020
    ldr     s8, default_dpi             /* start_pan uses it */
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
    ldr     w8, [x19, #0xf4]
    add     w22, w22, w8
    str     w22, [x19, #0xf4]
    add     w8, w22, #least_units - 1
    cmp     w8, #2 * (least_units - 1)
    b.ls    pan_done
    mov     x0, x19
    bl      cancel_gestures             /* this clears the units too */
    str     w22, [x19, #0xf4]
    b       start_pan
running:                                /* its end looks at what is left */
    ldr     w8, [x19, #0xf4]
    add     w8, w8, w22
    str     w8, [x19, #0xf4]
    b       pan_done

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
      max(16 * units, min(25 * units, 3000)). The room comes from a check of the gesture's type,
      which both callers get right. x20: the injector, w22: free until the result is used. */
    patch   0x1a12a4
    ldr     w21, [x20, #0xf4]
    str     wzr, [x20, #0xf4]
    cmp     w21, #0
    cneg    w22, w21, mi                /* the units without their sign */
    ldr     x8, [x20]
    nop
    end_patch

    patch   0x1a12d0                    /* w0: dpi; the result goes to w10 */
    mov     w9, #25
    mul     w9, w22, w9
    mov     w10, #3000
    cmp     w9, w10
    csel    w9, w9, w10, lo
    lsl     w8, w22, #4
    cmp     w9, w8
    csel    w9, w9, w8, hs
    mul     w9, w9, w0                  /* to pixels: dpi / 96 / 30 */
    mov     w10, #96 * 30
    udiv    w9, w9, w10
    cmp     w21, #0
    cneg    w10, w9, mi
    nop
    end_patch

/* 2. The end of a pan starts the next one only when enough is left, and keeps the rest for the next
      movement of the wheel. x19: the injector, w8: the units left. The three ways out set the
      result 0 where the function reads it back, so its last jump makes room for one more store. */
    symbol  pan_over, 0x1a902c
    symbol  leave, 0x1a9038

    patch   0x1a8f80                    /* a step of the pan done */
    b       leave
    end_patch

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
