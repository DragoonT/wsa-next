// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android apps in Windows (#51). WsaClient puts every Android app in the Start menu, in Settings >
// Apps (Installed apps, Default apps) and in Programs and Features. With the setting
// "AppsInWindows" off (Host::SetAppsInWindows), the background host keeps them out as they come:
//   - WsaClient's Start menu shortcuts move to WSA-Next's own folder (Install::HiddenShortcutsFolder),
//     where WSA-Next's apps panel still lists and starts them (Apk::LauncherApps reads both);
//   - the "Installed apps" entries get SystemComponent=1, which hides an entry from Windows' lists,
//     and their Default apps registrations wait under WSA-Next's settings
//     (Install::HideAndroidAppEntries).
// WsaClient keeps its other records (the apps' icons, link and file associations): WSA-Next's
// panel and the taskbar use them, and nothing of them shows in the Start menu or Settings. Turned
// on again, everything comes back at once, without starting Android. The apps themselves stay
// installed in Android either way.
#pragma once
#include <stop_token>

namespace WN::Apk {

// One pass each; how many shortcuts, entries and registrations changed.
unsigned HideAndroidApps();
unsigned ShowAndroidApps();

// The background host while the setting is off: hides at once, and again each time WsaClient writes
// a shortcut, an entry or a registration (directory and registry change notifications, no polling),
// until `stop`. Leaves everything hidden when it ends: ShowAndroidApps puts it back.
void RunAppsHiding(std::stop_token stop);

}  // namespace WN::Apk
