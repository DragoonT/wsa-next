// SPDX-FileCopyrightText: 2020 Frans van Dorsselaer
// SPDX-FileCopyrightText: Microsoft Corporation
//
// SPDX-License-Identifier: GPL-3.0-only

using System.Buffers.Binary;
using Microsoft.Extensions.Logging.Abstractions;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;
using Windows.Win32;
using Windows.Win32.Devices.DeviceAndDriverInstallation;
using Windows.Win32.Foundation;

using static Usbipd.Interop.UsbIp;

namespace Usbipd;

// Derived from usbipd-win ConnectedClient. Only the selected transient device is in scope.
sealed class WsaImport(WsaTarget target, ClientContext context)
{
    readonly NetworkStream Stream = context.TcpClient.GetStream();

    public async Task RunAsync(CancellationTokenSource session, OpCode expected)
    {
        var cancellationToken = session.Token;
        if (!OperatingSystem.IsWindowsVersionAtLeast(10, 0, 17763))
            throw new PlatformNotSupportedException();
        if (await ReceiveOpCodeAsync(cancellationToken) != expected)
            throw new ProtocolViolationException("Out of order USB/IP request.");

        if (expected == OpCode.OP_REQ_DEVLIST)
        {
            var descriptor = await ExportedDevice.GetExportedDevice(target.Resolve(), cancellationToken);
            await SendOpCodeAsync(OpCode.OP_REP_DEVLIST, Status.ST_OK);
            await Stream.WriteAsync(new byte[] { 0, 0, 0, 1 }, cancellationToken);
            PublicDescriptor(descriptor).Serialize(Stream, true);
            return;
        }

        var request = new byte[SYSFS_BUS_ID_SIZE];
        await Stream.ReadExactlyAsync(request, cancellationToken);
        if (expected != OpCode.OP_REQ_IMPORT || !MatchesBus(request, target))
        {
            await SendOpCodeAsync(OpCode.OP_REP_IMPORT, Status.ST_NODEV);
            return;
        }

        var usbDevice = target.Resolve();
        var exportedDevice = await ExportedDevice.GetExportedDevice(usbDevice, cancellationToken);
        if (!WindowsDevice.TryCreate(usbDevice.InstanceId, out var device)
            || !target.CheckBeforeClaim(usbDevice, device, exportedDevice))
        {
            await SendOpCodeAsync(OpCode.OP_REP_IMPORT, Status.ST_NODEV);
            return;
        }

        using var mon = new VBoxUsbMon();
        if (!VBoxUsbMon.IsVersionSupported(await mon.GetVersion()))
            throw new NotSupportedException("Incompatible USB monitor.");

        ulong filterId;
        try
        {
            using var restart = new RestartingDevice(device);
            filterId = await mon.AddFilter(exportedDevice);
        }
        catch (ConfigurationManagerException ex) when (ex.ConfigRet == CONFIGRET.CR_REMOVE_VETOED)
        {
            await SendOpCodeAsync(OpCode.OP_REP_IMPORT, Status.ST_DEV_BUSY);
            return;
        }

        WindowsDevice? vboxDevice = null;
        try
        {
            (vboxDevice, context.AttachedDevice) = await VBoxUsb.ClaimDevice(target.Bus);
            context.AttachedBusId = target.Bus;
            await SendOpCodeAsync(OpCode.OP_REP_IMPORT, Status.ST_OK);
            PublicDescriptor(exportedDevice).Serialize(Stream, false);

            // Keep the event alive until the native unplug callback has been unregistered.
            using var attachedClientTokenSource = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
            using var cancelEvent = new AutoResetEvent(false);
            var wait = ThreadPool.RegisterWaitForSingleObject(cancelEvent, (state, timedOut) =>
            {
                try
                {
                    attachedClientTokenSource.Cancel();
                }
                catch (ObjectDisposedException) { }
            }, null, Timeout.Infinite, true);

            CM_Unregister_NotificationSafeHandle? notification = null;
            try
            {
                unsafe // DevSkim: ignore DS172412
                {
                    CM_NOTIFY_FILTER filter = new()
                    {
                        cbSize = (uint)Marshal.SizeOf<CM_NOTIFY_FILTER>(),
                        FilterType = CM_NOTIFY_FILTER_TYPE.CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE,
                        u = {
                            DeviceHandle =
                            {
                                hTarget = context.AttachedDevice.DangerousGetHandle(),
                            },
                        },
                    };
                    PInvoke.CM_Register_Notification(filter, (void*)cancelEvent.SafeWaitHandle.DangerousGetHandle(),
                        static (notify, state, action, eventData, eventDataSize) =>
                    {
                        if (action is CM_NOTIFY_ACTION.CM_NOTIFY_ACTION_DEVICEREMOVEPENDING or CM_NOTIFY_ACTION.CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE)
                        {
                            _ = PInvoke.SetEvent((HANDLE)(nint)state);
                        }
                        return (uint)WIN32_ERROR.ERROR_SUCCESS;
                    }, out notification).ThrowOnError(nameof(PInvoke.CM_Register_Notification));
                }
                // Retire only the setup deadline, after claim and unplug registration.
                FinishSetup(session);
                await new AttachedClient(NullLoggerFactory.Instance, context, new PcapNg())
                    .RunAsync(attachedClientTokenSource.Token);
            }
            finally
            {
                notification?.Dispose();
                wait.Unregister(null);
            }
        }
        finally
        {
            context.AttachedDevice?.Dispose();
            RestartingDevice? restart = null;
            try
            {
                if (vboxDevice is not null)
                    restart = new RestartingDevice(vboxDevice);
            }
            catch (ConfigurationManagerException) { } // Device was unplugged.
            finally
            {
                // Also release the filter if the driver fails to claim the device.
                using (restart)
                    await mon.RemoveFilter(filterId);
            }
        }
    }

    internal static void FinishSetup(CancellationTokenSource session)
    {
        session.CancelAfter(Timeout.InfiniteTimeSpan);
        session.Token.ThrowIfCancellationRequested();
    }

    internal static bool MatchesBus(byte[] request, WsaTarget target)
    {
        var wanted = new byte[SYSFS_BUS_ID_SIZE];
        Encoding.ASCII.GetBytes(target.Bus.ToString(), wanted);
        return request.AsSpan().SequenceEqual(wanted);
    }

    // The sysfs path in a USB/IP response need not disclose the Windows serial number.
    static ExportedDevice PublicDescriptor(ExportedDevice device)
        => device with { InstanceId = $"/sys/bus/usb/devices/{device.BusId}" };

    async Task<OpCode> ReceiveOpCodeAsync(CancellationToken cancellationToken)
    {
        var buf = new byte[8];
        await Stream.ReadMessageAsync(buf, cancellationToken);

        // marshal and validate
        var version = BinaryPrimitives.ReadUInt16BigEndian(buf.AsSpan(0));
        if (version != USBIP_VERSION)
        {
            throw new ProtocolViolationException(
                $"USB/IP protocol version mismatch: expected {USBIP_VERSION.UsbIpVersionToVersion()}, got {version.UsbIpVersionToVersion()}");
        }

        var opCode = (OpCode)BinaryPrimitives.ReadUInt16BigEndian(buf.AsSpan(2));
        if (!Enum.IsDefined(opCode))
        {
            throw new ProtocolViolationException($"illegal opcode: {(ushort)opCode}");
        }

        var status = (Status)BinaryPrimitives.ReadUInt32BigEndian(buf.AsSpan(4));
        return Enum.IsDefined(status) ? status == Status.ST_OK ? opCode
            : throw new ProtocolViolationException($"error status at peer: {status}")
            : throw new ProtocolViolationException($"illegal status: {status}");
    }

    async Task SendOpCodeAsync(OpCode opCode, Status status)
    {
        var buf = new byte[8];

        // marshal
        BinaryPrimitives.WriteUInt16BigEndian(buf, USBIP_VERSION);
        BinaryPrimitives.WriteUInt16BigEndian(buf.AsSpan(2), (ushort)opCode);
        BinaryPrimitives.WriteUInt32BigEndian(buf.AsSpan(4), (uint)status);

        await Stream.WriteAsync(buf);
    }
}
