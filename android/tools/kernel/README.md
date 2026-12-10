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
     tracking is built on (upstream's refuses netd's rules);
  4. `0004` ksmbd looks up its shares from the root of the process that started it, so that a
     server started inside Android's mount namespace finds Android's storage (#90);
  5. `0005` exports for the optional KernelSU-Next module (`kernelsu/` below), each one only to a
     module named `kernelsu` (`EXPORT_SYMBOL_FOR_MODULES`). Nothing else changes: without the
     module the kernel behaves as before.
* **`config-6.18-x86_64`**, **`config-6.18-arm64`**: the complete configurations of the released
  kernels. Each is Microsoft's WSA 2407 kernel configuration (built into that kernel, read with
  `scripts/extract-ikconfig`) merged with `wsa-next-6.18.fragment`, then `make olddefconfig`.
* `port-ack.py` and `fix-ack-618.py` made patches 1 and 3 from the ACK files: the first copies
  them into the tree, the second adapts them to 6.18.
* **`kernelsu/`**: the KernelSU-Next release whose module goes with the kernel, and our two
  patches to it (see `kernelsu/README.md`).
* **`build-kernel.sh`** builds the kernel and the module as one pair: the module is linked against
  that very kernel build (modversions), so the two always come from one run.

Built with clang 21.1.8 (`LLVM=1`, no LTO):

```
git clone --single-branch -b linux-msft-wsl-6.18.y https://github.com/microsoft/WSL2-Linux-Kernel.git
cd WSL2-Linux-Kernel
git checkout -b wsa-next 4ee82e228f384c4335f6b2048af72d6956f74c21
git am <wsa-next>/android/tools/kernel/patches/*.patch
cd ..

git clone https://github.com/KernelSU-Next/KernelSU-Next.git
cd KernelSU-Next
git checkout -b wsa-next v3.4.2
git am <wsa-next>/android/tools/kernel/kernelsu/*.patch
cd ..

# x64: out/wsa-next/kernel (bzImage) and out/wsa-next/kernelsu.ko
<wsa-next>/android/tools/kernel/build-kernel.sh x64 WSL2-Linux-Kernel KernelSU-Next out

# ARM64: out-arm64/wsa-next/kernel (Image) and out-arm64/wsa-next/kernelsu.ko
<wsa-next>/android/tools/kernel/build-kernel.sh arm64 WSL2-Linux-Kernel KernelSU-Next out-arm64
```

Without the module, the kernel alone is the same as before:

```
mkdir -p out && cp <wsa-next>/android/tools/kernel/config-6.18-x86_64 out/.config
make LLVM=1 O=out olddefconfig && make LLVM=1 O=out -j"$(nproc)" bzImage
```

The released kernels are exactly these builds. The `sha256` of the `kernel` component in the
manifest matches the image itself, and `kernelsu.ko` is the file at
`/system_ext/etc/kernelsu/kernelsu.ko`:

| Release | Kernel | SHA-256 |
|---|---|---|
| x64, `15.0.20261210.3` | `bzImage` | `26c5f62c6e9d41f2a4772e132304d183422a504dee97cb10389801a0bf1cb181` |
| x64, `15.0.20261210.3` | `kernelsu.ko` (in `system_ext`) | `241049981a1edb69bfbe04b26cbaf38fcd656e359f402db9552b87f4aa806bd5` |
| ARM64 preview, `15.0.20261210.3` | `Image` | `1946345e00a9abd680b489a8540ddb18120758ca24643d727bee053d958c8914` |
| ARM64 preview, `15.0.20261210.3` | `kernelsu.ko` (in `system_ext`) | `cfd0dcd4ca9a8d1ab365c4cedad0067e616e3aa50c10e7b9882c8b02a282262c` |

A build from these sources reproduces the code but not the same bytes: the kernel embeds the
build host, the user and the time.
