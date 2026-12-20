// WSA-Next © 2026 Marek Wesołowski - wesmar
// Unused memory back to Windows (setting "ReturnMemory", on by default).
//
// WSA's VM gives Windows back the memory Android leaves free: WSA turns on Hyper-V's cold discard
// hint and Android's kernel reports free pages through its balloon driver. But Android keeps what
// it read in its file cache, so soon after a start almost nothing is free and vmmemWSA holds the
// whole VM, and the cache it gives back on its own is scattered in single pages, too small to be
// reported. So Android drops the clean file cache no process maps and compacts its memory each
// time no Android window is left on the screen (all closed or minimized), which this watch follows
// with WinEvents. Apps in use keep their memory. Not at the end of the boot: Android loads its apps
// right then and reads the cache straight back before Hyper-V takes the pages.
//
// With Android windows on the screen it is asked only while Windows itself is short of memory: when
// the user goes from Android to a Windows program and less than an eighth of the PC's memory is
// available, and when Windows announces low memory. At most once in five minutes, since Android
// reads the cache it needs back.
//
// Android side: wsa-elevated, vsock port "WSMR" (device/wsa/wsa_x86_64/elevate/protocol.h), one
// connection per start of WSA. Images without it never answer; the host keeps trying as for its
// other bridges.
#pragma once
#include <stop_token>

namespace WN::Host {

void RunMemoryReturn(std::stop_token stop);

}  // namespace WN::Host
