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
