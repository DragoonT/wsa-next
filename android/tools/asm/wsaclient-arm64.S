/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's ARM64 WsaClient.exe (WSA 2407). ../patch-wsaclient.py says what it
   fixes. The same four checks as on x64, each one was: cbz w0, to its throw. */
    .include "patch.inc"

    patch   0x28dcc                     /* CreateProcessW */
    nop
    end_patch

    patch   0x28e00                     /* SetProcessInformation */
    nop
    end_patch

    patch   0x28e1c                     /* SetPriorityClass */
    nop
    end_patch

    patch   0x28e34                     /* ResumeThread */
    nop
    end_patch
