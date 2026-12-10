// SPDX-License-Identifier: MIT
using System.Diagnostics;
using System.IO.Pipes;
using System.Net;
using System.Net.NetworkInformation;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32.SafeHandles;

namespace WsaUsb;

internal static class Commands
{
    internal static string Run(string exe, string[] args, byte[]? input = null, bool check = true, int seconds = 15)
    {
        var info = new ProcessStartInfo(exe)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true,
            RedirectStandardError = true, RedirectStandardInput = true, StandardOutputEncoding = Encoding.UTF8,
            WorkingDirectory = Payload.Dir
        };
        foreach (string key in new[] { "ADB_SERVER_SOCKET", "ANDROID_ADB_SERVER_ADDRESS", "ANDROID_ADB_SERVER_PORT",
                                       "ANDROID_SERIAL", "ADB_TRACE" })
            info.Environment.Remove(key);
        foreach (var arg in args) info.ArgumentList.Add(arg);
        using var p = Process.Start(info) ?? throw new IOException("Failed to start " + Path.GetFileName(exe));
        var output = p.StandardOutput.ReadToEndAsync();
        var errors = p.StandardError.ReadToEndAsync();
        try
        {
            if (input != null) p.StandardInput.BaseStream.Write(input);
            p.StandardInput.Close();
            if (!p.WaitForExit(seconds * 1000))
                throw new TimeoutException(Path.GetFileName(exe) + " timed out.");
            var text = output.GetAwaiter().GetResult().Trim();
            if (check && p.ExitCode != 0)
            {
                var detail = errors.GetAwaiter().GetResult();
                if (detail.Contains("unauthorized")) throw new IOException("Allow USB debugging once in WSA.");
                if (detail.Contains("offline")) throw new IOException("WSA is offline. Start Android first.");
                // Never propagate raw device paths, serials, USB data or ADB diagnostic text.
                throw new IOException($"{Path.GetFileName(exe)} failed ({p.ExitCode}).");
            }
            return text;
        }
        finally { if (!p.HasExited) p.Kill(); }
    }

    internal static IPEndPoint[] Listeners(int port) => IPGlobalProperties.GetIPGlobalProperties()
        .GetActiveTcpListeners().Where(ep => ep.Port == port).ToArray();

    internal static void LocalOnly(int port)
    {
        var endpoints = Listeners(port);
        if (endpoints.Length != 1 || !endpoints[0].Address.Equals(IPAddress.Loopback))
            throw new IOException($"Expected a single listener on 127.0.0.1:{port}.");
    }
}

internal sealed class Exporter : IDisposable
{
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetNamedPipeServerProcessId(SafePipeHandle pipe, out uint pid);

    internal int Port { get; }
    internal byte[] Token { get; } = new byte[64];
    readonly Process process;
    readonly NamedPipeClientStream? pipe;

    internal Exporter(Device target, WaitHandle stop)
    {
        if (Commands.Listeners(3240).Length != 0)
            throw new IOException("Stop the existing USB/IP server before connecting.");
        process = Process.Start(StartInfo(target)) ?? throw new IOException("Exporter was not started.");
        try
        {
            pipe = new NamedPipeClientStream(".", "WSAYK-" + process.Id,
                PipeDirection.InOut, PipeOptions.Asynchronous, TokenImpersonationLevel.Identification);
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(25));
            pipe.ConnectAsync(timeout.Token).GetAwaiter().GetResult();
            if (!GetNamedPipeServerProcessId(pipe.SafePipeHandle, out var pid) || pid != process.Id)
                throw new IOException("The selected exporter did not own its control channel.");
            var portText = ReadHandshake(pipe, Token, timeout.Token);
            if (!Token.All(b => char.IsAsciiHexDigitLower((char)b)) ||
                !ushort.TryParse(Encoding.ASCII.GetString(portText), out var port) || port == 0)
                throw new IOException("Invalid exporter handshake.");
            Port = port;
            Commands.LocalOnly(port);
            if (stop.WaitOne(0)) throw new OperationCanceledException();
        }
        catch { Dispose(); throw; }
    }

    internal static ProcessStartInfo StartInfo(Device target)
    {
        var info = new ProcessStartInfo(Path.Combine(Payload.Dir, "WsaUsbHost.exe"))
        {
            WorkingDirectory = Payload.Dir, UseShellExecute = true, Verb = "runas",
            WindowStyle = ProcessWindowStyle.Hidden
        };
        info.ArgumentList.Add("Wsa:BusId=" + target.Bus);
        info.ArgumentList.Add("Wsa:VidPid=" + target.VidPid);
        info.ArgumentList.Add("Wsa:Identity=" + target.Identity);
        return info;
    }

    internal static byte[] ReadHandshake(Stream input, byte[] proof, CancellationToken token)
    {
        // ReadExactlyAsync returns a ValueTask. Convert before synchronously waiting:
        // calling GetResult on incomplete pipe I/O is not a blocking wait.
        input.ReadExactlyAsync(proof, token).AsTask().GetAwaiter().GetResult();
        var port = new byte[5];
        input.ReadExactlyAsync(port, token).AsTask().GetAwaiter().GetResult();
        return port;
    }

    internal bool Finished => process.HasExited;

    public void Dispose()
    {
        Array.Clear(Token);
        pipe?.Dispose(); // EOF cancels the host even when the USB stream is idle.
        process.Dispose();
    }
}
