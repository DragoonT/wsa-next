/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Code patch for Microsoft's ARM64 wsldevicehost.dll (WSA 2407). ../patch-wsldevicehost.py says
   what it fixes, under the same number. */
    .include "patch.inc"

/* 2. The cache of guest memory windows is made for no unused windows (ApertureCache::new). */
    patch   0x218e4
    mov     w0, #0                      /* was 0x80. The call to the constructor follows. */
    end_patch

/* 2. The first window is the big one of 64 MB, also with such a cache. */
    patch   0x2350c
    nop                                 /* was cbz: no capacity, no big window */
    end_patch

/* 1. notify_corruption of the virtiofs devices: a closure around DebugBreak, call_mut and call */
    patch   0x2d2e0
    ret
    end_patch

    patch   0x30620
    ret
    end_patch
