// SPDX-License-Identifier: MIT
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

namespace WsaUsb;

// This is the Windows inventory, not a list of things an exporter is willing to share.
// A physical composite device has one row. Its interfaces are descriptions, not targets.
internal static class Inventory
{
    internal static string Text(string en, string zh, string ja) =>
        CultureInfo.CurrentUICulture.TwoLetterISOLanguageName switch { "zh" => zh, "ja" => ja, _ => en };

    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
    static extern uint CM_Get_Device_ID_List_SizeW(out uint length, string filter, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
    static extern uint CM_Get_Device_ID_ListW(string filter, [Out] char[] data, uint length, uint flags);

    static string[] Instances()
    {
        const uint flags = 0x101; // ENUMERATOR | PRESENT
        for (int i = 0; i < 3; ++i)
        {
            if (CM_Get_Device_ID_List_SizeW(out var length, "USB", flags) != 0) break;
            var buffer = new char[length];
            uint rc = CM_Get_Device_ID_ListW("USB", buffer, length, flags);
            if (rc == 0x1a) continue; // A new device arrived between calls.
            if (rc != 0) break;
            return new string(buffer).Split('\0', StringSplitOptions.RemoveEmptyEntries);
        }
        throw new IOException(Text("Cannot enumerate USB devices.", "无法枚举 USB 设备。", "USB デバイスを列挙できません。"));
    }

    // Use the installed usb.ids for display only. Never use catalogue names for access decisions.
    static Dictionary<string, string> Catalogue()
    {
        var names = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        string path = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),
            "usbipd-win", "usb.ids");
        try
        {
            string? vendor = null;
            foreach (string line in File.ReadLines(path))
            {
                if (line.Length < 7 || line[0] == '#') continue;
                bool product = line[0] == '\t';
                int start = product ? 1 : 0;
                if (line[start + 4] != ' ' || !ushort.TryParse(line.AsSpan(start, 4),
                    NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture, out _)) continue;
                string id = line.Substring(start, 4);
                if (!product) vendor = id;
                if (vendor != null) names[product ? vendor + ":" + id : id] = line[(start + 5)..].Trim();
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
        return names;
    }

    internal static Device[] List(bool installed)
    {
        var names = Catalogue();
        var rows = new List<Device>();
        int rootIndex = 0;
        foreach (var path in Instances().Order(StringComparer.OrdinalIgnoreCase))
        {
            var instance = path.ToUpperInvariant();
            string part = instance.Split('\\')[1];
            if (part.Contains("&MI_", StringComparison.Ordinal)) continue;
            var id = Regex.Match(part, @"^VID_([0-9A-F]{4})&PID_([0-9A-F]{4})");
            var code = id.Success ? (id.Groups[1].Value + ":" + id.Groups[2].Value).ToLowerInvariant() : "0000:0000";
            try
            {
                var label = Pnp.Describe(instance, code, names);
                if (label == null) continue; // Unplugged after the snapshot.
                if (part.StartsWith("ROOT_HUB", StringComparison.Ordinal)) label += $" #{++rootIndex}";
                var candidate = installed ? Pnp.Candidate(instance) : null;
                rows.Add(candidate == null
                    ? new Device("-", code, "blocked", label, Device.Id(instance))
                    : candidate with { Label = candidate.Label == "" ? label : label + " · " + candidate.Label });
            }
            catch (IOException)
            {
                // A function may disappear during a composite-device reset.
                rows.Add(new("-", code, "blocked", Text("USB device", "USB 设备", "USB デバイス"), Device.Id(instance)));
            }
        }
        return rows.OrderBy(x => x.State != "available").ThenBy(x => x.Bus == "-")
            .ThenBy(x => x.Label).ThenBy(x => x.Bus).ToArray();
    }
}

internal static partial class Pnp
{
    [StructLayout(LayoutKind.Sequential)]
    struct Key { public Guid Format; public uint Id; }

    [DllImport("cfgmgr32.dll")]
    static extern uint CM_Get_DevNode_PropertyW(uint node, ref Key key, out uint type,
        [Out] byte[] data, ref uint size, uint flags);

    static string Product(uint node)
    {
        // DEVPKEY_Device_BusReportedDeviceDesc is the product name, unlike the generic driver name.
        var key = new Key { Format = new Guid("540b947e-8b40-45bc-a8a2-6a0b894cbda2"), Id = 4 };
        byte[] data = new byte[2048];
        uint size = (uint)data.Length;
        return CM_Get_DevNode_PropertyW(node, ref key, out var type, data, ref size, 0) == 0 && type == 18
            ? Device.Plain(Encoding.Unicode.GetString(data, 0, (int)size)) : "";
    }

    static string T(string en, string zh, string ja) => Inventory.Text(en, zh, ja);

    // A Bluetooth radio or hub has independent devices below it, even inside a composite.
    static IEnumerable<uint> Interfaces(uint root)
    {
        yield return root;
        if (Property(root, 5).ToUpperInvariant() is "BTHUSB" or "USBHUB" or "USBHUB3" ||
            Property(root, 8).Equals("Bluetooth", StringComparison.OrdinalIgnoreCase)) yield break;
        uint rc = CM_Get_Child(out uint child, root, 0);
        while (rc == 0)
        {
            foreach (var part in Interfaces(child)) yield return part;
            rc = CM_Get_Sibling(out child, child, 0);
        }
    }

    static IEnumerable<string> Functions(uint root)
    {
        foreach (uint node in Interfaces(root))
        {
            string kind = Property(node, 8).ToUpperInvariant();
            string service = Property(node, 5).ToUpperInvariant();
            string ids = Property(node, 3).ToUpperInvariant();
            if (service is "USBHUB" or "USBHUB3" || ids.Contains(@"USB\CLASS_09"))
            {
                yield return T("Hub", "集线器", "ハブ");
                yield break; // A hub's children are independent physical devices.
            }
            string hardware = Property(node, 2).ToUpperInvariant();
            if (hardware.Contains("HID_DEVICE_UP:F1D0_U:0001")) yield return "FIDO";
            if (hardware.Contains("HID_DEVICE_UP:0001_U:0005") || hardware.Contains("HID_DEVICE_UP:0001_U:0004"))
                yield return T("Controller", "游戏手柄", "コントローラー");
            if (kind == "KEYBOARD" || service == "KBDHID") yield return T("Keyboard", "键盘", "キーボード");
            if (kind == "MOUSE" || service == "MOUHID") yield return T("Mouse", "鼠标", "マウス");
            if (kind == "SMARTCARDREADER" || ids.Contains(@"USB\CLASS_0B"))
                yield return ids.Contains(@"USB\CLASS_0B") ? "CCID" : T("Smart card", "智能卡", "スマートカード");
            if (kind is "DISKDRIVE" or "SCSIADAPTER" || service is "UASPSTOR" or "USBSTOR" || ids.Contains(@"USB\CLASS_08"))
                yield return T("Storage", "存储", "ストレージ");
            if (kind == "NET" || ids.Contains(@"USB\CLASS_0A")) yield return T("Network", "网卡", "ネットワーク");
            if (service == "BTHUSB" || kind == "BLUETOOTH") yield return "Bluetooth";
            if (kind == "CAMERA" || ids.Contains(@"USB\CLASS_0E")) yield return T("Camera", "摄像头", "カメラ");
            if (kind == "MEDIA" || ids.Contains(@"USB\CLASS_01")) yield return T("Audio", "音频", "オーディオ");
            if (kind == "DISPLAY") yield return T("Display", "显示", "ディスプレイ");
            if (kind == "PRINTER" || service == "USBPRINT") yield return T("Printer", "打印机", "プリンター");
            if (kind == "PORTS") yield return T("Serial", "串口", "シリアル");
            if (kind == "WPD") yield return "MTP";
            if (kind == "HIDCLASS") yield return "HID";
        }
    }

    internal static string? Describe(string instance, string code, Dictionary<string, string> names)
    {
        if (CM_Locate_DevNodeW(out var node, instance, 0) != 0) return null;
        if (instance.StartsWith(@"USB\ROOT_HUB", StringComparison.Ordinal))
            return T("USB root hub", "USB 根集线器", "USB ルートハブ");
        var labels = Functions(node).Distinct().ToList();
        if (labels.Contains("FIDO") || labels.Contains(T("Keyboard", "键盘", "キーボード")) ||
            labels.Contains(T("Mouse", "鼠标", "マウス"))) labels.Remove("HID");
        if (labels.Remove("FIDO")) labels.Insert(0, "FIDO");
        var model = Product(node);
        if (model is "" or "Wireless_Device" or "USB Device") model = Property(node, 13);
        if (model == "" && labels.Contains("Bluetooth"))
        {
            foreach (var part in Interfaces(node))
            {
                if (!Property(part, 8).Equals("Bluetooth", StringComparison.OrdinalIgnoreCase)) continue;
                model = Property(part, 13);
                if (model == "") model = Property(part, 1);
                break;
            }
        }
        if (model == "") model = names.GetValueOrDefault(code) ?? Property(node, 1);
        if (model == "") model = T("USB device", "USB 设备", "USB デバイス");
        var maker = names.GetValueOrDefault(code[..4]) ?? Property(node, 12);
        maker = Regex.Replace(maker, @"(, | / | \(| (?:Technology|Technologies|Semiconductor|Corp\.?|Inc\.?)\b).*", "");
        if (maker.Length > 32) maker = "";
        if (code.StartsWith("1050:", StringComparison.Ordinal)) maker = "Yubico";
        if (maker.StartsWith('(') || maker.StartsWith('（') || maker.Contains("Microsoft", StringComparison.OrdinalIgnoreCase)
            || maker.Contains("USB", StringComparison.OrdinalIgnoreCase)) maker = "";
        if (maker.Length != 0 && !model.Contains(maker.Split(' ')[0], StringComparison.OrdinalIgnoreCase))
            model = maker + " " + model;
        // The firmware can advertise the functions in the product name (e.g. OTP+FIDO+CCID).
        if (labels.Contains("FIDO") && model.Contains("OTP+FIDO+CCID", StringComparison.OrdinalIgnoreCase))
        {
            model = model.Replace("OTP+FIDO+CCID", "", StringComparison.OrdinalIgnoreCase).Trim();
            int keyboard = labels.IndexOf(T("Keyboard", "键盘", "キーボード"));
            if (keyboard >= 0) labels[keyboard] = "OTP";
        }
        labels.RemoveAll(label => model.Contains(label, StringComparison.OrdinalIgnoreCase));
        return Device.Plain(labels.Count == 0 ? model : model + " · " + string.Join(" / ", labels));
    }
}
