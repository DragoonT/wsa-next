// WSA-Next © 2026 Marek Wesołowski - wesmar
// adb for WSA's developer mode, switched on and off while Android runs (#7): the background host
// listens on 127.0.0.1:58526 - this PC only - and relays each connection to adbd in Android,
// which WSA's vendor init makes listen on vsock port 5555.
//
// WSA's own WsaClient listens on every address of the same port when WSA's developer mode was on
// as it started. Windows hands connections to 127.0.0.1 to the more specific binding, so both may
// listen at once and lead to the same adbd: WSA Settings' switch and WSA-Next's switch work side
// by side on one setting (DeveloperModeEnabled), each applying it at once.
#pragma once
#include <cstdint>
#include <stop_token>

namespace WN::Adb {

inline constexpr std::uint16_t kPort = 58526;      // WSA's own adb port (Install::kAdbAddress)
inline constexpr std::uint32_t kAdbdPort = 5555;   // adbd's vsock port in Android

// Serves until `stop`; each connection waits for Android (started when it is not running) and
// then passes the bytes both ways. Administrator (Hyper-V sockets into the VM).
void RunRelay(std::stop_token stop);

// Asks this PC's adb server (127.0.0.1:5037), when one runs, to forget 127.0.0.1:58526 and
// localhost:58526. Called before WSA is stopped and after WSA ended its idle VM by itself: the server
// reconnects to a TCP device it knows, and each connection to a WSA that does not run starts Android,
// so it would come back seconds after every stop. A later "adb connect" is a new connection and
// starts Android as before. Without a server it returns at once.
void ForgetInAdbServer();

}  // namespace WN::Adb
