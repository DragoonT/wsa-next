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
