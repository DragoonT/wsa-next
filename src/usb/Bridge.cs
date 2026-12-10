// SPDX-License-Identifier: MIT
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Principal;

namespace WsaUsb;

// Runs on the WSA-Next dialog's worker thread. No controller executable, shell,
// files containing device lists or IPC for status. Never unwind across the ABI.
internal static class Bridge
{
    const string Lock = @"Local\WSA-Next.USB.Session";
    const string Stop = @"Local\WSA-Next.USB.Disconnect";

    [UnmanagedCallersOnly(EntryPoint = "WsaUsbRun", CallConvs = [typeof(CallConvCdecl)])]
    internal static unsafe int Run(char* action, char* bus, char* vid, char* identity,
        delegate* unmanaged[Cdecl]<nint, char*, void> callback, nint context)
    {
        void Emit(string line)
        {
            if (callback == null) return;
            fixed (char* p = line) callback(context, p);
        }
        try
        {
            return Dispatch(new string(action), bus == null ? "" : new string(bus),
                vid == null ? "" : new string(vid), identity == null ? "" : new string(identity), Emit);
        }
        catch (Exception error)
        {
            Emit("ERROR\t" + Device.Plain(error.Message));
            return 1;
        }
    }

    internal static int Dispatch(string action, string bus, string vidPid, string identity, Action<string> emit)
    {
        switch (action)
        {
            case "list":
                string status;
                try { status = UsbInstall.Find() == null ? "MISSING" : "OK"; }
                catch (Exception ex) when (ex is IOException or InvalidOperationException or InvalidDataException or PlatformNotSupportedException)
                {
                    status = "INCOMPATIBLE\t" + Device.Plain(ex.Message);
                }
                // The list action carries WSA-Next's effective language, not a bus ID.
                var previous = CultureInfo.CurrentUICulture;
                Device[] rows;
                try
                {
                    CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo(bus switch
                    {
                        "zh-cn" or "zh-tw" => "zh-CN", "ja" => "ja-JP", _ => "en-US"
                    });
                    rows = Inventory.List(status == "OK");
                }
                finally { CultureInfo.CurrentUICulture = previous; }
                emit(status);
                foreach (var row in rows)
                    emit($"{row.Bus}\t{row.VidPid}\t{row.State}\t{Device.Plain(row.Label)}\t{row.Identity}");
                return 0;
            case "install-elevated":
                using (var user = WindowsIdentity.GetCurrent())
                    if (!new WindowsPrincipal(user).IsInRole(WindowsBuiltInRole.Administrator))
                        throw new UnauthorizedAccessException("Administrator approval is required.");
                return UsbInstall.Install();
            case "install": return UsbInstall.Install();
            case "uninstall-local": return UsbInstall.Uninstall();
            case "disconnect":
                if (EventWaitHandle.TryOpenExisting(Stop, out var signal))
                    using (signal) signal.Set();
                return 0;
            case "connect":
                using (var guard = new Mutex(false, Lock, out var created))
                {
                    if (!created) throw new IOException("A USB session is already active.");
                    using var stop = new EventWaitHandle(false, EventResetMode.ManualReset, Stop);
                    if (UsbInstall.Find() == null) throw new IOException("Install USB support first.");
                    var target = Device.Select(Inventory.List(true), bus, vidPid, identity);
                    using var guest = new Guest();
                    guest.Preflight(target);
                    if (stop.WaitOne(0)) return 0;
                    using var peer = new Exporter(target, stop);
                    guest.Transfer(target, peer, stop, emit);
                    return 0;
                }
            default: throw new ArgumentException("Unknown USB action.");
        }
    }
}
