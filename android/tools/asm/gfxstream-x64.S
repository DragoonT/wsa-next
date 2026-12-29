/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's x64 gfxstream_backend.dll (WSA 2407). ../patch-gfxstream.py says
   what they fix, under the same numbers. */
    .include "patch.inc"
    .intel_syntax noprefix

/* 4. ASTC textures decode on the CPU. While it sets up VkEmulation, gfxstream copies the mode from
      the features WsaClient passes (rax: the settings, +0x10: 0 off, 1 CPU, 2 GPU). */
    patch   0x22cd5                     /* was: mov rcx, [r14] / mov ecx, [rcx + 0x10] / mov [rax + 0x10], ecx */
    mov     dword ptr [rax + 0x10], 1
    nop
    nop
    end_patch

/* 8. The app's counter of finished Vulkan commands gets a second number behind it: the command that
      is running now. FrameBuffer allocates the block and sets it to 0. */
    patch   0x5641c                     /* was: mov ecx, 4 */
    mov     ecx, 8
    end_patch

    patch   0x56426                     /* was: mov dword ptr [rax], 0 */
    and     qword ptr [rax], 0
    nop
    nop
    end_patch

/* 10. ~RendererImpl() waits for the thread that cleans up after closed apps before it deletes the
       window, and the FrameBuffer with it. stop() has told that thread to end. rsi: this,
       [rsi + 8] the window, [rsi + 0x50] the ProcessCleanupThread, its thread at + 0x40. The room
       is at the end of the destructor, where it would delete the window a second time. */
    symbol  delete_window, 0x7a0d7
    symbol  wait_for_cleanup, 0x7a2c3
    symbol  renderer_epilogue, 0x7a2e6
    symbol  thread_wait, 0xca980

    patch   0x7a0cb                     /* was: mov rdi, [rsi + 8] / mov qword ptr [rsi + 8], 0 */
    jmp     wait_for_cleanup
    .org    0x7a0d7, 0xcc
    end_patch

    patch   0x7a2c1
    jmp     renderer_epilogue
    mov     rcx, qword ptr [rsi + 0x50] /* wait_for_cleanup */
    test    rcx, rcx
    je      cleanup_done
    add     rcx, 0x40
    xor     edx, edx                    /* the thread's result is not needed */
    call    thread_wait
cleanup_done:
    mov     rdi, qword ptr [rsi + 8]
    and     qword ptr [rsi + 8], 0
    jmp     delete_window
    .org    0x7a2e6, 0xcc
    end_patch

/* 4. The barrier after an upload, on_vkCmdPipelineBarrier(): an ASTC texture the CPU did not decode
      is decoded by the GPU. r12: the CompressedImageInfo, r13: the DeviceInfo. */
    symbol  is_astc, 0x1bd5f0
    symbol  barrier_as_it_is, 0x108670
    symbol  decode_on_gpu, 0x108710

    patch   0x108760
    mov     rcx, r12
    call    is_astc                     /* leaves rcx alone */
    and     al, byte ptr [r13 + 0x59]   /* emulateTextureAstc */
    je      barrier_as_it_is
    mov     rcx, qword ptr [rcx + 0x88] /* the AstcTexture, null with the GPU decoder */
    jrcxz   decode_on_gpu
    cmp     byte ptr [rcx], 0           /* its last upload was decoded on the CPU? */
    je      decode_on_gpu
    jmp     barrier_as_it_is
    nop
    nop
    end_patch

/* 9. OpenGL ES offers ASTC textures. rcGetGLString() leaves the extension's name off the guest's
      list when gfxstream's own translator does not name it, which it never does. */
    patch   0x161ce6
    .nops   6                           /* was: je past the name */
    end_patch

/* 1. LatteDecoderTelemetryPlugin::destroyContext() deletes the WSACodecPlugin it created. The code
      takes the place of a log line. rcx: this. */
    symbol  destroy_context_epilogue, 0x170e74

    patch   0x170d44
    mov     rsi, rcx
    cmp     byte ptr [rsi + 0x28], 0    /* the plugin was not created by this object? */
    jne     destroy_context_epilogue
    mov     rcx, qword ptr [rsi + 0x20] /* the WSACodecPlugin */
    test    rcx, rcx
    je      destroy_context_epilogue
    mov     qword ptr [rsi + 0x20], 0
    mov     rax, qword ptr [rcx]
    mov     edx, 1
    call    qword ptr [rax + 0x58]      /* its deleting destructor */
    jmp     destroy_context_epilogue
    .org    0x170e74, 0xcc
    end_patch

/* 7. ColorBufferGl::create() lets go of the EGL image it made from the buffer's Direct3D texture,
      before it puts another one into the same field. The GL texture keeps what it needs. The room
      comes from four glTexParameteri calls for the second texture, now a loop. r14: the color
      buffer, [r14 + 8] its image, rdi: the display. rsi is free until 0x17b9c4. */
    symbol  gl_tex_parameteri, 0x61e678 /* gfxstream's pointers to its GL and EGL functions */
    symbol  egl_destroy_image, 0x61da68

    patch   0x17b905
    mov     esi, 0x2800                 /* GL_TEXTURE_MAG_FILTER, MIN_FILTER, WRAP_S, WRAP_T */
next_parameter:
    mov     r8d, 0x2600                 /* GL_NEAREST */
    cmp     esi, 0x2802
    jb      set_parameter
    mov     r8d, 0x812f                 /* GL_CLAMP_TO_EDGE */
set_parameter:
    mov     edx, esi
    mov     ecx, 0xde1                  /* GL_TEXTURE_2D */
    call    qword ptr [rip + gl_tex_parameteri]
    inc     esi
    cmp     esi, 0x2804
    jb      next_parameter
    mov     rdx, qword ptr [r14 + 8]    /* new: eglDestroyImageKHR(display, image) */
    test    rdx, rdx
    je      image_done
    mov     rcx, rdi
    call    qword ptr [rip + egl_destroy_image]
image_done:
    jmp     second_texture_done
    .org    0x17b979, 0xcc
second_texture_done:
    end_patch

/* 7. eglDestroyImageKHR() frees the host's image of a Direct3D texture too: it asks whether there
      is one, not only whether the image is marked as native. rax: the EglImage, [rax + 8] the
      host's image, [rax + 1] set for one that belongs to somebody else. */
    symbol  image_erase, 0x185208

    patch   0x1851ce                    /* was: cmp byte ptr [rax], 0 / je / cmp / jne / mov rbx */
    mov     rbx, qword ptr [rax + 8]
    test    rbx, rbx
    je      image_erase
    cmp     byte ptr [rax + 1], 0
    jne     image_erase
    end_patch

/* 4. isRegionValid(rcx: region, edx: width, r8d: height) in AstcTexture.cpp says whether the CPU can
      decode a region. Its only caller keeps the AstcTexture at [rbp + 0xb0]. */
    patch   0x1c95e0
    sub     rsp, 0x38                   /* as before: .pdata describes it */
    xor     eax, eax
    mov     r9, qword ptr [rbp + 0xb0]
    cmp     qword ptr [r9 + 0x38], 0    /* the buffer of an earlier upload, the GPU may be reading it */
    jne     region_done
    cmp     qword ptr [r9 + 0x40], 0    /* and its memory */
    jne     region_done
    cmp     qword ptr [rcx + 0x08], 0   /* bufferRowLength, bufferImageHeight: packed data only */
    jne     region_done
    cmp     qword ptr [rcx + 0x20], 0   /* imageOffset.x, y */
    jne     region_done
    cmp     dword ptr [rcx + 0x28], 0   /* imageOffset.z */
    jne     region_done
    cmp     dword ptr [rcx + 0x2c], edx /* imageExtent: the whole mipmap */
    jne     region_done
    cmp     dword ptr [rcx + 0x30], r8d
    jne     region_done
    cmp     dword ptr [rcx + 0x34], 1
    jne     region_done
    cmp     dword ptr [rcx + 0x1c], 1   /* layerCount: the decoder makes room for one layer */
    sete    al
region_done:
    add     rsp, 0x38
    ret
    .org    0x1c96ab, 0xcc
    end_patch

/* 8. A Vulkan thread of an app that is gone stops waiting for a command that will never come.
      VkDecoder::decode() waits in this loop until the app's commands before this one are done. It
      gives up when the guest closed this thread's channel and for 2 s no command was finished and
      none was running: a slow command of a living app is never left behind. Then it takes the
      messages of the closed channel, as RingStream::read() does when the ring is empty: the thread
      that closes the channel may be waiting for room to send the last one. The code goes to the
      place of the health monitor's watchdog for the loop, which could only write a log line and
      cost each command two allocations. r14: the number of this command, zero-extended. rbx, rdi
      and the volatile registers are free here, and nothing is called while it waits. */
    symbol  ring_stream_vftable, 0x53d588
    symbol  free_annotations, 0x4ea90   /* std::unique_ptr<HangAnnotations>::~unique_ptr() */
    symbol  guard_dispatch, 0x64e010    /* __guard_dispatch_icall_fptr: calls rax */
    symbol  decode_done, 0x274138       /* after the last command: clean up, return ptr - buf */
    .set    process_resources, 0x12e0   /* from rbp */
    .set    running, 4                  /* the second number of the block above */
    .set    stream, 0x11d8
    .set    end_of_data, 0xf80
    .set    ptr, 0x1008
    .set    annotations, 0xff0
    .set    decoder, 0x11e0
    .set    host_state, 0x30            /* RingStream */
    .set    on_unavailable_read, 0xa8   /* std::function<int()>, -1: the channel is closed */
    .set    should_exit, 0x569
    .set    state_exit, 2               /* ~AddressSpaceGraphicsContext() is waiting for us */
    .set    interrupt_time, 0x7ffe0008  /* KUSER_SHARED_DATA, in 100 ns */
    .set    give_up, 20000000           /* 2 s */

    patch   0x21ad9f
    mov     rdi, qword ptr [rbp + process_resources]
    mov     edx, dword ptr [rdi]        /* how many commands of the app are done */
still_alive:
    mov     rbx, qword ptr ds:[interrupt_time]
not_yet:
    mov     eax, dword ptr [rdi]
    mov     ecx, r14d
    sub     ecx, eax
    cmp     ecx, 1
    je      our_turn
    pause
    cmp     eax, edx
    mov     edx, eax
    jne     still_alive                 /* one more is done */
    inc     eax
    cmp     eax, dword ptr [rdi + running]
    je      still_alive                 /* the next one is running */
    mov     rax, qword ptr [rbp + stream]
    lea     rcx, [rip + ring_stream_vftable]
    cmp     qword ptr [rax], rcx
    jne     not_yet
    mov     rcx, qword ptr [rax + host_state]
    cmp     dword ptr [rcx], state_exit
    jne     not_yet
    mov     rcx, qword ptr ds:[interrupt_time]
    sub     rcx, rbx
    cmp     rcx, give_up
    jb      not_yet
no_exit_yet:
    mov     rcx, qword ptr [rbp + stream]
    mov     rcx, qword ptr [rcx + on_unavailable_read]
    mov     rax, qword ptr [rcx]
    mov     rax, qword ptr [rax + 0x10]
    call    qword ptr [rip + guard_dispatch]
    cmp     eax, -1
    jne     no_exit_yet
    mov     rax, qword ptr [rbp + stream]
    mov     byte ptr [rax + should_exit], 1 /* the next read ends the thread, as on a normal exit */
    lea     rcx, [rbp + annotations]
    call    free_annotations
    mov     rax, qword ptr [rbp + end_of_data] /* nothing of this data is run */
    mov     qword ptr [rbp + ptr], rax
    jmp     decode_done
our_turn:
    mov     dword ptr [rdi + running], r14d
    movabs  rax, 0x100000000            /* as before: std::optional m_prevSeqno = seqno */
    or      r14, rax
    mov     rax, qword ptr [rbp + decoder]
    mov     qword ptr [rax + 0x280], r14
    jmp     seqno_done
    .org    0x21aff0, 0xcc
seqno_done:
    end_patch

/* 5. s_unUseCurrentProgram() returns when the share group no longer knows the program. rax: what
      getObjectData() returned. The null check had to fit into the same 33 bytes, so the object goes
      to rdi first (shorter addressing) and the short jumps go through the function's own jump. */
    symbol  jump_to_epilogue, 0x2df02a
    symbol  wrong_object_type, 0x2df091

    patch   0x2defaf
    xchg    rax, rdi
    test    rdi, rdi
    je      jump_to_epilogue            /* new */
    cmp     dword ptr [rdi + 8], 1      /* a program? */
    jne     wrong_object_type
    mov     byte ptr [rdi + 0x1a3], 0   /* not in use */
    cmp     byte ptr [rdi + 0x1a4], 0   /* deleted while it was in use? */
    je      jump_to_epilogue
    end_patch

/* 6. A window with multisampling is shown whole. Right before gfxstream copies the finished frame
      out of its multisampled buffer it unbinds a texture, which that copy does not need. Turning
      the app's scissor off fits in the same place. */
    symbol  gl_disable, 0x6203b8        /* gfxstream's pointer to the host's glDisable */

    patch   0x3e3c6a
    mov     rax, qword ptr [rip + gl_disable]   /* was: glBindTexture */
    mov     ecx, 0xc11                  /* GL_SCISSOR_TEST, was: GL_TEXTURE_2D */
    nop                                 /* was: xor edx, edx */
    nop
    end_patch
