/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patches for Microsoft's 32-bit libstagefrighthw.so (WSA 2407, its OMX decoder; #186, based
   on gua835's #187). ../patch-libstagefrighthw.py describes the fix, the private header fields and
   the registers at each hook. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  init_header_resume, 0x16e57
    symbol  register_with_list, 0x192ee
    symbol  register_without_list, 0x19387
    symbol  native_copy_y_loop, 0x1b550
    symbol  native_y_done, 0x1b5ab
    symbol  native_slice_resume, 0x1b5eb
    symbol  native_copy_done, 0x1b611
    symbol  native_planes_resume, 0x1b63f
    symbol  native_chroma_row_resume, 0x1b67d
    symbol  copy_arithmetic_error, 0x1b6ef

/* INT3 padding inside the executable segment: all new code is here, the hooks follow. */
    patch   0xed51
resolve_libui:
    test    eax, eax                    /* incRef */
    jz      resolve_fail                /* no anchor */
    cmp     dword ptr [eax + 0x15], 0x17a6a /* system PIC thunk */
    je      resolve_system              /* system libui */
    jmp     resolve_vndk                /* check VNDK libui */

native_chroma_row:
    /* Use the mapper chroma stride if available. */
    mov     ecx, dword ptr [ebp + 0xc]
    mov     ecx, dword ptr [ecx + 0x50]
    test    ecx, ecx
    jne     chroma_row_offset
    mov     ecx, dword ptr [esp + 0x18]
    shr     ecx, 1
chroma_row_offset:
    imul    ecx, edi
    xor     ebx, ebx
    jmp     chroma_row_resume

on_use_native_buffer:
    /* Enter the buffer metadata hook. */
    jmp     read_native_layout

native_plane_base:
    push    eax                         /* keep source plane */
    mov     eax, [ebp + 0xc]            /* already used at the hook */
    cmp     dword ptr [eax + 0x54], 1   /* valid metadata? */
    jne     plane_offsets_fallback      /* use the original offsets */
    mov     ecx, [eax + 0x48]           /* mapped Cb offset */
    mov     ebx, [eax + 0x4c]           /* mapped Cr offset */
    jmp     plane_offsets_store         /* apply the offsets */

plane_offsets_fallback:
    mov     ecx, edi                    /* original Cb offset */
plane_offsets_store:
    add     ecx, edx                    /* Cb relative to Y */
    add     ebx, edx                    /* Cr relative to Y */
    mov     [esp + 0x20], ecx
    mov     [esp + 0x24], ebx
    pop     eax                         /* restore source plane */
    xor     edi, edi                    /* first chroma row */
    mov     [esp + 0x14], eax
    jmp     native_planes_resume        /* original copy loop */

native_luma_stride:
    mov     [esp + 0x18], eax           /* original stride */
    mov     ecx, [ebp + 0xc]            /* OMX header */
    mov     ecx, [ecx + 0x58]           /* validated packed geometry */
    test    ecx, ecx
    jz      native_luma_ready           /* original layout */
    movzx   edx, cx                     /* native stride */
    cmp     edx, [esi + 0x54]           /* coded width */
    jb      native_copy_done            /* old buffer no longer fits */
    shr     ecx, 16                     /* native height */
    cmp     ecx, [esi + 0x58]           /* coded height */
    jb      native_copy_done            /* old buffer no longer fits */
    mov     [esp + 0x18], edx           /* mapper row stride */
native_luma_ready:
    cmp     dword ptr [esi + 0x58], 0   /* replay original branch */
    je      native_y_done               /* no luma rows */
    jmp     native_copy_y_loop          /* original luma copy */

native_slice_height:
    /* Use the native buffer height to find the start of chroma. */
    mov     ecx, eax
    mov     edx, dword ptr [ebp + 0xc]
    test    edx, edx
    je      native_slice_ready
    mov     edx, dword ptr [edx + 0x58]
    test    edx, edx
    je      native_slice_ready
    push    eax
    mov     eax, edx
    shr     eax, 0x10
    and     edx, 0xffff
    cmp     eax, ecx
    jb      native_slice_pop
    cmp     eax, 0x1000
    ja      native_slice_pop
    test    al, 0x1
    jne     native_slice_pop
    cmp     edx, 0x10
    jb      native_slice_pop
    test    dl, 0x1
    jne     native_slice_pop
    mov     ecx, eax
native_slice_pop:
    pop     eax
native_slice_ready:
    mov     eax, dword ptr [esp + 0x18]
    mul     ecx
    jo      copy_arithmetic_error
    jmp     native_slice_resume

read_native_layout:
    mov     edx, [eax]                  /* OMX header */
    test    edx, edx
    jz.d32  resume_buffer_registration  /* no buffer */
    push    ecx                         /* keep decoder this */
    push    ebx                         /* keep GOT */
    push    edi                         /* keep original list head */
    mov     esi, edx                    /* preserve the header across calls */
    mov     ecx, [ebp + 0x10]           /* OMX extension parameters */
    mov     ecx, [ecx + 0x14]           /* reference to sp<ANativeWindowBuffer> */
    test    ecx, ecx
    jz      layout_exit                 /* no strong pointer */
    mov     ecx, [ecx]                  /* ANativeWindowBuffer, passed by OMXNode */
    test    ecx, ecx
    jz      layout_exit                 /* no native buffer */
    cmp     dword ptr [ecx], 0x5f626672 /* '_bfr', ANDROID_NATIVE_BUFFER_MAGIC */
    jne     layout_exit                 /* wrong magic */
    cmp     dword ptr [ecx + 4], 0x60   /* i386 buffer ABI */
    jne     layout_exit                 /* wrong ABI */
    mov     eax, [ecx + 0x28]           /* native row stride */
    mov     ebx, [ecx + 0x24]           /* native buffer height */
    cmp     eax, [ecx + 0x20]           /* stride must cover width */
    jb      layout_exit                 /* does not fit */
    cmp     eax, 4096
    ja      layout_exit                 /* unsupported pitch */
    cmp     ebx, 4096
    ja      layout_exit                 /* unsupported height */
    shl     ebx, 16
    or      eax, ebx
    mov     [esi + 0x58], eax           /* do not reuse OMX nTickCount */
    jmp     layout_call                 /* query mapped planes */

layout_exit:
    cmp     dword ptr [esi + 0x54], 1
    je      layout_restore              /* keep verified geometry */
    mov     dword ptr [esi + 0x58], 0   /* keep original copy geometry */
layout_restore:
    mov     edx, esi                    /* restore live header */
    pop     edi
    pop     ebx
    pop     ecx
resume_buffer_registration:
    test    edi, edi                    /* replay original list branch */
    je      register_without_list       /* empty list */
    jmp     register_with_list          /* existing list */

layout_call:
    mov     eax, [ecx + 0x18]           /* ANativeWindowBuffer.common.incRef */
    call    resolve_libui               /* checked ABI selector */
    test    eax, eax
    jz      layout_exit                 /* unknown libui; never call it */
    sub     esp, 0x48                   /* 0x38 result, unlock ptr and alignment */
    mov     [esp + 0x38], edx           /* verified unlock address */
    lea     ebx, [ecx - 8]              /* GraphicBuffer this */
    mov     edi, esp                    /* aligned result storage */
    push    edi                         /* android_ycbcr* */
    push    0x33                        /* SW_READ_OFTEN | SW_WRITE_OFTEN */
    push    ebx                         /* this, aligned i386 call */
    call    eax                         /* GraphicBuffer::lockYCbCr */
    add     esp, 12
    test    eax, eax
    jnz     layout_release_stack        /* lock failed; no unlock */
    cmp     dword ptr [edi + 0x14], 1   /* chroma_step */
    jne.d32 layout_unlock               /* not planar 8-bit */
    mov     eax, [edi]                  /* Y pointer */
    test    eax, eax
    jz.d32  layout_unlock               /* no Y plane */
    /* The mapper contract supplies the full planes for this width and height.
       Require byte-planar output, a matching Y pitch, and Cb and Cr large enough
       for half-width rows. Do not use partial metadata or negative plane offsets. */
    movzx   edx, word ptr [esi + 0x58]  /* buffer stride */
    cmp     edx, [edi + 0xc]            /* mapped Y stride */
    jne     layout_unlock               /* inconsistent Y strides */
    mov     ecx, [edi + 0x10]           /* C pitch */
    cmp     ecx, 4096                   /* conservative pitch limit */
    ja      layout_unlock               /* unsupported pitch */
    add     ecx, ecx                    /* twice C pitch */
    cmp     ecx, edx                    /* at least one half-width row */
    jb      layout_unlock               /* short chroma row */
    mov     ecx, [edi + 4]              /* Cb address */
    sub     ecx, eax                    /* Cb - Y */
    jbe     layout_unlock               /* Cb is absent or precedes Y */
    cmp     ecx, 0x2000000                 /* reject outliers */
    jae     layout_unlock               /* unsupported layout */
    mov     edx, [edi + 8]              /* Cr address */
    sub     edx, eax                    /* Cr - Y */
    jbe     layout_unlock               /* Cr is absent or precedes Y */
    cmp     edx, 0x2000000
    jae     layout_unlock               /* unsupported layout */
    /* Require both chroma planes to follow all Y rows and not overlap, even
       when the allocator uses padded pitches. The mapper owns the buffer bounds. */
    movzx   eax, word ptr [esi + 0x5a]  /* native height */
    imul    eax, [edi + 0xc]            /* complete luma extent */
    cmp     ecx, eax                    /* Cb offset >= Y extent */
    jb      layout_unlock               /* plane overlaps luma */
    cmp     edx, eax                    /* Cr offset >= Y extent */
    jb      layout_unlock               /* plane overlaps luma */
    movzx   eax, word ptr [esi + 0x5a]  /* native height */
    inc     eax
    shr     eax, 1                      /* ceil(height/2) */
    imul    eax, [edi + 0x10]           /* chroma plane extent */
    push    ecx                         /* keep Cb offset */
    sub     ecx, edx                    /* signed separation */
    jae     chroma_separation           /* Cb is after Cr */
    neg     ecx                         /* Cr is after Cb */
chroma_separation:
    cmp     ecx, eax                    /* separation >= one chroma plane */
    pop     ecx                         /* original Cb offset */
    jb      layout_unlock               /* overlapping chroma planes */
    mov     [esi + 0x48], ecx           /* Cb offset */
    mov     [esi + 0x4c], edx           /* Cr offset */
    mov     ecx, [edi + 0x10]           /* verified C pitch */
    mov     [esi + 0x50], ecx
    mov     byte ptr [esi + 0x54], 1    /* publish all fields together */
layout_unlock:
    mov     eax, [edi + 0x38]           /* checked unlock address */
    sub     esp, 8                      /* align the next call */
    push    ebx                         /* this */
    call    eax                         /* GraphicBuffer::unlock */
    add     esp, 12
layout_release_stack:
    add     esp, 0x48
    jmp     layout_exit                 /* restore registers */

chroma_row_resume:
    mov     eax, [esp + 0x20]           /* Cr base */
    jmp     native_chroma_row_resume    /* original plane row loop */

resolve_vndk:
    cmp     dword ptr [eax + 0x15], 0x14a5e /* VNDK 33 thunk */
    jne     resolve_fail                /* unknown library */
    lea     edx, [eax - 0xb30]          /* v33 unlock */
    sub     eax, 0xc70                  /* v33 lockYCbCr */
    ret

resolve_system:
    lea     edx, [eax - 0x20930]        /* system unlock */
    sub     eax, 0x1000                 /* system lockYCbCr */
    ret

resolve_fail:
    xor     eax, eax
    ret                                 /* neither pinned libui matches */

init_header_fields:
    movups  [eax + 0x2c], xmm0          /* original */
    movups  [eax + 0x1c], xmm0          /* original */
    movups  [eax + 0x48], xmm0          /* offsets and validity */
    movups  [eax + 0x50], xmm0          /* pitch, geometry and padding */
    jmp     init_header_resume          /* original constructor */
    .org    0xf000, 0xcc
    end_patch

    patch   0x10fff                     /* the output port takes the coded width; was: cmova ecx, eax */
    .fill   3, 1, 0x90
    end_patch

    patch   0x11039                     /* and the coded height; was: cmova ecx, eax */
    .fill   3, 1, 0x90
    end_patch

    patch   0x123b0                     /* returns the coded width */
    /* The adaptive limit no longer wins. */
    mov     eax, dword ptr [esp + 4]
    xor     ecx, ecx
    cmp     byte ptr [eax + 0x49], 0
    je      width_coded_value
    mov     ecx, dword ptr [eax + 0x4c]
width_coded_value:
    mov     eax, dword ptr [eax + 0x54]
    cmp     ecx, eax
    .fill   9, 1, 0x90
    ret
    nop
    nop
    end_patch

    patch   0x123e9                     /* and the coded height; was: cmova eax, ecx */
    .fill   3, 1, 0x90
    end_patch

    patch   0x1254d                     /* the port reconfigures in adaptive mode too; was: and cl, al */
    nop
    nop
    end_patch

    patch   0x16e10                     /* the size of the header allocation; was: push 0x48 */
    /* Give the private buffer metadata room without changing OMX nSize. */
    push    0x60
    end_patch

    patch   0x16e4f                     /* its constructor; was: the first two movups there */
    jmp     init_header_fields          /* zero the private extension */
    .fill   3, 1, 0x90
    end_patch

    patch   0x192e4                     /* useAndroidNativeBuffer; was: mov edx, [eax] and the list check */
    jmp     on_use_native_buffer
    .fill   5, 1, 0x90
    end_patch

    patch   0x1b54a                     /* the copy into a GraphicBuffer; was: the luma stride */
    jmp     native_luma_stride
    nop
    end_patch

    patch   0x1b5dd                     /* where chroma begins */
    jmp     native_slice_height
    .fill   9, 1, 0x90
    end_patch

    patch   0x1b62d                     /* the Cb and Cr addresses */
    jmp     native_plane_base
    .fill   13, 1, 0x90
    end_patch

    patch   0x1b66e                     /* the chroma pitch */
    jmp     native_chroma_row
    .fill   10, 1, 0x90
    end_patch
