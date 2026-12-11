# USB interfaces in Android

Start WSA, open **Android › USB devices** (Ctrl+U) and confirm one interface.
Use **Show unavailable devices** to see the rest of the USB inventory. The list is
local; browsing it neither claims devices nor starts Android. An Android app must
still obtain Android USB permission. **Disconnect** returns the interface to Windows.
Closing the picker does not disconnect it. There is no persistent assignment or
automatic reconnect after removal, host exit or VM shutdown.

## Scope

* FIDO HID: usage page 0xF1D0, usage 1, unnumbered 64-byte reports. HIDClass adds
  the zero report ID on Windows only. No OTP keyboard or CCID interface is exported.
* Serial: USB-backed COM ports through a synthetic CDC-ACM interface. The original
  Windows driver stays installed, including CH340/CH341 UART, FTDI, CP210x and PL2303.
  Bulk data, line coding and DTR/RTS are mapped to the COM handle. Only the initial
  modem state is reported. In apps that select a vendor-specific driver by VID:PID,
  choose their CDC-ACM driver instead if offered.
* WinUSB: real device, configuration and string descriptors; control, bulk and interrupt
  transfers. The complete configuration must belong to the selected WinUSB function.
  Multi-configuration devices, isochronous endpoints and protected device classes are
  not exported. A partial composite device is not advertised as a complete one.

For HID and serial the host synthesizes one full-speed USB configuration for the selected function,
retaining VID:PID but not the hardware serial number. This is not a bit-for-bit
copy of the physical device. Software expecting a composite layout or proprietary
control requests may not recognize it. If the interface cannot be opened exclusively,
the connection fails without replacing a driver or changing Windows services.

## Driver changes

The picker can offer **Switch to WinUSB** for an external vendor-specific or USB test
and measurement device that passes the safety checks. This is a separate, explicit
action. The original Windows binding is recorded before any change, and **Restore
original driver** reinstalls that compatible package from the driver store. Neither
action attaches the device automatically. The CLI has the same operations:

```text
WSA-Next.exe usb --list --all
WSA-Next.exe usb --status
WSA-Next.exe usb --attach <id>
WSA-Next.exe usb --detach
WSA-Next.exe usb --switch-driver <id>
WSA-Next.exe usb --restore-driver <id>
```

Windows must offer its signed inbox WinUSB INF as a compatible candidate. Some
models, including instruments without a WINUSB compatible ID, need an appropriate
signed driver installed separately. WSA-Next does not force an incompatible INF, add
a driver package, turn off signature enforcement or reboot Windows. Already bound
WinUSB devices do not need a driver change. WinUSB exposes real USB strings; unlike
the synthesized backends, those may include a physical serial number.

## Ownership and trust

The approved background host starts the bridge only for a publisher-signed executable
and an installed release that passes the existing signed-catalog check. Debug builds
can exercise the host without an EXE signature, but still require a verified guest.
The GUI uses a local, remote-rejecting named pipe scoped to the elevated user's
session; both ends check elevation, user and session. This is not isolation from
other administrators. The host matches the selected path, class and IDs against a
fresh enumeration. Device paths can contain serial numbers; do not log them.

For each selection the host connects once to the WSA VM via AF_HYPERV (WSUB,
0x57535542). The guest acknowledges the 16-byte WSU1 preface before handing the
same stream to VHCI. Acknowledgement alone never marks a device connected: the host
waits for SET_CONFIGURATION. This shows kernel configuration, not that an app
has received permission. The host handles USB/IP SUBMIT and UNLINK, caps transfer
size at 64 KiB and outstanding device I/O at 32, and cancels pending operations
on stream loss. There is no network listener, ADB session, installer payload,
third-party driver or separate exporter process.

## Offline checks

From a VS x64 Developer PowerShell at the repository root, run the usual build
and `bin\WSA-Next.exe lng-check`. For the standalone tests (assertions enabled):

```powershell
foreach ($test in 'InventoryTest','HostTest','ExporterTest') {
    $sources = @("src\usb\tests\$test.cpp")
    if ($test -eq 'ExporterTest') { $sources += 'src\usb\WinUsbDevice.cpp' }
    cl /nologo /std:c++latest /EHsc /W4 /WX /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE /Isrc "/Fe$test.exe" @sources advapi32.lib ws2_32.lib
    if ($LASTEXITCODE) { throw "$test build failed" }
    & ".\$test.exe"
    if ($LASTEXITCODE) { throw "$test failed" }
}
```

These tests use fake PnP nodes, a stub VM, private byte streams and AF_UNIX.
They do not exercise Hyper-V, signed-host startup, physical devices or Android apps.

## Release acceptance on a signed pair

1. Verify the unsigned Release host and a mismatched guest cannot attach. With the signed
   pair, check Enforcing and examine AVC denials. Leave Android debugging disabled.
2. First use a disposable CDC-ACM loopback adapter. Check VID:PID, Android permission
   denial then grant, and a byte-for-byte round trip at two baud rates. Close and
   reopen the picker during I/O; disconnect and reopen the COM port in Windows.
3. With a dedicated FIDO test key and a disposable relying party, verify the HID
   report descriptor, CTAPHID_INIT and a user-present assertion. Verify that no
   keyboard or smart-card function has appeared in Android. Never record credentials.
4. With a spare CH341 programmer and Hantek scope, verify the WinUSB descriptors,
   Android app permission and native vendor control/bulk transfers. For a device
   that offers the inbox binding, switch and restore it explicitly.
5. Repeat with an outstanding read: physically unplug, then in a separate run stop
   the VM. Confirm Windows regains the handle, there is no silent reattach and a
   subsequent explicit connection works. Check that no network port was created.

Rollback: disconnect, restore any driver you switched, then restore the previous
signed host and matching Android release. No USB filter, firewall rule or device share
needs removal.
