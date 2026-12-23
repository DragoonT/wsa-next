/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 3: AttachCurrentThread, GetEnv and AttachCurrentThreadAsDaemon return JNI_ERR for a null
   JNIEnv**, as ART does. libndk_translation.so, x86_64-36_r07.

   The three trampolines have the same frame: rbx is the guest state (x0 at 0) and r12 the guest's
   JNIEnv**. Each one's call to std::mutex::lock goes through the check. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  mutex_lock_plt, 0x45ce00    /* std::mutex::lock@plt */
    symbol  epilogue, 0x351942          /* AttachCurrentThread's stack check, pops and ret */

    patch   0x351821                    /* padding after patch 2's code */
lock_or_error:
    test    r12, r12
    jne     mutex_lock_plt              /* a tail call: returns to the trampoline */
    jmp     return_jni_err
    end_patch

    patch   0x3518d1                    /* AttachCurrentThread; was: call std::mutex::lock@plt */
    call    lock_or_error
    end_patch

    patch   0x351963                    /* padding after AttachCurrentThread */
return_jni_err:
    pop     rax                         /* the return address into the trampoline */
    mov     dword ptr [rbx], -1         /* JNI_ERR in the guest's x0 */
    jmp     epilogue
    end_patch

    patch   0x351a11                    /* GetEnv */
    call    lock_or_error
    end_patch

    patch   0x351ae1                    /* AttachCurrentThreadAsDaemon */
    call    lock_or_error
    end_patch
