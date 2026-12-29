/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's ARM64 gfxstream_backend.dll (WSA 2407). ../patch-gfxstream.py says
   what they fix, under the same numbers. */
    .include "patch.inc"

/* 8. The app's counter of finished Vulkan commands gets the number of the running one behind it, as
      on x64. */
    patch   0x502d0                     /* was: mov w0, #4 */
    mov     w0, #8
    end_patch

    patch   0x502dc                     /* was: str wzr, [x0] */
    str     xzr, [x0]
    end_patch

/* 10. ~RendererImpl() waits for the thread that cleans up after closed apps before it deletes the
       window, as on x64 and in the same room. The call ends before 0x760a0, where the unwind data
       has an epilogue: a return address in there would unwind wrongly. x19: this. */
    symbol  delete_window, 0x75e98
    symbol  wait_for_cleanup, 0x76090
    symbol  renderer_epilogue, 0x760b8
    symbol  thread_wait, 0xbd5d0

    patch   0x75e94                     /* was: ldr x20, [x19, #8] */
    b       wait_for_cleanup
    end_patch

    patch   0x7608c
    b       renderer_epilogue
    ldr     x0, [x19, #0x50]            /* wait_for_cleanup: the ProcessCleanupThread, which stop() */
    mov     x1, xzr                     /* has just used. The thread's result is not needed. */
    add     x0, x0, #0x40
    bl      thread_wait
    ldr     x20, [x19, #8]
    b       delete_window
    end_patch

/* 9. OpenGL ES offers ASTC textures, as on x64. x20: where the translator's list has the name, -1. */
    patch   0x148ce0
    nop                                 /* was: b.eq past the name */
    end_patch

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

/* 8. VkDecoder::decode() stops waiting for a command that will never come, as on x64, in the room of
      the same watchdog. x23: the number of this command, zero-extended. x21, x22, x24 and the
      volatile registers are free here. Giving up goes through the end of the original loop, which
      frees the annotations and then finds no data left. */
    symbol  next_command, 0x25c090      /* w22: 1 goes on, 0 returns what is in [x19, #0xe8] */
    symbol  vftable_near, 0x210000      /* RingStream's is 0x31ff48 further, at 0x52ff48; the
                                           control flow guard check 0x420000, at 0x630000 */
    .set    process_resources, 0x168    /* from x19 */
    .set    stream, 0x198
    .set    end_of_data, 0x178
    .set    decoder, 0x1c8
    .set    ptr, 0x28                   /* from x29 */
    .set    running, 4                  /* the second number of the block above */
    .set    host_state, 0x30            /* RingStream */
    .set    on_unavailable_read, 0xa8   /* std::function<int()>, -1: the channel is closed */
    .set    should_exit, 0x569
    .set    state_exit, 2               /* ~AddressSpaceGraphicsContext() is waiting for us */
    .set    interrupt_time, 8           /* KUSER_SHARED_DATA at 0x7ffe0000, in 100 ns */

    patch   0x2101d4
    ldr     x21, [x19, #process_resources]
    mov     x22, #0x7ffe0000
    adr     x24, vftable_near
    add     x24, x24, #0x31f, lsl #12
    add     x24, x24, #0xf48
    mov     w12, #0x2d00                /* 20000000: 2 s */
    movk    w12, #0x131, lsl #16
    ldr     w10, [x21]                  /* how many commands of the app are done */
still_alive:
    ldr     x9, [x22, #interrupt_time]
not_yet:
    ldr     w8, [x21]
    dmb     ish
    sub     w11, w23, w8
    cmp     w11, #1
    b.eq    our_turn
    yield
    cmp     w8, w10
    mov     w10, w8
    b.ne    still_alive                 /* one more is done */
    ldr     w11, [x21, #running]
    add     w8, w8, #1
    cmp     w8, w11
    b.eq    still_alive                 /* the next one is running */
    ldr     x0, [x19, #stream]
    ldr     x11, [x0]
    cmp     x11, x24
    b.ne    not_yet
    ldr     x11, [x0, #host_state]
    ldr     w11, [x11]
    cmp     w11, #state_exit
    b.ne    not_yet
    ldr     x11, [x22, #interrupt_time]
    sub     x11, x11, x9
    cmp     x11, x12
    b.lo    not_yet
    adr     x24, vftable_near
    add     x24, x24, #0x420, lsl #12
no_exit_yet:
    ldr     x0, [x19, #stream]
    ldr     x0, [x0, #on_unavailable_read]
    ldr     x8, [x0]
    ldr     x9, [x24]
    ldr     x8, [x8, #0x10]
    mov     x15, x8
    blr     x9
    blr     x8
    cmn     w0, #1
    b.ne    no_exit_yet
    ldr     x0, [x19, #stream]
    mov     w22, #1
    strb    w22, [x0, #should_exit]     /* the next read ends the thread, as on a normal exit */
    ldr     x8, [x19, #end_of_data]     /* nothing of this data is run */
    str     x8, [x29, #ptr]
    b       next_command
our_turn:
    str     w23, [x21, #running]
    orr     x8, x23, #0x100000000       /* as before: std::optional m_prevSeqno = seqno */
    ldr     x9, [x19, #decoder]
    str     x8, [x9, #0x280]
    b       seqno_done
    .org    0x210450, 0
seqno_done:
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
