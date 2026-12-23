/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Patch 9: a previous host sigaction converts to the ARM64 one without a look at its restorer
   (#188). berberis::GuestSignalAction::Change in libndk_translation.so, x86_64-36_r07. */
    .include "patch.inc"
    .intel_syntax noprefix
    symbol  convert_to_guest, 0x3430fa  /* clears SA_RESTORER and stores a null restorer */

    patch   0x3430d0                    /* was: the check of the host restorer's instructions */
    jmp.d32 convert_to_guest
    end_patch
