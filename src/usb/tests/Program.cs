// SPDX-License-Identifier: MIT
using WsaUsb;

static void Check(bool value, string what)
{
    if (!value) throw new Exception(what);
    Console.WriteLine($"PASS {what}");
}
static void Reject(Action action, string what)
{
    try { action(); }
    catch (Exception ex) when (ex is IOException or InvalidOperationException or InvalidDataException) { Check(true, what); return; }
    throw new Exception(what);
}

Check(Pnp.BusId("Port_#0004.Hub_#0003") == "3-4" &&
      Pnp.BusId("Port_#0000.Hub_#0003") == null &&
      Pnp.BusId("Port_#0004.Hub_#0003; shell") == null, "Windows hub-port mapping");
var d = new Device("3-4", "1050:0407", "available", "FIDO", Device.Id(@"USB\VID_1050&PID_0407\test-a"));
var hostInfo = Exporter.StartInfo(d);
Check(hostInfo.FileName == Path.Combine(Payload.Dir, "WsaUsbHost.exe") &&
      hostInfo.ArgumentList.SequenceEqual(new[] { "Wsa:BusId=3-4", "Wsa:VidPid=1050:0407", "Wsa:Identity=" + d.Identity }) &&
      hostInfo.WindowStyle == System.Diagnostics.ProcessWindowStyle.Hidden && hostInfo.Verb == "runas",
      "launch only the WSA host for one selected device");
var rows = new[] { d, d with { Bus = "3-5", State = "blocked", Identity = Device.Id("test-b") } };
Check(Device.Plain("USB\tFake\r\nTitle\u202E.") == "USB Fake Title ." && d.Identity.Length == 64,
    "safe display and instance binding");
Check(Device.Select(rows, "3-4", d.VidPid, d.Identity) == d, "explicit selection");
Reject(() => Device.Select(rows, "3-4", d.VidPid, rows[1].Identity), "device swapped on the same bus");
Reject(() => Device.Select([d,d], d.Bus, d.VidPid, d.Identity), "ambiguous bus");
Reject(() => Device.Select(rows, "3-5", d.VidPid, rows.Single(x=>x.Bus=="3-5").Identity), "blocked selection");
Check(Guest.DetachArgs("ATTACHED 8 00030004", d.Bus) == "8 00030004", "matching VHCI port");
Reject(() => Guest.DetachArgs("ATTACHED 0 00030005", d.Bus), "wrong detach target");
Reject(() => Guest.DetachArgs("ATTACHED 0 00030004;whoami", d.Bus), "invalid native output");
Check(Guest.Active("hs  0000 006 002 00030004 000004 1-1", "0 00030004") &&
      Guest.Active("ss  0008 006 005 00030004 000004 2-1", "8 00030004") &&
      !Guest.Active("hs  0000 005 002 00030004 000004 1-1", "0 00030004"), "VHCI speed, port, device and enumeration state");
var host = "host_manager={ name=/dev/bus/usb/001/002\n vendor_id=4176 product_id=1031\n num_connects=1 }";
Check(Guest.MatchHost(host, d), "Android active USB device");
Check(!Guest.MatchHost(host.Replace("1031","10310") + host, d), "reject historical matches and PID prefixes");
Reject(() => Guest.MatchHost("", d), "missing USB service");
using (var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(4)))
using (var server = new System.IO.Pipes.NamedPipeServerStream("test" + Environment.ProcessId, System.IO.Pipes.PipeDirection.Out, 1,
    System.IO.Pipes.PipeTransmissionMode.Byte, System.IO.Pipes.PipeOptions.Asynchronous))
using (var client = new System.IO.Pipes.NamedPipeClientStream(".", "test" + Environment.ProcessId, System.IO.Pipes.PipeDirection.In,
    System.IO.Pipes.PipeOptions.Asynchronous))
{
    var writer = Task.Run(async () =>
    {
        await server.WaitForConnectionAsync(timeout.Token);
        await Task.Delay(100);
        await server.WriteAsync(new byte[64]);
        await Task.Delay(50);
        await server.WriteAsync("12345"u8.ToArray());
    });
    client.Connect(2000);
    Check(Exporter.ReadHandshake(client, new byte[64], timeout.Token).SequenceEqual("12345"u8.ToArray()),
        "asynchronous fragmented named-pipe handshake");
    writer.GetAwaiter().GetResult();
}
int ticks = 0, checks = 0;
Guest.WaitForRelease(ms => { ticks += ms; return ticks >= 600000; }, () => false, () => { checks++; return true; });
Check(ticks == 600000 && checks == 120, "idle for ten simulated minutes, then explicit disconnect");
ticks = 0;
Guest.WaitForRelease(ms => { ticks += ms; return ticks > 3000; }, () => ticks >= 1000, () => true);
Check(ticks == 1000, "exporter exit ends the session");
ticks = 0;
Guest.WaitForRelease(ms => { ticks += ms; return ticks > 3000; }, () => false, () => false);
Check(ticks == 500, "shutdown without a debug listener ends the session");
Reject(() => Guest.WaitForRelease(_ => false, () => false, () => throw new IOException()),
    "stop when loopback protection is lost");
if (args is ["--inspect"])
{
    var installed = UsbInstall.Find() != null;
    var inventory = Inventory.List(installed);
    foreach (var row in inventory) Console.WriteLine($"{row.Bus} {row.VidPid} {row.State} {row.Label}");
    Check(Inventory.List(false).All(x => x.State != "available"), "driverless inventory is read-only");
}
if (args is ["--msi", var file])
{
    var stage = Directory.CreateTempSubdirectory("wsa-usb-check");
    try
    {
        var extracted = UsbInstall.Extract(Path.GetFullPath(file), stage.FullName);
        var invalid = Path.Combine(stage.FullName, "bad.msi");
        File.WriteAllText(invalid, "not a package");
        Reject(() => UsbInstall.Extract(invalid,stage.FullName), "modified package");
        Reject(() => UsbInstall.Trust(invalid), "unsigned input");
        File.AppendAllText(Path.Combine(extracted, "Drivers", "VBoxUSB.inf"), "changed");
        Reject(() => UsbInstall.VerifyPayload(extracted), "modified driver");
    }
    finally { stage.Delete(true); }
}
