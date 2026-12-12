// WSA-Next © 2026 Marek Wesołowski - wesmar
// "Stop WSA when the last Android window closes" (setting "StopWithLastWindow", off by default; #28).
// WSA's own "As needed" mode ends Android only after a long idle time. The host follows the
// top-level windows WsaClient shows for Android apps (their class is the app's package name, e.g.
// "com.android.settings"; WsaClient's start screen and helper windows have other classes) through
// WinEvent notifications, no polling, and stops WSA once the last one is gone. Android started
// without a window (an app installed from Windows, Google Play registration) is left running.
#pragma once
#include <stop_token>

struct HWND__;

namespace WN::Host {

// Runs on its own thread until `stop`.
void RunLastWindowWatch(std::stop_token stop);

// A visible top-level window WsaClient shows for an Android app (also the keymapper's game window).
bool AndroidWindow(::HWND__* window);
// A window of WsaClient's process, shown or not.
bool OfWsaClient(::HWND__* window);

}  // namespace WN::Host
