// WSA-Next © 2026 Marek Wesołowski - wesmar
// Updates that install themselves (Help > Install updates automatically, off by default; D#299).
//
// The background host's look for updates (host/Updates.h) starts this as a process of its own,
// because an update replaces and restarts the host. It works only while Android and WSA-Next's
// window are closed, and lets go as soon as Android starts or a person installs or removes
// something: what was downloaded stays for the next time. Everything goes through the same checks
// as an update with a click: the publisher's signature on the release and on WSA-Next Setup, the
// digest of each file, never an older release.
#pragma once
#include "support/Handle.h"
#include <Windows.h>
#include <string>

namespace WN::Host::AutoUpdate {

// The background host: starts the process below when updates install themselves, something newer
// was found and nothing is in the way. Otherwise the next end of Android, close of the window or
// change of the network asks again (kHostUpdateEvent).
void Start();

// WSA-Next.exe auto-update --background: WSA-Next first (its new host goes on with Android), else
// the Android release. No console, no window; the host's log says what it did.
int Run();

// Android's VM does not run and WSA-Next's window is not open.
[[nodiscard]] bool Idle();

// What an automatic update has installed ("WSA-Next 0.6.3", "Android 15.0.20270103"), said once.
[[nodiscard]] std::wstring TakeInstalled();
// Why the last automatic update failed, "" = it did not.
[[nodiscard]] std::wstring LastError();

// Held by an installation, update or removal that a person runs: an automatic update under way
// lets go first (in the middle of replacing the files it finishes that, a few seconds), and none
// starts meanwhile.
class Turn {
public:
    Turn();
    ~Turn();
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;

private:
    KernelHandle m_mutex;
    bool m_held = false;
};

}  // namespace WN::Host::AutoUpdate
