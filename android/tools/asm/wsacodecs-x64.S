/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's x64 WSACodecs.dll (WSA 2407). ../patch-wsacodecs.py says what it fixes.

   CXvpWrapper::SetOutputType: the new output type gets the aperture of the video processor's
   current input type. The code takes the place of a log line. [rbp - 0x20] is the input type,
   [rbp - 0x18] the new output type, [rbp + 0x10] free scratch. Both are IMFMediaType. */
    .include "patch.inc"
    .intel_syntax noprefix
    .set    GetBlob, 0x78               /* IMFAttributes, offsets in the vtable */
    .set    DeleteItem, 0x98
    .set    SetBlob, 0xd0
    symbol  set_output_type, 0x18285    /* the call to IMFTransform::SetOutputType */

    patch   0x18109
    mov     rcx, qword ptr [rbp - 0x20] /* input->GetBlob(minimum_display, area, 16, NULL) */
    mov     rax, qword ptr [rcx]
    lea     rdx, [rip + minimum_display]
    lea     r8, [rbp + 0x10]
    mov     r9d, 16                     /* sizeof(MFVideoArea) */
    and     qword ptr [rsp + 0x20], 0
    call    qword ptr [rax + GetBlob]
    test    eax, eax
    js      no_aperture

    mov     rcx, qword ptr [rbp - 0x18] /* output->SetBlob(minimum_display, area, 16) */
    mov     rax, qword ptr [rcx]
    lea     rdx, [rip + minimum_display]
    lea     r8, [rbp + 0x10]
    mov     r9d, 16
    call    qword ptr [rax + SetBlob]
    mov     rcx, qword ptr [rbp - 0x18] /* output->SetBlob(geometric, area, 16) */
    mov     rax, qword ptr [rcx]
    lea     rdx, [rip + geometric]
    lea     r8, [rbp + 0x10]
    mov     r9d, 16
    call    qword ptr [rax + SetBlob]
    jmp     done

no_aperture:                            /* none on the input: the target is the whole frame */
    mov     rcx, qword ptr [rbp - 0x18]
    mov     rax, qword ptr [rcx]
    lea     rdx, [rip + minimum_display]
    call    qword ptr [rax + DeleteItem]
    mov     rcx, qword ptr [rbp - 0x18]
    mov     rax, qword ptr [rcx]
    lea     rdx, [rip + geometric]
    call    qword ptr [rax + DeleteItem]
done:
    jmp     set_output_type

minimum_display:                        /* MF_MT_MINIMUM_DISPLAY_APERTURE */
    .long   0xd7388766
    .short  0x18fe, 0x48c6
    .byte   0xa1, 0x77, 0xee, 0x89, 0x48, 0x67, 0xc8, 0xc4
geometric:                              /* MF_MT_GEOMETRIC_APERTURE */
    .long   0x66758743
    .short  0x7e5f, 0x400d
    .byte   0x98, 0x0a, 0xaa, 0x85, 0x96, 0xc8, 0x56, 0x96
    .org    0x18285, 0xcc
    end_patch
