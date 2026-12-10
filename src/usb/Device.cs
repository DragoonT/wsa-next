// SPDX-License-Identifier: MIT
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using Microsoft.Win32;
using System.Text.RegularExpressions;

namespace WsaUsb;

internal sealed record Device(string Bus, string VidPid, string State, string Label, string Identity)
{
    internal static string Plain(string value) =>
        Regex.Replace(value, @"[\p{Cc}\p{Cf}\p{Zl}\p{Zp}]+", " ").Trim();

    internal static Device Select(IEnumerable<Device> rows, string bus, string vidPid, string identity)
    {
        var matches = rows.Where(x => x.Bus == bus).ToArray();
        if (matches.Length != 1 || matches[0].VidPid != vidPid || matches[0].Identity != identity ||
            matches[0].State != "available")
            throw new InvalidOperationException("The USB device changed or is busy. Refresh the list and select it again.");
        return matches[0];
    }

    internal static string Id(string instance) =>
        Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(instance.ToUpperInvariant())));
}

internal static partial class Pnp
{
    internal static string? BusId(string location)
    {
        var match = Regex.Match(location, @"\APort_#([0-9]{4})\.Hub_#([0-9]{4})\z", RegexOptions.IgnoreCase);
        if (!match.Success) return null;
        var bus = int.Parse(match.Groups[2].Value);
        var port = int.Parse(match.Groups[1].Value);
        return bus is > 0 and <= 99 && port is > 0 and <= 99 ? $"{bus}-{port}" : null;
    }

    // Read the same PnP location and assignment data as usbipd. No process,
    // driver start, binding or device open is needed for the picker.
    internal static Device? Candidate(string instance)
    {
        var id = Regex.Match(instance, @"\AUSB\\VID_([0-9A-F]{4})&PID_([0-9A-F]{4})\\.+\z",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        if (!id.Success || CM_Locate_DevNodeW(out var node, instance, 0) != 0) return null;
        var bus = BusId(Property(node, 14)); // CM_DRP_LOCATION_INFORMATION
        if (bus is null) return null;
        var vidPid = (id.Groups[1].Value + ":" + id.Groups[2].Value).ToLowerInvariant();
        var state = Safe(instance) ? "available" : "blocked";
        string reason = state == "blocked" ? Inventory.Text("Protected device", "受保护设备", "保護対象") : "";
        using var assigned = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\usbipd-win\Devices");
        if (assigned == null) return null;
        foreach (var name in assigned.GetSubKeyNames())
        {
            using var k = assigned.OpenSubKey(name);
            if (k == null || !instance.Equals(k.GetValue("InstanceId") as string, StringComparison.OrdinalIgnoreCase))
                continue;
            using var active = k.OpenSubKey("Attached");
            state = active == null ? "blocked" : "busy";
            reason = Inventory.Text("Already shared", "已由其他配置共享", "共有済み");
            break;
        }
        return new(bus, vidPid, state, reason, Device.Id(instance));
    }
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
    static extern uint CM_Locate_DevNodeW(out uint node, string instance, uint flags);
    [DllImport("cfgmgr32.dll")]
    static extern uint CM_Get_Child(out uint child, uint parent, uint flags);
    [DllImport("cfgmgr32.dll")]
    static extern uint CM_Get_Sibling(out uint sibling, uint node, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
    static extern uint CM_Get_DevNode_Registry_PropertyW(uint node, uint property, out uint type,
        [Out] byte[] data, ref uint size, uint flags);

    static string Property(uint node, uint index)
    {
        var data = new byte[16384];
        uint size = (uint)data.Length;
        uint rc = CM_Get_DevNode_Registry_PropertyW(node, index, out _, data, ref size, 0);
        if (rc == 0x25) return ""; // CR_NO_SUCH_VALUE
        if (rc != 0) throw new IOException("Cannot inspect USB functions.");
        return Encoding.Unicode.GetString(data, 0, (int)size).TrimEnd('\0');
    }

    static IEnumerable<uint> Tree(uint root)
    {
        yield return root;
        var status = CM_Get_Child(out uint child, root, 0);
        while (status == 0)
        {
            foreach (var item in Tree(child)) yield return item;
            status = CM_Get_Sibling(out child, child, 0);
        }
        if (status != 0x0d) throw new IOException("USB device tree changed.");
    }

    internal static bool Safe(string instance)
    {
        if (CM_Locate_DevNodeW(out var root, instance, 0) != 0) return false;
        try
        {
            bool keyboard = false, fido = false;
            foreach (var node in Tree(root))
            {
                var kind = Property(node, 8).ToUpperInvariant();
                var service = Property(node, 5).ToUpperInvariant();
                if (kind is "DISKDRIVE" or "VOLUME" or "NET" or "MOUSE" or "BLUETOOTH" or "SCSIADAPTER"
                    || service is "USBSTOR" or "UASPSTOR" or "USBHUB" or "USBHUB3" or "MOUHID" or "BTHUSB" or "VBOXUSB")
                    return false;
                keyboard |= kind == "KEYBOARD" || service == "KBDHID";
                fido |= Property(node, 2).Contains("HID_DEVICE_UP:F1D0_U:0001", StringComparison.OrdinalIgnoreCase);
            }
            return !keyboard || fido;
        }
        catch (IOException) { return false; }
    }
}
