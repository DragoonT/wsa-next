// SPDX-FileCopyrightText: 2020 Frans van Dorsselaer
// Adapted privilege setup and service exclusion for a WSA-only session.
// SPDX-License-Identifier: GPL-3.0-only

using System.Globalization;
using System.IO.Pipes;
using System.Net;
using System.Net.Sockets;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.ServiceProcess;
using System.Text;
using Microsoft.Win32;
using Windows.Win32;
using Windows.Win32.Security;
using static Usbipd.Interop.UsbIp;

namespace Usbipd;

static class WsaServer
{
    public const string SingletonMutexName = @"Global\usbipd-{A8256F62-728F-49B0-82BB-E5E48F83D28F}";

    static async Task<int> Main(string[] args)
    {
        if (WsaTarget.Parse(args) is not { } target)
            return 2;
        try
        {
            using var identity = WindowsIdentity.GetCurrent();
            if (!new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator))
                return 3;
            using var mutex = new Mutex(false, SingletonMutexName, out var created);
            if (!created)
                return 4;
            await RunWsa(target, CancellationToken.None);
            return 0;
        }
        catch (Exception)
        {
            // Never log device instance IDs, USB payloads or session secrets.
            return 1;
        }
    }

    static void EnablePrivilege(string name)
    {
        var tokenPrivileges = new TOKEN_PRIVILEGES
        {
            PrivilegeCount = 1,
        };
        PInvoke.LookupPrivilegeValue(null, name, out tokenPrivileges.Privileges[0].Luid).ThrowOnWin32Error(nameof(PInvoke.LookupPrivilegeValue));
        tokenPrivileges.Privileges[0].Attributes = TOKEN_PRIVILEGES_ATTRIBUTES.SE_PRIVILEGE_ENABLED;

        using var currentProcess = PInvoke.GetCurrentProcess_SafeHandle();
        PInvoke.OpenProcessToken(currentProcess, TOKEN_ACCESS_MASK.TOKEN_ADJUST_PRIVILEGES, out var token).ThrowOnWin32Error(nameof(PInvoke.OpenProcessToken));
        using (token)
        {
            unsafe // DevSkim: ignore DS172412
            {
                PInvoke.AdjustTokenPrivileges(token, false, &tokenPrivileges, 0, null, null).ThrowOnWin32Error(nameof(PInvoke.AdjustTokenPrivileges));
            }
        }
    }

    // Unlike the persistent service, this command neither reads network configuration
    // nor starts a generic host. No capture path, log providers or registry binding.
    internal static async Task RunWsa(WsaTarget target, CancellationToken cancellationToken)
    {
        var folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "usbipd-win");
        var image = Registry.GetValue(@"HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\VBoxUSBMon", "ImagePath", null) as string;
        if (image is null || !string.Equals(image.Replace(@"\??\", "", StringComparison.Ordinal).Trim('"'),
            Path.Combine(folder, "Drivers", "VBoxUSBMon.sys"), StringComparison.OrdinalIgnoreCase))
        {
            throw new InvalidOperationException("Unexpected USB monitor driver.");
        }
        _ = target.Resolve();
        EnablePrivilege("SeLoadDriverPrivilege");
        using var monitor = new ServiceController(Interop.VBoxUsbMon.ServiceName);
        var started = false;
        try
        {
            if (monitor.Status == ServiceControllerStatus.Stopped)
            {
                monitor.Start();
                started = true;
            }
            monitor.WaitForStatus(ServiceControllerStatus.Running, TimeSpan.FromSeconds(10));
            if (VBoxUsbMon.GetRunningVersion() is not { } version || !VBoxUsbMon.IsVersionSupported(version))
            {
                throw new NotSupportedException("Incompatible USB monitor.");
            }

            await RunWsaSession(target, cancellationToken);
        }
        finally
        {
            monitor.Refresh();
            if (started && monitor.CanStop && monitor.Status == ServiceControllerStatus.Running
                && monitor.DependentServices.All(s => s.Status == ServiceControllerStatus.Stopped))
            {
                monitor.Stop(false);
                monitor.WaitForStatus(ServiceControllerStatus.Stopped, TimeSpan.FromSeconds(10));
            }
        }
    }

    static NamedPipeServerStream CreateControlPipe()
    {
        using var identity = WindowsIdentity.GetCurrent();
        var permissions = new PipeSecurity();
        permissions.SetAccessRuleProtection(true, false);
        var rights = PipeAccessRights.ReadWrite | PipeAccessRights.Synchronize;
        permissions.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.NetworkSid, null),
            rights, AccessControlType.Deny));
        permissions.AddAccessRule(new PipeAccessRule(identity.User!, rights, AccessControlType.Allow));
        return NamedPipeServerStreamAcl.Create("WSAYK-" + Environment.ProcessId, PipeDirection.InOut, 1,
            PipeTransmissionMode.Byte, PipeOptions.Asynchronous | PipeOptions.FirstPipeInstance, 0, 256, permissions);
    }

    // The controller holds the duplex pipe for the lifetime of the session.
    // It never sends data; EOF, a broken pipe or any input revokes ownership.
    internal static async Task WatchController(Stream channel, CancellationTokenSource session)
    {
        try { await channel.ReadExactlyAsync(new byte[1], session.Token); }
        catch (OperationCanceledException) when (session.IsCancellationRequested) { return; }
        catch (IOException) { }
        session.Cancel();
    }

    internal static async Task AuthenticateWsa(Stream stream, byte[] token, CancellationToken ct)
    {
        var proof = new byte[64];
        await stream.ReadExactlyAsync(proof, ct);
        if (!CryptographicOperations.FixedTimeEquals(proof, token))
        {
            throw new ProtocolViolationException("Incorrect session proof.");
        }
    }

    internal static async Task RunWsaSession(WsaTarget target, CancellationToken cancellationToken)
    {
        using var session = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        session.CancelAfter(TimeSpan.FromSeconds(20));
        var token = Encoding.ASCII.GetBytes(Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(32)));
        using var listener = new TcpListener(IPAddress.Loopback, 0) { ExclusiveAddressUse = true };
        listener.Start(1);
        using var channel = CreateControlPipe();
        await channel.WaitForConnectionAsync(session.Token);
        var port = ((IPEndPoint)listener.LocalEndpoint).Port;
        var portBytes = Encoding.ASCII.GetBytes(port.ToString("D5", CultureInfo.InvariantCulture));
        await channel.WriteAsync(token.Concat(portBytes).ToArray(), session.Token);
        session.CancelAfter(TimeSpan.FromSeconds(60));
        var owner = WatchController(channel, session);
        try { await ServeRequests(target, listener, token, session); }
        finally
        {
            session.Cancel();
            await owner;
        }
    }

    static async Task ServeRequests(WsaTarget target, TcpListener listener, byte[] token, CancellationTokenSource session)
    {
        var ct = session.Token;
        foreach (var operation in new[] { OpCode.OP_REQ_DEVLIST, OpCode.OP_REQ_IMPORT })
        {
            using var client = await listener.AcceptTcpClientAsync(ct);
            if (client.Client.RemoteEndPoint is not IPEndPoint endpoint || !endpoint.Address.Equals(IPAddress.Loopback))
            {
                throw new ProtocolViolationException("Expected a local transport.");
            }
            using (var preamble = CancellationTokenSource.CreateLinkedTokenSource(ct))
            {
                preamble.CancelAfter(TimeSpan.FromSeconds(6));
                await AuthenticateWsa(client.GetStream(), token, preamble.Token);
            }
            if (operation == OpCode.OP_REQ_IMPORT)
            {
                listener.Stop();
            }
            using var context = new ClientContext();
            context.TcpClient.Dispose();
            context.TcpClient = client;
            context.ClientAddress = IPAddress.Loopback;
            await new WsaImport(target, context).RunAsync(session, operation);
        }
    }
}
