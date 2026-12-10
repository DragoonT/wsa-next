// SPDX-License-Identifier: GPL-3.0-only

using Usbipd.Automation;
using static Usbipd.Interop.UsbIp;

namespace Usbipd;

// The upstream endpoint pump calls these hooks. No capture, filesystem or logging backend.
sealed class PcapNg
{
    public void DumpPacketNonIsoRequest(UsbIpHeaderBasic basic, UsbIpHeaderCmdSubmit cmdSubmit, ReadOnlySpan<byte> data) { }
    public void DumpPacketNonIsoReply(UsbIpHeaderBasic basic, UsbIpHeaderCmdSubmit cmdSubmit, UsbIpHeaderRetSubmit retSubmit, ReadOnlySpan<byte> data) { }
    public void DumpPacketIsoRequest(UsbIpHeaderBasic basic, UsbIpHeaderCmdSubmit cmdSubmit, UsbIpIsoPacketDescriptor[] packetDescriptors,
        ReadOnlySpan<byte> data) { }
    public void DumpPacketIsoReply(UsbIpHeaderBasic basic, UsbIpHeaderCmdSubmit cmdSubmit, UsbIpHeaderRetSubmit retSubmit,
        UsbIpIsoPacketDescriptor[] packetDescriptors, ReadOnlySpan<byte> data) { }
    public void DumpPacketUnlink(BusId busId, bool reply, UsbIpHeader header) { }
}
