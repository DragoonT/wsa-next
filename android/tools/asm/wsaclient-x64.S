/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's x64 WsaClient.exe (WSA 2407). ../patch-wsaclient.py says what it fixes.

   InstanceManagerRun::StartNewSession starts WSACrashUploader.exe suspended, moves it to efficiency
   mode and below normal priority, and lets it run. Each of the four calls threw on failure. */
    .include "patch.inc"
    .intel_syntax noprefix

    patch   0x27ad0                     /* CreateProcessW, was: je to the throw at line 0x977 */
    .nops   6
    end_patch

    patch   0x27b12                     /* SetProcessInformation, was: je to line 0x979 */
    .nops   6
    end_patch

    patch   0x27b31                     /* SetPriorityClass, was: je to line 0x97a */
    .nops   6
    end_patch

    patch   0x27b4b                     /* ResumeThread, was: je to line 0x97b */
    .nops   6
    end_patch
