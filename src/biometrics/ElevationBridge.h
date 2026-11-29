// WSA-Next © 2026 Marek Wesołowski - wesmar
// Elevation bridge: Android's elevation daemon in WSA <-> Hyper-V socket ("WSEV") <-> Windows Hello.
//
// Root for Android apps without Magisk and without changing a byte of the signed images: the
// daemon is part of the official system_ext image, and every request is confirmed on Windows with
// Windows Hello (fingerprint, face or PIN). Off by default; the background host runs this bridge
// only while the user has turned the feature on. The same connection carries Magisk mode, the
// other choice (core/Magisk.h): the verified Magisk APK and the switch Android starts it by.
#pragma once
#include <stop_token>

namespace WN::Bio::Elevation {

// What the bridge tells Android when it connects (ElevationProtocol.h, Config and MagiskApk).
struct Mode {
    bool su = false;           // "su for root apps": /dev/wsa/bin/su -> 0
    bool magisk = false;       // Magisk mode: the verified Magisk APK, then the switch on
    bool cleanupOnly = false;  // root is off: only tell Android Magisk is off, refuse every request
    bool operator==(const Mode&) const = default;
};

void RunBridge(std::stop_token stop, Mode mode);

}  // namespace WN::Bio::Elevation
