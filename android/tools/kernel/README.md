# WSA-Next kernel (Linux 6.18)

The kernel in WSA-Next's Android releases (the `kernel` component, `Tools/kernel` in the WSA
package) is GPL-2.0 and is built from these sources:

* **Base:** Microsoft's WSL2 kernel, <https://github.com/microsoft/WSL2-Linux-Kernel>, branch
  `linux-msft-wsl-6.18.y` at commit `4ee82e228f384c4335f6b2048af72d6956f74c21`
  ("Merge tag 'rolling-lts/wsl/6.18.64.1' into linux-msft-wsl-6.18.y", 6.18.64.1).
* **`patches/`**, applied in order on top of it:
  1. `0001` ashmem, xt_quota2 and uid_sys_stats from the Android common kernel
     (<https://android.googlesource.com/kernel/common>, branch `android15-6.6`), adapted to the
     6.18 API;
  2. `0002` ACK's cgroup v1 rule: a holder of `CAP_SYS_NICE` may move other users' tasks between
     groups, which system_server needs for the top-app, foreground and background cpusets;
  3. `0003` ACK's `xt_IDLETIMER`, which sends netd the uevents Android's network activity
     tracking is built on (upstream's refuses netd's rules).
* **`config-6.18-x86_64`**, **`config-6.18-arm64`**: the complete configurations of the released
  kernels. Each is Microsoft's WSA 2407 kernel configuration (built into that kernel, read with
  `scripts/extract-ikconfig`) merged with `wsa-next-6.18.fragment`, then `make olddefconfig`.
* `port-ack.py` and `fix-ack-618.py` made patches 1 and 3 from the ACK files: the first copies
  them into the tree, the second adapts them to 6.18.

Built with clang 21.1.8 (`LLVM=1`, no LTO):

```
git clone --single-branch -b linux-msft-wsl-6.18.y https://github.com/microsoft/WSL2-Linux-Kernel.git
cd WSL2-Linux-Kernel
git checkout -b wsa-next 4ee82e228f384c4335f6b2048af72d6956f74c21
git am <wsa-next>/android/tools/kernel/patches/*.patch

# x64: out/arch/x86/boot/bzImage
mkdir -p out && cp <wsa-next>/android/tools/kernel/config-6.18-x86_64 out/.config
make LLVM=1 O=out olddefconfig && make LLVM=1 O=out -j"$(nproc)" bzImage

# ARM64: out-arm64/arch/arm64/boot/Image
mkdir -p out-arm64 && cp <wsa-next>/android/tools/kernel/config-6.18-arm64 out-arm64/.config
make ARCH=arm64 LLVM=1 O=out-arm64 olddefconfig && make ARCH=arm64 LLVM=1 O=out-arm64 -j"$(nproc)" Image
```

The released kernels are exactly these builds. The `sha256` of the `kernel` component in the
manifest matches the image itself:

| Release | Kernel | SHA-256 |
|---|---|---|
| x64, `15.0.20261205.4` | `bzImage` | `5c50846c0ddd1eb6df3e28be35ca84847b6396523017788a65fb15a81a2a5150` |
| ARM64 preview, `15.0.20261205` | `Image` | `9b277de737b87b646ce72c02beeca1fd049c89ffbd4b8968cef8244985b4f488` |

A build from these sources reproduces the code but not the same bytes: the kernel embeds the
build host, the user and the time.
