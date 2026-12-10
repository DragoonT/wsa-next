#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Build against a source archive (no SCM suffix); the release uses a literal '+'.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
k=${WSA_KERNEL_DIR:-"$here/../kernel"}
k=$(realpath "$k")
: "${KERNEL:?set KERNEL to the installed x64 Tools/kernel}" "${WORK:?set WORK to a new Linux build directory}"
KERNEL=$(realpath "$KERNEL")
src=4ee82e228f384c4335f6b2048af72d6956f74c21
mkdir -p "$WORK"
cd "$WORK"
mkdir linux out
clang --version | grep -q 'clang version 21\.1\.8\b' || { echo 'Use LLVM 21.1.8' >&2; exit 1; }
curl -fL --retry 2 "https://codeload.github.com/microsoft/WSL2-Linux-Kernel/tar.gz/$src" -o linux.tar.gz
tar -xzf linux.tar.gz --strip-components=1 -C linux
for p in "$k"/patches/*.patch; do patch --batch --fuzz=0 -d linux -p1 < "$p"; done
linux/scripts/extract-ikconfig "$KERNEL" > installed.config
cmp "$k/config-6.18-x86_64" installed.config
linux/scripts/extract-vmlinux "$KERNEL" > installed.elf
cp installed.config out/.config
linux/scripts/config --file out/.config -m USBIP_CORE -m USBIP_VHCI_HCD -d USBIP_HOST -d USBIP_VUDC
build=(make -C linux O=../out LLVM=1 LOCALVERSION=+ -j"${JOBS:-8}")
"${build[@]}" olddefconfig
grep -qx CONFIG_USBIP_CORE=m out/.config
grep -qx CONFIG_USBIP_VHCI_HCD=m out/.config
grep -qx CONFIG_USBIP_VHCI_NR_HCS=1 out/.config
if grep -Eq '^CONFIG_USBIP_(HOST|VUDC|DEBUG)=[ym]' out/.config; then exit 1; fi
"${build[@]}" bzImage
"${build[@]}" modules
mkdir candidate
cp out/drivers/usb/usbip/{usbip-core,vhci-hcd}.ko candidate/
awk '$3 == "drivers/usb/usbip/usbip-core"' out/Module.symvers > candidate/core.symvers
python3 "$here/verify.py" installed.elf candidate/{usbip-core.ko,vhci-hcd.ko,core.symvers}
mv candidate verified
mkdir -p "$here/modules"
cp verified/{usbip-core.ko,vhci-hcd.ko,core.symvers} "$here/modules/"
