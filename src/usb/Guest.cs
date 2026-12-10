// SPDX-License-Identifier: MIT
using System.Security.Cryptography;
using System.Text.RegularExpressions;

namespace WsaUsb;

// Opt-in diagnostic transport for one verified WSA build, not a boot-time root service.
internal sealed class Guest : IDisposable
{
    const string Serial = "127.0.0.1:58526";
    const string Port = "15379";
    const string Vhci = "/sys/devices/platform/vhci_hcd.0";
    readonly string adb = Path.Combine(Payload.Dir, "adb.exe");
    readonly string key = "wsa_fido_" + Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(8));
    string Dir => "/data/local/tmp/" + key;
    string Reverse => "localabstract:" + key;
    bool started, rootRequested, staged, mapped;
    string? detach;

    string Client(params string[] args) => Commands.Run(adb, ["-P", Port, .. args]);
    string Dev(params string[] args) => Client(["-s", Serial, .. args]);
    string Shell(string command) => Dev("shell", command);

    internal static bool MatchHost(string text, Device device)
    {
        int start = text.IndexOf("host_manager={", StringComparison.Ordinal);
        int end = start < 0 ? -1 : text.IndexOf("num_connects=", start, StringComparison.Ordinal);
        if (end < 0) throw new IOException("Android USB Host diagnostics unavailable.");
        var parts = device.VidPid.Split(':');
        var vendor = Convert.ToUInt16(parts[0], 16);
        var product = Convert.ToUInt16(parts[1], 16);
        return Regex.IsMatch(text[start..end],
            $@"name=/dev/bus/usb/\d+/\d+\s+vendor_id={vendor}\s+product_id={product}\b");
    }

    void Reconnect(string uid)
    {
        for (int i = 0; i < 16; i++)
        {
            Commands.LocalOnly(58526);
            Client("connect", Serial);
            var state = Commands.Run(adb, ["-P", Port, "-s", Serial, "get-state"], check: false);
            if (state == "device" && Shell("id -u") == uid)
            {
                if (Shell("getenforce") != "Enforcing") throw new IOException("SELinux must be Enforcing.");
                return;
            }
            Thread.Sleep(500);
        }
        throw new IOException("Check WSA USB debugging authorization and ADB privileges.");
    }

    internal void Preflight(Device target)
    {
        Payload.Verify();
        Commands.LocalOnly(58526);
        if (Commands.Listeners(int.Parse(Port)).Length != 0) throw new IOException("Private ADB port is busy.");
        Client("start-server");
        started = true;
        Commands.LocalOnly(int.Parse(Port));
        Reconnect("2000");
        if (Shell("getprop sys.boot_completed") != "1")
            throw new IOException("Start WSA and wait for Android to finish starting before connecting a USB device.");
        var build = Shell("getprop ro.product.device; getprop ro.build.version.incremental; uname -r; uname -v; pm has-feature android.hardware.usb.host");
        if (!build.Replace("\r","").Split('\n').SequenceEqual(new[] {
            "wsa_x86_64", "202612100949", "6.18.64.1+",
            "#9 SMP PREEMPT_DYNAMIC Mon Dec  7 01:40:42 CET 2026", "true" }))
            throw new IOException("USB requires the verified WSA x64 kernel #9 and Android build 202612100949.");
        if (Dev("reverse", "--list").Length > 0 || MatchHost(Shell("dumpsys usb"), target))
            throw new IOException("An ADB reverse or matching USB device is already active.");
    }

    internal static bool Active(string table, string portAndId)
    {
        var fields = portAndId.Split(' ');
        return Regex.IsMatch(table, $@"(?m)^(?:hs|ss) +0*{fields[0]} +006 +00[12356] +{fields[1]} +");
    }

    void Stage()
    {
        Commands.LocalOnly(58526);
        rootRequested = true;
        Dev("root");
        Thread.Sleep(2000);
        Reconnect("0");
        Shell($"set -e; test ! -e {Vhci}; test \"$(cat /proc/sys/kernel/modules_disabled)\" = 0; " +
            "if grep -Eq '^(usbip_core|vhci_hcd|raw_gadget|dummy_hcd) ' /proc/modules; then exit 1; fi; " +
            $"mkdir -m 700 {Dir}");
        staged = true;
        Dev("push", Path.Combine(Payload.Dir, "attach"),
            Path.Combine(Payload.Dir,"usbip-core.ko"),
            Path.Combine(Payload.Dir,"vhci-hcd.ko"), Dir + "/");
        Shell($"set -e; cd {Dir}; chmod 700 attach; chmod 600 *.ko; " +
              "insmod usbip-core.ko; touch core; insmod vhci-hcd.ko; touch vhci");
    }

    internal static string DetachArgs(string reply, string bus)
    {
        var match = Regex.Match(reply, @"\AATTACHED ([0-9]{1,5}) ([0-9a-f]{8})\z");
        var pair = bus.Split('-');
        var expected = (int.Parse(pair[0]) << 16) | int.Parse(pair[1]);
        if (!match.Success || match.Groups[2].Value != expected.ToString("x8"))
            throw new IOException("The VHCI importer did not confirm the selected device.");
        return match.Groups[1].Value + " " + match.Groups[2].Value;
    }

    internal void Transfer(Device target, Exporter peer, WaitHandle stop, Action<string> emit)
    {
        Stage();
        if (stop.WaitOne(0)) return;
        Commands.LocalOnly(peer.Port);
        Dev("reverse", "--no-rebind", Reverse, "tcp:" + peer.Port);
        mapped = true;
        var reply = Commands.Run(adb, ["-P", Port, "-s", Serial, "shell", "-T",
            $"cd {Dir} && ./attach {key} {target.Bus} {target.VidPid}"], peer.Token, seconds: 32);
        detach = DetachArgs(reply, target.Bus);
        for (int i = 0; ; i++)
        {
            if (stop.WaitOne(300)) return;
            if (peer.Finished || i == 40) throw new IOException("Android did not enumerate the selected device.");
            if (Active(Shell($"cat {Vhci}/status"), detach) && MatchHost(Shell("dumpsys usb"), target)) break;
        }
        if (Shell("getenforce") != "Enforcing") throw new IOException("SELinux status changed.");
        emit("CONNECTED");
        WaitForRelease(stop.WaitOne, () => peer.Finished, DebuggingActive);
    }

    static bool DebuggingActive()
    {
        var endpoints = Commands.Listeners(58526);
        if (endpoints.Length == 0) return false;
        if (endpoints.Length != 1 || !endpoints[0].Address.Equals(System.Net.IPAddress.Loopback))
            throw new IOException("Local-only debugging is required. Verify WSA ADB privileges.");
        return true;
    }

    // VM shutdown closes the ADB stream, unplug ends the exporter.
    internal static void WaitForRelease(Func<int, bool> stopped, Func<bool> exited, Func<bool> checkLocal)
    {
        for (int tick = 0; !stopped(500) && !exited(); tick++)
            if (tick % 10 == 0 && !checkLocal()) return;
    }

    void Cleanup()
    {
        if (detach != null)
            Shell($"cd {Dir} && ./attach detach {detach}");
        if (staged)
            Shell($"set -e; cd {Dir}; " +
                $"if [ -e vhci ]; then n=0; while grep -Eq '^(hs|ss) +[0-9]+ 00[56] ' {Vhci}/status; do " +
                "n=$((n+1)); [ $n -le 35 ] || exit 1; sleep .2; done; rmmod vhci_hcd; fi; " +
                "if [ -e core ]; then rmmod usbip_core; fi; " +
                $"rm -f vhci core attach usbip-core.ko vhci-hcd.ko; cd /; rmdir {Dir}");
    }

    void Restore()
    {
        for (int i = 0; i < 3; i++)
        {
            try
            {
                Commands.LocalOnly(58526);
                Client("connect", Serial);
                Dev("unroot");
                Thread.Sleep(2000);
                Reconnect("2000");
                return;
            }
            catch when (i < 2) { Thread.Sleep(700); }
            catch { throw new IOException("Check WSA now: run adb unroot or restart WSA before continuing."); }
        }
    }

    public void Dispose()
    {
        if (!started) return;
        try
        {
            if (rootRequested)
            {
                // A stopped VM has no live mapping, modules or adbd to restore.
                if (staged && Commands.Listeners(58526).Length == 0) return;
                try
                {
                    try { Cleanup(); }
                    finally { if (mapped) Dev("reverse", "--remove", Reverse); }
                }
                finally { Restore(); }
            }
        }
        finally
        {
            Client("disconnect", Serial);
            if (!Client("devices").Contains('\t')) Client("kill-server");
        }
    }
}
