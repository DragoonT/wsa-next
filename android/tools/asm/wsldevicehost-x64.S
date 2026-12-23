/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's x64 wsldevicehost.dll (WSA 2407). ../patch-wsldevicehost.py says what
   it fixes, under the same number. */
    .include "patch.inc"
    .intel_syntax noprefix

/* 2. The cache of guest memory windows is made for no unused windows (ApertureCache::new). */
    patch   0x1ffc4
    mov     edx, 0                      /* was 0x80. The call to the constructor follows. */
    end_patch

/* 2. The first window is the big one of 64 MB, also with such a cache. */
    patch   0x21b0f
    .nops   6                           /* was je: no capacity, no big window */
    end_patch

/* 1. notify_corruption of the virtiofs devices: a closure around DebugBreak */
    patch   0x2bb40
    ret
    end_patch
