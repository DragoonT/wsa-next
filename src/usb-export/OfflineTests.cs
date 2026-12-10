// SPDX-License-Identifier: GPL-3.0-only

using System.IO.Pipes;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using Usbipd.Automation;

namespace Usbipd;

static class OfflineTests
{
    const string Instance = @"USB\VID_ABCD&PID_1234\SYNTHETIC";
    static readonly string Identity = Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(Instance)));
    static readonly string[] Selection = ["Wsa:BusId=8-12", "Wsa:VidPid=abcd:1234", "Wsa:Identity=" + Identity];

    static void Check(bool ok, string name)
    {
        if (!ok) throw new InvalidOperationException(name);
        Console.WriteLine("PASS " + name);
    }

    static async Task Main()
    {
        var target = WsaTarget.Parse(Selection) ?? throw new InvalidOperationException();
        Check(WsaTarget.Parse([]) is null && WsaTarget.Parse([.. Selection, "usbipd:Port=3240"]) is null &&
              WsaTarget.Parse([Selection[0], Selection[1], Selection[1]]) is null, "exactly three named arguments");
        Check(WsaTarget.Parse(["Wsa:BusId=08-12", Selection[1], Selection[2]]) is null &&
              WsaTarget.Parse([Selection[0], Selection[1], "Wsa:Identity=aa"]) is null, "canonical target");
        var selected = new UsbDevice(Instance, new BusId(8, 12));
        Check(target.Matches(selected) && !target.Matches(selected with { InstanceId = Instance + "2" }) &&
              !target.Matches(selected with { BusId = new BusId(8, 13) }), "model, port and PnP identity");
        Check(target.Matches(selected with { InstanceId = Instance.ToLowerInvariant() }), "case-insensitive PnP identity");
        var field = new byte[32];
        Encoding.ASCII.GetBytes("8-12", field);
        Check(WsaImport.MatchesBus(field, target), "selected import");
        field[31] = 1;
        Check(!WsaImport.MatchesBus(field, target), "reject hidden bus suffix");
        await RejectSession(target, false);
        await RejectSession(target, true);
        await LoseController(target, false);
        await LoseController(target, true);
        await AttachedLifetime();
    }

    static async Task AttachedLifetime()
    {
        var name = "WSA-test-" + Guid.NewGuid().ToString("N");
        using var server = new NamedPipeServerStream(name, PipeDirection.InOut, 1, PipeTransmissionMode.Byte,
            PipeOptions.CurrentUserOnly | PipeOptions.Asynchronous);
        using var client = new NamedPipeClientStream(".", name, PipeDirection.InOut, PipeOptions.Asynchronous);
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        await Task.WhenAll(server.WaitForConnectionAsync(timeout.Token), client.ConnectAsync(timeout.Token));
        using var session = CancellationTokenSource.CreateLinkedTokenSource(timeout.Token);
        var monitor = WsaServer.WatchController(server, session);
        session.CancelAfter(TimeSpan.FromMilliseconds(100));
        WsaImport.FinishSetup(session);
        await Task.Delay(250, timeout.Token);
        Check(!session.IsCancellationRequested && !monitor.IsCompleted, "attached session outlives setup deadline");
        client.Dispose();
        await monitor.WaitAsync(timeout.Token);
        Check(session.IsCancellationRequested && !timeout.IsCancellationRequested, "attached session observes controller exit");
    }

    static async Task LoseController(WsaTarget target, bool sendUnexpectedByte)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(8));
        var task = WsaServer.RunWsaSession(target, timeout.Token);
        using var pipe = new NamedPipeClientStream(".", "WSAYK-" + Environment.ProcessId, PipeDirection.InOut, PipeOptions.Asynchronous);
        await pipe.ConnectAsync(timeout.Token);
        var bytes = new byte[69];
        await pipe.ReadExactlyAsync(bytes, timeout.Token);
        Check(!task.IsCompleted, "open control pipe retains session");
        if (sendUnexpectedByte) await pipe.WriteAsync(new byte[] { 1 }, timeout.Token);
        else pipe.Dispose();
        try
        {
            await task.WaitAsync(TimeSpan.FromSeconds(3));
            throw new InvalidOperationException("Session survived controller loss.");
        }
        catch (OperationCanceledException) when (!timeout.IsCancellationRequested)
        {
            Check(true, sendUnexpectedByte ? "unexpected control data cancels session" : "controller loss cancels session");
        }
    }

    static async Task RejectSession(WsaTarget target, bool validProof)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(8));
        var task = WsaServer.RunWsaSession(target, timeout.Token);
        using var pipe = new NamedPipeClientStream(".", "WSAYK-" + Environment.ProcessId, PipeDirection.InOut, PipeOptions.Asynchronous);
        await pipe.ConnectAsync(timeout.Token);
        var bytes = new byte[69];
        await pipe.ReadExactlyAsync(bytes, timeout.Token);
        var port = int.Parse(Encoding.ASCII.GetString(bytes, 64, 5), System.Globalization.CultureInfo.InvariantCulture);
        var addresses = IPGlobalProperties.GetIPGlobalProperties().GetActiveTcpListeners().Where(x => x.Port == port);
        Check(addresses.Single().Address.Equals(IPAddress.Loopback), "loopback listener");
        using var client = new TcpClient();
        await client.ConnectAsync(IPAddress.Loopback, port, timeout.Token);
        if (!validProof) bytes[0] ^= 1;
        await client.GetStream().WriteAsync(bytes.AsMemory(0, 64), timeout.Token);
        if (validProof) // IMPORT before DEVLIST must fail before device lookup.
            await client.GetStream().WriteAsync(new byte[] { 1, 17, 128, 3, 0, 0, 0, 0 }, timeout.Token);
        try
        {
            await task;
            throw new InvalidOperationException("Unexpected protocol acceptance.");
        }
        catch (ProtocolViolationException ex)
        {
            Check(ex.Message == (validProof ? "Out of order USB/IP request." : "Incorrect session proof."), ex.Message);
        }
    }
}
