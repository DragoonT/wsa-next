// SPDX-License-Identifier: GPL-3.0-only

using System.Security.Cryptography;
using System.Text;
using Microsoft.Win32;
using Windows.Win32;
using Usbipd.Automation;

namespace Usbipd;

// Pinned Drivers/x64/VBoxUSB.inf: stub identity used by WindowsDevice.
sealed class DriverDetails
{
    public static readonly DriverDetails Instance = new();
    public VidPid VidPid { get; } = new(0x80ee, 0xcafe);
}

sealed record UsbDevice(string InstanceId, BusId? BusId)
{
    public string? StubInstanceId => null;
}

// Identity binds the user's selection to a Windows PnP instance, not merely a model on a port.
sealed record WsaTarget(BusId Bus, VidPid Hardware, string Identity)
{
    public static WsaTarget? Parse(string[] args)
    {
        if (args.Length != 3)
        {
            return null;
        }
        var fields = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var arg in args)
        {
            var parts = arg.Split('=', 2);
            if (parts.Length != 2 || !fields.TryAdd(parts[0], parts[1]))
            {
                return null;
            }
        }
        if (!fields.TryGetValue("Wsa:BusId", out var source) || !BusId.TryParse(source, out var bus)
            || bus.IsIncompatibleHub || source != bus.ToString()
            || !fields.TryGetValue("Wsa:VidPid", out var vidPid) || vidPid.Length != 9
            || !VidPid.TryParse(vidPid, out var hardware) || hardware.Vid == 0
            || !fields.TryGetValue("Wsa:Identity", out var identity)
            || identity.Length != 64 || !identity.All(char.IsAsciiHexDigitLower))
        {
            return null;
        }
        return new(bus, hardware, identity);
    }

    internal bool Matches(UsbDevice device)
        => device.BusId == Bus && VidPid.TryParseId(device.InstanceId.ToUpperInvariant(), out var id) && id == Hardware
            && Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(device.InstanceId.ToUpperInvariant()))) == Identity;

    static bool IsBound(string instance)
    {
        using var devices = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\usbipd-win\Devices")
            ?? throw new InvalidOperationException("Missing USB/IP installation.");
        foreach (var key in devices.GetSubKeyNames())
        {
            using var device = devices.OpenSubKey(key);
            if (device?.GetValue("InstanceId") is not string id ||
                string.Equals(id, instance, StringComparison.OrdinalIgnoreCase))
                return true;
        }
        return false;
    }

    // Never enumerate persisted shares as candidates. Recheck before the PnP transition.
    public UsbDevice Resolve()
    {
        var selected = WindowsDevice.GetAll(PInvoke.GUID_DEVINTERFACE_USB_HUB)
            .SelectMany(hub => hub.Children)
            .Where(d => !d.IsStub && !d.IsHub && !d.HasVBoxDriver)
            .Select(d => new UsbDevice(d.InstanceId, d.BusId))
            .Single(Matches);
        if (IsBound(selected.InstanceId))
            throw new InvalidOperationException("Device is already shared.");
        return selected;
    }

    public bool CheckBeforeClaim(UsbDevice selected, WindowsDevice current, ExportedDevice descriptor)
        => current.InstanceId == selected.InstanceId && current.BusId == Bus
            && !current.IsHub && !current.IsStub && !current.HasVBoxDriver
            && descriptor.BusId == Bus && descriptor.VendorId == Hardware.Vid && descriptor.ProductId == Hardware.Pid
            && descriptor.DeviceClass != 9 && !descriptor.Interfaces.Any(i => i.Item1 == 9)
            && Resolve().InstanceId == selected.InstanceId;
}
