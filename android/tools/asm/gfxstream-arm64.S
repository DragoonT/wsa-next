/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's ARM64 gfxstream_backend.dll (WSA 2407). ../patch-gfxstream.py says
   what they fix, under the same numbers. */
    .include "patch.inc"

/* 7. ColorBufferGl::create() lets go of the EGL image it made from the buffer's Direct3D texture,
      as on x64, in the room of the same four glTexParameteri calls. x20: the color buffer,
      [x20, #8] its image, x23: the display, x19 and x28: the page of gfxstream's OpenGL pointers,
      x26: the page of the control flow guard check. x27 is free until 0x161910. */
    patch   0x161830
    mov     w27, #0x2800                /* GL_TEXTURE_MAG_FILTER, MIN_FILTER, WRAP_S, WRAP_T */
next_parameter:
    ldr     x8, [x28, #0x698]           /* glTexParameteri */
    ldr     x9, [x26]
    mov     x15, x8
    blr     x9
    mov     w0, #0xde1                  /* GL_TEXTURE_2D */
    mov     w1, w27
    mov     w2, #0x2600                 /* GL_NEAREST */
    tbz     w27, #1, set_parameter
    mov     w2, #0x812f                 /* GL_CLAMP_TO_EDGE, for 0x2802 and 0x2803 */
set_parameter:
    blr     x8
    add     w27, w27, #1
    tbz     w27, #2, next_parameter     /* up to 0x2803 */
    ldr     x1, [x20, #8]               /* new: eglDestroyImageKHR(display, image) */
    cbz     x1, second_texture_done
    sub     x8, x19, #0x588             /* 0x60ea78, its pointer */
    ldr     x8, [x8]
    ldr     x9, [x26]
    mov     x15, x8
    blr     x9
    mov     x0, x23
    blr     x8
    b       second_texture_done
    .org    0x1618b0, 0
second_texture_done:
    end_patch

/* 7. eglDestroyImageKHR() frees the host's image of a Direct3D texture too, as on x64. x8: the
      EglImage, [x8, #8] the host's image. The check of [x8, #1] behind it stays. */
    symbol  image_erase, 0x16bcb4

    patch   0x16bc5c                    /* was: ldrb w9, [x8] / cbz w9 */
    ldr     x9, [x8, #8]
    cbz     x9, image_erase
    end_patch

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
