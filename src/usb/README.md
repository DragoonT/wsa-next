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
* Serial: USB CDC-ACM with the Windows inbox usbser driver. Bulk data, line coding
  and DTR/RTS are mapped to the COM handle. Only the initial modem state is reported.
  Vendor-specific serial protocols, isochronous transfers and whole-device capture
  are out of scope.

The host synthesizes one full-speed USB configuration for the selected function,
retaining VID:PID but not the hardware serial number. This is not a bit-for-bit
copy of the physical device. Software expecting a composite layout or proprietary
control requests may not recognize it. If the interface cannot be opened exclusively,
the connection fails without replacing a driver or changing Windows services.

## Ownership and trust

The approved background host starts the bridge only for a publisher-signed executable
and an installed release that passes the existing signed-catalog check. A local
unsigned build can test the picker and protocol, not attach through this bridge.
The GUI uses a local, remote-rejecting named pipe scoped to the elevated user's
session; both ends check elevation, user and session. This is not isolation from
other administrators. The host matches the selected path, class and IDs against a
fresh enumeration. Device paths can contain serial numbers; do not log them.

For each selection the host connects once to the WSA VM via AF_HYPERV (WSUB,
0x57535542). The guest acknowledges the 16-byte WSU1 preface before handing the
same stream to VHCI. Acknowledgement alone never marks a device connected: the host
waits for SET_CONFIGURATION(1). This shows kernel configuration, not that an app
has received permission. The host handles USB/IP SUBMIT and UNLINK, caps transfer
size at 64 KiB and outstanding device I/O at 32, and cancels pending operations
on stream loss. There is no network listener, ADB session, installer payload,
third-party driver or separate exporter process.

## Offline checks

From a VS x64 Developer PowerShell at the repository root, run the usual build
and `bin\WSA-Next.exe lng-check`. For the standalone tests (assertions enabled):

```powershell
foreach ($test in 'InventoryTest','HostTest','ExporterTest') {
    cl /nologo /std:c++latest /EHsc /W4 /WX /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE /Isrc "/Fo$test.obj" "/Fe$test.exe" "src\usb\tests\$test.cpp" advapi32.lib ws2_32.lib
    if ($LASTEXITCODE) { throw "$test build failed" }
    & ".\$test.exe"
    if ($LASTEXITCODE) { throw "$test failed" }
}
```

These tests use fake PnP nodes, a stub VM, private byte streams and AF_UNIX.
They do not exercise Hyper-V, signed-host startup, physical devices or Android apps.

## Release acceptance on a signed pair

1. Verify the unsigned host and a mismatched guest cannot attach. With the signed
   pair, check Enforcing and examine AVC denials. Leave Android debugging disabled.
2. First use a disposable CDC-ACM loopback adapter. Check VID:PID, Android permission
   denial then grant, and a byte-for-byte round trip at two baud rates. Close and
   reopen the picker during I/O; disconnect and reopen the COM port in Windows.
3. With a dedicated FIDO test key and a disposable relying party, verify the HID
   report descriptor, CTAPHID_INIT and a user-present assertion. Verify that no
   keyboard or smart-card function has appeared in Android. Never record credentials.
4. Repeat with an outstanding read: physically unplug, then in a separate run stop
   the VM. Confirm Windows regains the handle, there is no silent reattach and a
   subsequent explicit connection works. Check that no network port was created.

Rollback: disconnect before restoring the previous signed host and matching Android
release. No USB filter, driver binding, firewall rule or device share needs removal.
