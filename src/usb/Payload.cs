// SPDX-License-Identifier: MIT
using System.Security.Cryptography;

namespace WsaUsb;

// Embed the expected payload in the controller before signing. A file next
// to a portable build is not automatically trusted for elevation or insmod.
internal static class Payload
{
    internal static string Dir => Path.Combine(Path.GetDirectoryName(Environment.ProcessPath!)!, "USB");

    internal static void Verify()
    {
        using var manifest = typeof(Payload).Assembly.GetManifestResourceStream("usb.payload")
            ?? throw new IOException("Rebuild the USB bundle with publish.ps1 before connecting.");
        using var reader = new StreamReader(manifest);
        foreach (string name in new[] { "WsaUsbHost.exe", "usbip-core.ko", "vhci-hcd.ko", "attach",
            "adb.exe", "AdbWinApi.dll", "AdbWinUsbApi.dll" })
        {
            using var file = File.OpenRead(Path.Combine(Dir, name));
            if (!string.Equals(reader.ReadLine(), Convert.ToHexString(SHA256.HashData(file)), StringComparison.Ordinal))
                throw new IOException("Unverified USB component: " + name);
        }
    }
}
