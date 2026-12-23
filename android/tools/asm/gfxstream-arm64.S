/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's ARM64 gfxstream_backend.dll (WSA 2407). ../patch-gfxstream.py says
   what they fix, under the same numbers. */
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

/* 6. A window with multisampling is shown whole. As on x64, turning the app's scissor off takes the
      place of a glBindTexture(GL_TEXTURE_2D, 0). x22: the page of gfxstream's OpenGL pointers, x9:
      the control flow guard check, which takes the function in x15. */
    patch   0x3de678
    ldr     x8, [x22, #0x2a8]           /* glDisable, was: glBindTexture */
    mov     x15, x8
    blr     x9
    mov     w0, #0xc11                  /* GL_SCISSOR_TEST, was: GL_TEXTURE_2D */
    nop                                 /* was: mov w1, wzr */
    end_patch
