# USB/IP guest components (x86-64, opt-in)

This directory builds the Android half of the single-device Windows bridge.
It does not change the default kernel, boot images, installation or SELinux
policy. Use it only on the tested Android 15 build (incremental 202612100949,
Linux 6.18.64.1+ #9). The host must independently check the running OS and
kernel before loading modules. For a new build, revalidate the ABI and update
both checks together. Never force-load the modules.

## Build in a Linux x86-64 environment

Use Android NDK r27d, Python 3, a host C compiler, curl, patch and the
[WSA-Next kernel toolchain](../kernel/README.md) including LLVM 21.1.8.
Set KERNEL to the actual unmodified x64 Tools/kernel image. The full kernel
build needs a fresh work directory on a Linux filesystem.

```sh
cd android/tools/usbip
export ANDROID_NDK_HOME=/path/to/android-ndk-r27d
export KERNEL=/path/to/Tools/kernel
export WORK=$(mktemp -d)
python3 -B test_attach.py -v
bash build.sh
bash build-kernel.sh
```

The kernel script uses the pinned Microsoft source archive and the four
sibling kernel patches, compares the installed and repository configurations,
then builds only the USB/IP core and VHCI options as modules. It does not
install the resulting kernel. The verifier checks the extracted kernel build,
module names, vermagic and the version CRCs of the identifiers imported from
the kernel and the new core. Ship `attach`, `modules/usbip-core.ko` and
`modules/vhci-hcd.ko` together from the same successful build. The
`modules/core.symvers` file is for independent verification only.

## Protocol with the Windows controller

The controller owns the session lock, the session-scoped reverse mapping, the
temporary privileged staging directory and the two modules. The helper has
no TCP listener. It expects an abstract socket name, canonical usbipd-win bus
ID and VID:PID. Pass the 64 lowercase hexadecimal bytes of the random session
proof over raw stdin, not via the command line or logs. This is a bridge
handshake, unrelated to user credentials.

```text
attach wsa_fido_<16 lowercase hex> <bus>-<port> <vid>:<pid>
ATTACHED <decimal VHCI port> <eight hexadecimal digits of device ID>
attach detach <decimal VHCI port> <eight hexadecimal digits of device ID>
```

The exporter must offer exactly one device and accept the session proof
before each USB/IP request. The helper checks the selected target and both
descriptor snapshots, requires an idle controller, verifies the kernel's
enforcing socket access before IMPORT and chooses the hs or ss root hub.
ATTACHED means the kernel accepted the socket, **not** that Android has
enumerated the device. The controller must also check VHCI state 006 and
Android USB Host before reporting success to the user.

Detach only with the returned port and ID while holding the session lock.
An empty port is already detached. The helper refuses a different device ID
or an in-progress enumeration (005), where Linux hides the ID. On connection
loss, close the session transport and wait for the kernel to release its
port. Never unload a controller with another occupied port.

## Verification and recovery

Run `python3 -B test_attach.py -v` before building modules. The four test
groups run on Linux without ADB, root or a connected device. For an
independent check after building, run this in the same directory:

```sh
python3 verify.py "$WORK/installed.elf" modules/usbip-core.ko \
  modules/vhci-hcd.ko modules/core.symvers
```

On the tested x64 image, the verifier found 12,814 kernel exports and
matched 38 core and 88 VHCI imports. Any mismatch stops the build.
After a live test, remove only the session's mapping and staging files.
Unload the idle VHCI module before the core and restore the ordinary ADB
shell (UID 2000). Leave SELinux Enforcing.

The offline tests use socket pairs and synthetic sysfs rows. They do not
measure real device compatibility, throughput or authentication results.
