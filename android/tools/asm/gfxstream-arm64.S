/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's ARM64 gfxstream_backend.dll (WSA 2407). ../patch-gfxstream.py says
   what it fixes, under the same number. */
    .include "patch.inc"

/* 5. s_unUseCurrentProgram() returns when the share group no longer knows the program. x0: what
      getObjectData() returned. The original ended with "mov x0, x20"; x0 still holds the object
      there, so that instruction makes room for the check. */
    symbol  epilogue, 0x2be1e8
    symbol  wrong_object_type, 0x2be1a8

    patch   0x2be090
    cbz     x0, epilogue                /* new */
    ldr     w8, [x0, #8]
    cmp     w8, #1                      /* a program? */
    b.ne    wrong_object_type
    mov     x20, x0
    ldrb    w8, [x0, #0x1a4]            /* deleted while it was in use? */
    strb    wzr, [x0, #0x1a3]           /* not in use */
    cbz     w8, epilogue
    end_patch
