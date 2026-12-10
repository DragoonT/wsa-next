// SPDX-License-Identifier: MIT
using Microsoft.Win32;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Text.RegularExpressions;

namespace WsaUsb;

// The upstream MSI starts a wildcard server and opens its firewall rule. Never execute it.
// Read its embedded cabinet as data, then stage only the signed x64 CLI and driver package.
internal static class UsbInstall
{
    const string Url = "https://github.com/dorssel/usbipd-win/releases/download/v5.3.0/usbipd-win_5.3.0_x64.msi";
    const string Package = "1C984914AEC944DE19B64EFF232421439629699F8138E3DDC29301175BC6D938";
    const string Key = @"SOFTWARE\usbipd-win";
    const string Services = @"SYSTEM\CurrentControlSet\Services\";
    const string Owner = "WsaNextLocalDriver530";
    static readonly string Pf = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
    static readonly string Home = Path.Combine(Pf, "usbipd-win");
    static readonly string Exe = Path.Combine(Home, "usbipd.exe");
    static readonly string Monitor = Path.Combine(Home, @"Drivers\VBoxUSBMon.sys");
    static readonly (string Name, string Digest)[] Payload =
    [
        ("usbipd.exe", "78FD94CA4125DB7407C77BD7B985971A1AC95705A331401976F748770035325B"),
        (@"Drivers\VBoxUSB.inf", "CDA864AC82FFF516F208CA18967C876069F41947CAF6E7AA94B7D0BFE1B1CB0D"),
        (@"Drivers\VBoxUSB.sys", "06CEE818949D6DCE18E6EC291B8AC521A5F0C168C792BE8EACD7A8AE99D8FDF9"),
        (@"Drivers\VBoxUSB.cat", "021ADDB8C696FB291A93B3E398CF1F7D3F9D9A4E7CF669360D3D7E1F00C08299"),
        (@"Drivers\VBoxUSBMon.sys", "FFCAD560AC7714460248631AA17238F4D2AD9FD5AED87531B93DAB410D23FD87")
    ];

    static bool Admin
    {
        get
        {
            using var user = WindowsIdentity.GetCurrent();
            return new WindowsPrincipal(user).IsInRole(WindowsBuiltInRole.Administrator);
        }
    }

    static Mutex Maintenance()
    {
        // Same singleton as both the upstream and restricted exporter.
        var guard = new Mutex(false, @"Global\usbipd-{A8256F62-728F-49B0-82BB-E5E48F83D28F}", out bool created);
        if (created) return guard;
        guard.Dispose();
        throw new IOException("Close the USB session or other usbipd process before changing drivers.");
    }
    static bool Exists(string key) { using var k = Registry.LocalMachine.OpenSubKey(key); return k != null; }
    static bool OurMonitor()
    {
        using var k = Registry.LocalMachine.OpenSubKey(Services + "VBoxUSBMon");
        var image = k?.GetValue("ImagePath") as string;
        return (string.Equals(image, @"\??\" + Monitor, StringComparison.OrdinalIgnoreCase) ||
                string.Equals(image, Monitor, StringComparison.OrdinalIgnoreCase)) &&
               k?.GetValue("Type") is 1;
    }

    static void CheckFile(string path, string digest)
    {
        using var stream = File.OpenRead(path);
        if (!SHA256.HashData(stream).AsSpan().SequenceEqual(Convert.FromHexString(digest)))
            throw new InvalidDataException($"Unexpected usbipd-win 5.3.0 x64 file: {Path.GetFileName(path)}.");
    }

    internal static void VerifyPayload(string folder)
    {
        foreach (var (name, digest) in Payload) CheckFile(Path.Combine(folder, name), digest);
        Trust(Path.Combine(folder, "usbipd.exe"));
    }

    internal static string? Find()
    {
        if (RuntimeInformation.OSArchitecture != Architecture.X64 || !Environment.Is64BitProcess)
            throw new PlatformNotSupportedException("USB passthrough requires Windows x64.");
        using var key = Registry.LocalMachine.OpenSubKey(Key);
        if (key == null && !Directory.Exists(Home) && !Exists(Services + "usbipd") &&
            !Exists(Services + "VBoxUSBMon") && !Exists(Services + "VBoxUSB")) return null;
        if (key?.GetValue("Version") as string != "5.3.0" ||
            !string.Equals((key.GetValue("APPLICATIONFOLDER") as string)?.TrimEnd('\\'), Home, StringComparison.OrdinalIgnoreCase) ||
            !OurMonitor() || !Exists(Key + @"\Devices") || !Exists(Key + @"\Policy"))
            throw new InvalidOperationException("Existing usbipd-win or VirtualBox installation is incompatible. No changes made.");
        VerifyPayload(Home);
        return Exe;
    }

    static int Run(string file, bool elevate, params string[] args)
    {
        var start = new ProcessStartInfo(file) { UseShellExecute = elevate, CreateNoWindow = true,
            WorkingDirectory = Path.GetDirectoryName(file)!, Verb = elevate ? "runas" : "",
            WindowStyle = ProcessWindowStyle.Hidden, RedirectStandardOutput = !elevate, RedirectStandardError = !elevate };
        foreach (var arg in args) start.ArgumentList.Add(arg);
        using var child = Process.Start(start) ?? throw new IOException("Cannot start " + Path.GetFileName(file));
        if (!elevate) { child.BeginOutputReadLine(); child.BeginErrorReadLine(); }
        child.WaitForExit();
        if (child.ExitCode != 0)
            throw new IOException($"{Path.GetFileName(file)} {args[0]} failed ({child.ExitCode}).");
        return 0;
    }

    static void Confirm(string message)
    {
        if (MessageBoxW(0, message, "WSA-Next  |  USB passthrough", 0x124) != 6)
            throw new OperationCanceledException("Cancelled.");
    }

    internal static int Install()
    {
        if (Find() != null) return 0;
        if (!Admin) return Run(Environment.ProcessPath!, true, "usb-install-elevated");
        Confirm("Download usbipd-win 5.3.0 from GitHub and install its verified command-line tool and USB drivers? " +
            "This does not install the network server or change the firewall.");
        var stage = Path.Combine(Pf, "WSA-USB-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(stage);
        try
        {
            var msi = Path.Combine(stage, "package.msi");
            using (var http = new HttpClient { Timeout = TimeSpan.FromMinutes(2), MaxResponseContentBufferSize = 5_000_000 })
                File.WriteAllBytes(msi, http.GetByteArrayAsync(Url).GetAwaiter().GetResult());
            string folder = Extract(msi, stage);
            using var maintenance = Maintenance();
            if (Find() != null) return 0;
            Directory.Move(folder, Home);
            Register();
            return 0;
        }
        finally { Directory.Delete(stage, true); }
    }

    // Read the pinned MSI's cab1.cab stream. No MSI custom action, service, or firewall table is executed.
    internal static string Extract(string msi, string stage)
    {
        CheckFile(msi, Package);
        Trust(msi);
        string cab = Path.Combine(stage, "payload.cab");
        string raw = Directory.CreateDirectory(Path.Combine(stage, "cab")).FullName;
        string folder = Directory.CreateDirectory(Path.Combine(stage, "verified")).FullName;
        Directory.CreateDirectory(Path.Combine(folder, "Drivers"));
        uint db = 0, view = 0, rec = 0;
        try
        {
            Check(MsiOpenDatabaseW(msi, 0, out db));
            Check(MsiDatabaseOpenViewW(db, "SELECT `Data` FROM `_Streams` WHERE `Name` = 'cab1.cab'", out view));
            Check(MsiViewExecute(view, 0));
            Check(MsiViewFetch(view, out rec));
            using var file = new FileStream(cab, FileMode.CreateNew);
            var block = new byte[65536];
            while (true)
            {
                uint count = (uint)block.Length;
                Check(MsiRecordReadStream(rec, 1, block, ref count));
                if (count == 0) break;
                file.Write(block, 0, (int)count);
            }
        }
        finally
        {
            if (rec != 0) MsiCloseHandle(rec);
            if (view != 0) MsiCloseHandle(view);
            if (db != 0) MsiCloseHandle(db);
        }
        Run(Path.Combine(Environment.SystemDirectory, "expand.exe"), false, cab, "-F:*", raw);
        foreach (var name in Payload.Select(p => p.Name).Concat(["COPYING.md", "usb.ids"]))
            File.Move(Path.Combine(raw, Path.GetFileName(name)), Path.Combine(folder, name));
        VerifyPayload(folder);
        return folder;
    }

    static void Check(uint result) { if (result != 0) throw new Win32Exception((int)result); }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int MessageBoxW(nint owner, string text, string caption, uint type);
    [DllImport("msi.dll", CharSet = CharSet.Unicode)]
    static extern uint MsiOpenDatabaseW(string path, nint mode, out uint db);
    [DllImport("msi.dll", CharSet = CharSet.Unicode)]
    static extern uint MsiDatabaseOpenViewW(uint db, string query, out uint view);
    [DllImport("msi.dll")] static extern uint MsiViewExecute(uint view, uint param);
    [DllImport("msi.dll")] static extern uint MsiViewFetch(uint view, out uint rec);
    [DllImport("msi.dll")] static extern uint MsiRecordReadStream(uint record, uint field, [Out] byte[] data, ref uint length);
    [DllImport("msi.dll")] static extern uint MsiCloseHandle(uint handle);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct FileInfoW { public int Size; public string Path; public nint Handle, Subject; }

    [StructLayout(LayoutKind.Sequential)]
    struct TrustData
    {
        public int Size;
        public nint Callback, Client;
        public uint UI, Revoke, Choice;
        public nint File;
        public uint Action;
        public nint State, Url;
        public uint Flags, Context;
        public nint SignatureSettings;
    }

    [DllImport("wintrust.dll", ExactSpelling = true)]
    static extern int WinVerifyTrust(nint window, ref Guid action, ref TrustData data);

    // Pin the exact official release above and check its timestamped Authenticode chain.
    internal static void Trust(string path)
    {
        var action = new Guid("00AAC56B-CD44-11D0-8CC2-00C04FC295EE");
        var file = new FileInfoW { Size = Marshal.SizeOf<FileInfoW>(), Path = path };
        var data = new TrustData { Size = Marshal.SizeOf<TrustData>(), UI = 2, Choice = 1,
            File = Marshal.AllocHGlobal(file.Size) };
        Marshal.StructureToPtr(file, data.File, false);
        try
        {
            int result = WinVerifyTrust(-1, ref action, ref data);
            if (result != 0) throw new InvalidDataException($"Authenticode verification failed for {Path.GetFileName(path)} (0x{result:X8}).");
        }
        finally { Marshal.DestroyStructure<FileInfoW>(data.File); Marshal.FreeHGlobal(data.File); }
    }

    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool SetupCopyOEMInfW(string inf, string? media, uint mediaType, uint style,
        StringBuilder destination, int length, nint required, nint component);
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool SetupUninstallOEMInfW(string inf, uint flags, nint reserved);

    // The same SetupAPI registration as upstream's install_driver, except never
    // adopt an existing INF. Retain the assigned OEM name for a non-forced rollback.
    static void Register()
    {
        string? oem = null;
        bool createdKey = false, createdMonitor = false;
        try
        {
            if (Exists(Key) || Exists(Services + "VBoxUSBMon") || Exists(Services + "usbipd"))
                throw new InvalidOperationException("Another installation appeared. Aborting.");
            using var key = Registry.LocalMachine.CreateSubKey(Key);
            key.SetValue(Owner, 1);
            createdKey = true;
            key.SetValue("APPLICATIONFOLDER", Home + "\\");
            key.SetValue("Version", "5.3.0");
            key.CreateSubKey("Devices").Dispose();
            key.CreateSubKey("Policy").Dispose();

            var destination = new StringBuilder(1024);
            if (!SetupCopyOEMInfW(Path.Combine(Home, @"Drivers\VBoxUSB.inf"), null,
                1 /* SPOST_PATH */, 8 /* SP_COPY_NOOVERWRITE */, destination, destination.Capacity, 0, 0))
                throw new Win32Exception(Marshal.GetLastWin32Error());
            oem = Path.GetFileName(destination.ToString());
            key.SetValue("WsaOemInf", oem);
            Run(Exe, false, "installer", "install_monitor");
            createdMonitor = true;
            if (Find() == null) throw new IOException("Incomplete USB driver installation.");
        }
        catch
        {
            Remove(createdKey, createdMonitor, oem);
            throw;
        }
    }

    internal static int Uninstall()
    {
        if (!Admin) return Run(Environment.ProcessPath!, true, "usb-uninstall-local");
        using var maintenance = Maintenance();
        using var key = Registry.LocalMachine.OpenSubKey(Key);
        if (key?.GetValue(Owner) is not 1 || Exists(Services + "usbipd"))
            throw new InvalidOperationException("Not a local WSA-Next driver installation. Nothing removed.");
        VerifyPayload(Home);
        Confirm("Remove the local USB drivers installed by WSA-Next? Disconnect USB passthrough first.");
        Remove(true, Exists(Services + "VBoxUSBMon"), key.GetValue("WsaOemInf") as string);
        return 0;
    }

    static void Remove(bool createdKey, bool createdMonitor, string? oem)
    {
        if (createdKey)
        {
            using var key = Registry.LocalMachine.OpenSubKey(Key);
            if (key?.GetValue(Owner) is not 1 || Exists(Services + "usbipd") ||
                key.GetSubKeyNames().Except(["Policy", "Devices"], StringComparer.OrdinalIgnoreCase).Any())
                throw new IOException("Driver registration changed. Not removing it.");
            foreach (var name in new[] { "Devices", "Policy" })
            {
                using var sub = key.OpenSubKey(name);
                if (sub is { SubKeyCount: > 0 } or { ValueCount: > 0 })
                    throw new IOException("Remove USB sharing and policy entries before uninstalling.");
            }
        }
        if (createdMonitor)
        {
            if (!OurMonitor()) throw new IOException("USB monitor registration changed.");
            var sc = Path.Combine(Environment.SystemDirectory, "sc.exe");
            var query = new ProcessStartInfo(sc, "query VBoxUSBMon")
                { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true };
            using var p = Process.Start(query) ?? throw new IOException("Cannot query USB monitor.");
            var status = p.StandardOutput.ReadToEnd();
            p.WaitForExit();
            if (p.ExitCode != 0 || !Regex.IsMatch(status, @"(?m)^\s*STATE\s*:\s*1\s+STOPPED\b"))
                throw new IOException("USB monitor must be stopped before removal.");
        }
        if (oem != null)
        {
            if (!Regex.IsMatch(oem, @"\Aoem[0-9]+\.inf\z", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant))
                throw new IOException("Unexpected OEM driver name.");
            var inf = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "INF", oem);
            if (File.Exists(inf))
            {
                CheckFile(inf, Payload[1].Digest);
                if (!SetupUninstallOEMInfW(oem, 0, 0)) throw new Win32Exception(Marshal.GetLastWin32Error());
            }
        }
        if (createdMonitor) Run(Path.Combine(Environment.SystemDirectory, "sc.exe"), false, "delete", "VBoxUSBMon");
        if (createdKey)
        {
            foreach (var name in new[] { "Devices", "Policy" })
                Registry.LocalMachine.DeleteSubKey(Key + "\\" + name, false);
            Registry.LocalMachine.DeleteSubKey(Key);
        }
        foreach (var name in Payload.Select(p => p.Name).Concat(["COPYING.md", "usb.ids"]))
            File.Delete(Path.Combine(Home, name));
        Directory.Delete(Path.Combine(Home, "Drivers"));
        Directory.Delete(Home);
    }
}
