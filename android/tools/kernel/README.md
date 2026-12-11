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
* **`build-kernel.sh`** builds the kernel, KernelSU-Next and the two USB/IP import modules together.
  The in-tree build produces the symbol versions used for the external module, too.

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

### USB/IP and system_ext

Keep the output directory together. Set `KERNELSU_KO=/absolute/path/to/out/wsa-next/kernelsu.ko`
for `android/tools/build.sh`. It verifies all four files against the same `SHA256SUMS` and stages
`usbip-core.ko` and `vhci-hcd.ko` unmodified under `/system_ext/etc/usbip/`. A standalone legacy
`kernelsu.ko` without the USB build outputs still builds an image without the USB service.
Pass the same build's `--kernel out/wsa-next/kernel` to `package-release.sh` and keep
`system_ext.vhdx.pair` beside the disk until packaging. The pair record catches mismatched
inputs before signing; the signed catalog, not this build record, authenticates the release.

At post-fs, init runs insmod in Android's existing modprobe domain, core first. The importer
has no module-loading authority. The pinned kernel's `vhci_sysfs.c` accepts an established
`SOCK_STREAM` descriptor without an address-family restriction. The importer hands VHCI the
connected vsock stream directly. The guest includes no USB/IP export or gadget module.

For a diskless x64 smoke test, run `bash android/tools/kernel/test-usbip.sh out/wsa-next` from
the repository root (Linux, static g++, cpio, qemu-system-x86_64). It boots the new kernel,
loads both modules, calls the production import routine with an AF_VSOCK local stream, enumerates
a synthetic USB device and checks removal on EOF. Expect `WSA_VSOCK_VHCI_OK`. This tests the
kernel handoff in isolation; Hyper-V, Android policy and physical devices need separate tests.

For a kernel-only build without any of the modules:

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
