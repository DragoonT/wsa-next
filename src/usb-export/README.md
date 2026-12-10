# WSA USB export helper

The USB dialog starts **WsaUsbHost.exe** for one elevated session. The helper
is a separate GPL-3.0-only Windows executable. It never launches the usbipd
network service or writes a persistent device binding. The driver's signed
installation remains a separate prerequisite.

## Build and test

From the WSA-Next checkout, use PowerShell 7, Git, the .NET 9 SDK, the
Windows SDK and Visual Studio C++ x64 build tools with Native AOT support:

```powershell
git clone --branch v5.3.0 --depth 1 https://github.com/dorssel/usbipd-win.git ..\usbipd-win
.\src\usb-export\build.ps1 -SourceRepo ..\usbipd-win -OutputDirectory .\bin\USB -Test
```

The script reads commit `aa3db8b82c4cb5071fd31bc54211606c70886912`
via Git archive, never the dependency's working files. The project compiles
selected unmodified driver, USB/IP and endpoint sources. It excludes the
upstream service, CLI, installer, registry writer and packet capture. Build
outputs are `WsaUsbHost.exe` and `WsaUsbHost-COPYING.md`. The offline tests
use a synthetic PnP identity and loopback sockets without touching devices.
They cover malformed selections, identity substitution, request ordering,
bus padding, the listening address, session proof rejection and cancellation
on controller loss or unexpected control data.

## Session and recovery

The helper requires the exact bus ID, VID:PID and a digest of the canonical
Windows instance ID. It refuses an existing server, a missing or ambiguous
target, hubs, stubs, forced drivers and persistent shares. The controller
checks the packaged helper before elevation. A local same-user pipe carries
a fresh proof and ephemeral IPv4 loopback port. Both DEVLIST and IMPORT
must present the proof, in that order. The listener closes at import. Only
one descriptor is offered, and its path omits the Windows instance ID.
The endpoint pump uses no packet capture or log sink.

The controller holds the duplex control pipe open even when the picker
is closed. It sends no data. A closed pipe, unexpected input or a lost
controller cancels the session. Connection setup is time-limited (20 seconds
for the control handshake, then 60 seconds for discovery and import, with
a six-second proof deadline per connection). After the device is claimed
and unplug notifications are registered there is no elapsed-time limit.
The session ends on disconnect, transport loss or physical removal.

Disconnect from the dialog before removing the optional payload. The helper
releases its temporary monitor filter even if the claim fails. On release
it attempts to restart the claimed device and stops the monitor only if it
started it and no active dependent service needs it. If the device does not
return after a failed driver transition, let the helper exit and reconnect
the device physically. No firewall or network-service changes are required.

## License and distribution

This directory is GPL-3.0-only. WsaImport adapts ConnectedClient and
WsaServer adapts privilege setup from Server in usbipd-win v5.3.0
(Frans van Dorsselaer and Microsoft Corporation, as credited in source).
The WSA-specific changes replace general sharing with a single temporary
loopback session. The helper uses the [upstream license](https://github.com/dorssel/usbipd-win/blob/v5.3.0/COPYING.md).
When distributing the executable, include its license and make the complete
corresponding source available, including this directory, the pinned
dependency sources and build scripts, under GPLv3. Do not label this binary
as an official usbipd-win release or as part of the MIT-licensed GUI.
