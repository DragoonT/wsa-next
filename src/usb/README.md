# Local USB devices for WSA-Next (experimental x64 build)

## Connect one device

1. Start WSA and open **Android → USB devices…** (Ctrl+U). You can inspect
   the Windows inventory while Android is stopped, but cannot connect.
2. If prompted, choose **Download and install**. The installer checks the
   upstream usbipd-win 5.3.0 x64 MSI and extracts the verified command-line
   tool and drivers. It does not install the network service, add a firewall
   rule or replace an incompatible installation.
3. Use local-only debugging on a trusted development PC. Close competing
   ADB sessions, refresh, select one device and confirm. Windows temporarily
   loses every interface on that device. Grant USB access only to the
   intended Android app.
4. Once connected, you can close both windows. To return the device to
   Windows, reopen WSA-Next, press Ctrl+U and choose **Disconnect**.
   Disconnect before updating or uninstalling.

**ADB stays root for the entire connection.** The reverse tunnel depends
on the running adbd process. Closing a window does not restore privileges.
There is no idle timeout. Stopping WSA, unplugging the device or losing
the transport ends the session. Reconnecting requires another selection.

**Show unavailable devices** reveals busy or protected entries. Ordinary
keyboards, mice, network adapters, Bluetooth adapters, disks, hubs and
pre-shared devices are blocked. A composite security key may expose both
FIDO HID and an OTP keyboard. An available row means the device passes
the selection policy; Android driver and app support are separate checks.
PINs, touches and account verification stay with the app and user.

## Process and trust boundaries

- The menu and dialog are compiled into WSA-Next.exe. The optional NativeAOT
  DLL runs in that process; it is kept loaded for the process lifetime. The
  dialog calls WsaUsbRun on a worker thread. No separate connection-manager
  CLI, PowerShell script, Python or .NET runtime is needed by users.
  The main window owns the dialog. Browsing does not start the exporter.
- Windows device identity comes from Configuration Manager; labels include
  product, manufacturer and detected functions where available. Names are not
  trusted. The selected PnP identity, bus and VID:PID are checked again before
  elevation and by the exporter before import. Identical clones lacking
  distinct Windows instance IDs cannot be distinguished cryptographically.
- WSA-Next builds a separate, elevated GPL helper, `WsaUsbHost.exe`, from
  [the host project](../usb-export/) and a pinned set of unmodified upstream
  sources. It serves the selected device on an ephemeral IPv4 loopback port.
  A user-scoped pipe supplies the session proof for DEVLIST and IMPORT.
  The stock usbipd service is never a fallback. Do not start it for WSA.
- This version uses private, background ADB Platform Tools for the guest
  transport, including session-long localhost adb root. It checks port 58526,
  starts a private ADB server on port 15379, verifies build and SELinux state,
  loads the two checked modules, creates an abstract reverse mapping and
  passes the socket to VHCI. Success requires VHCI state 006 and a current
  Android USB Host record for the selection. Cleanup targets only this
  session. Use only on a trusted development machine. Killing the process,
  losing the VM or restarting adbd can interrupt cleanup. If that happens,
  verify shell UID 2000, restart WSA if needed, and verify Windows recovered
  the device. Do not force-load modules or turn off SELinux.

## Build and test

1. The Windows build and offline tests do not need a running guest. For
   USB packaging, first build the companion Android tools described in
   `android/tools/usbip/README.md`. Place `attach` and the verified
   `modules/usbip-core.ko` and `modules/vhci-hcd.ko` under that directory.
   The controller accepts only Android 15 x64 build `202612100949` with
   the matching `6.18.64.1+ #9` kernel.
2. Build the standalone host from the WSA-Next root. Supply a local Git
   repository containing the pinned commit. No changes to that repository
   or to an installed copy of usbipd-win are required.

   ```powershell
   git clone --branch v5.3.0 --depth 1 https://github.com/dorssel/usbipd-win.git C:\build\usbipd-win
   .\src\usb-export\build.ps1 -SourceRepo C:\build\usbipd-win -OutputDirectory C:\build\wsa-host
   ```

3. Build from the WSA-Next root. Use the normal Visual Studio C++ and
   Windows SDK dependencies, .NET 9 with NativeAOT, and a trusted x64 ADB
   build containing adb.exe, AdbWinApi.dll and AdbWinUsbApi.dll. Supply
   only components you can distribute. The exporter must be signed **before**
   binding the payload to the DLL. The DLL embeds digests for the helper,
   modules, importer and ADB tools rather than accepting arbitrary PATH entries.

   ```powershell
   .\build.ps1 -UsbHostDirectory C:\build\wsa-host -UsbAdbDirectory C:\build\adb
   # Sign bin\WSA-Next.exe and bin\USB\WsaUsb.dll with the same publisher as WsaUsbHost.exe.
   .\build_msi.ps1 -WithUsb -SignScript C:\build\sign.ps1
   ```

   For local unsigned testing only, add -UsbTestBuild to build.ps1 and use
   -AllowUnsigned instead of -SignScript on build_msi.ps1. An existing C++
   build can use src/usb/publish.ps1 directly. Without these opt-in arguments
   no USB payload is packaged. Ship corresponding sources, notices and
   licenses for the separate GPL components and any redistributed dependencies.

4. Tests: `dotnet run --project src/usb/tests/WsaUsb.Tests.csproj -c Release`.
   Append `-- --inspect` to inspect the Windows list or
   `-- --msi C:\path\usbipd-win_5.3.0_x64.msi` for offline package validation.
   These do not attach devices or install drivers. Test fresh driver install,
   interrupted install, removal, physical unplug and unexpected VM shutdown
   on a disposable Windows image before distribution.

## Rollback

Disconnect first. If this feature installed the driver, use
`WSA-Next.exe usb-uninstall-local` from an elevated Windows session before
removing the optional payload; it checks ownership and refuses a stock
installation. Do not uninstall the whole WSA environment to remove USB.
For a source rollback revert the UI patch, then the guest patch.
