/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's x64 WSACodecs.dll (WSA 2407). ../patch-wsacodecs.py says what it fixes.

   1. CXvpWrapper::ProcessOutput, after the video processor's ProcessOutput: edi is its result,
      rbx the wrapper, rsi the caller's MFT_OUTPUT_DATA_BUFFER with the Android buffer in it. When
      the wrapper still holds its input, the buffer now has the second field of the picture
      before. The input goes in, and the code goes back to ProcessOutput, which writes over it.
      MF_E_NOTACCEPTING goes back there too: each ProcessOutput takes a field out, so it ends.
   2. CXvpWrapper::SetOutputType: the new output type gets the aperture of the video processor's
      current input type. [rbp - 0x20] is the input type, [rbp - 0x18] the new output type,
      [rbp + 0x10] free scratch. Both are IMFMediaType.

   Each takes the place of a log line. */
    .include "patch.inc"
    .intel_syntax noprefix
    .set    Release, 0x10               /* IUnknown, offsets in the vtable */
    .set    GetBlob, 0x78               /* IMFAttributes */
    .set    DeleteItem, 0x98
    .set    SetBlob, 0xd0
    .set    ProcessInput, 0xc0          /* IMFTransform */
    .set    NOT_ACCEPTING, 0xc00d36b5   /* MF_E_NOTACCEPTING */
    .set    transform, 0x18             /* CXvpWrapper: the video processor */
    .set    input, 0x28                 /* and the IMFSample that waits for it */
    .set    dwStatus, 0x10              /* MFT_OUTPUT_DATA_BUFFER */
    symbol  process_output, 0x1682b     /* calls IMFTransform::ProcessOutput and comes to 0x16862 */
    symbol  picture_ready, 0x169c0      /* tests edi, then hands the buffer on */
    symbol  set_output_type, 0x18285    /* the call to IMFTransform::SetOutputType */

/* 1. One picture for each input, also when it is interlaced */
    patch   0x16862
    test    edi, edi
    js      picture_ready
    mov     r8, qword ptr [rbx + input] /* taken by the video processor: this is its picture */
    test    r8, r8
    jz      picture_ready
    mov     rcx, qword ptr [rbx + transform] /* transform->ProcessInput(0, input, 0) */
    mov     rax, qword ptr [rcx]
    xor     edx, edx
    xor     r9d, r9d
    call    qword ptr [rax + ProcessInput]
    mov     edi, eax
    cmp     eax, NOT_ACCEPTING          /* one more picture has to come out before */
    je      again
    test    eax, eax
    js      picture_ready
    mov     rcx, qword ptr [rbx + input] /* input->Release(), and the wrapper is free for the next */
    and     qword ptr [rbx + input], 0
    mov     rax, qword ptr [rcx]
    call    qword ptr [rax + Release]
again:
    and     dword ptr [rsi + dwStatus], 0
    jmp     process_output
    .org    0x169c0, 0xcc
    end_patch

/* 2. The picture's own aperture */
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
