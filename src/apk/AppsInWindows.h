// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android apps in Windows (#51, #53). WsaClient puts every Android app in the Start menu, in
// Settings > Apps (Installed apps, Default apps) and in Programs and Features.
//
// With the setting "AppsInWindows" off (Host::SetAppsInWindows), the background host keeps them out
// as they come:
//   - WsaClient's Start menu shortcuts move to WSA-Next's own folder (Install::HiddenShortcutsFolder),
//     where WSA-Next's apps panel still lists and starts them (Apk::LauncherApps reads it);
//   - the "Installed apps" entries get SystemComponent=1, which hides an entry from Windows' lists,
//     and their Default apps registrations wait under WSA-Next's settings
//     (Install::HideAndroidAppEntries).
// WsaClient keeps its other records (the apps' icons, link and file associations): WSA-Next's
// panel and the taskbar use them, and nothing of them shows in the Start menu or Settings. Turned
// on again, everything comes back at once, without starting Android. The apps themselves stay
// installed in Android either way.
//
// With a Start menu folder chosen for them (setting "AppsFolder", Host::SetAppsFolder), the host
// moves WsaClient's shortcuts into that folder as they come, Android's Settings and Files with them
// (Install::AppsStartMenuFolder). Hidden apps go to the hidden folder all the same, Android's
// Settings and Files with them (#138): WSA-Next's Android menu and apps panel still open both.
#pragma once
#include <filesystem>
#include <stop_token>

namespace WN::Apk {

// One pass: WsaClient's shortcuts of Android apps moved where they belong now (`hide`: the hidden
// folder; else the chosen Start menu folder, else the Start menu itself), from wherever else they
// are; the "Installed apps" entries hidden or shown with them. How many things changed.
unsigned PlaceAndroidApps(bool hide);

// A Start menu folder no longer chosen for Android apps: WsaClient's shortcuts in it go back to the
// Start menu, and the folder goes once nothing else is in it.
void ReleaseAppsFolder(const std::filesystem::path& folder);

// The background host while Android apps are hidden or kept in a folder: places them at once, and
// again each time WsaClient writes a shortcut, an entry or a registration (directory and registry
// change notifications, no polling), until `stop`. What it placed stays where it is when it ends.
void RunAppsPlacing(std::stop_token stop, bool hide);

}  // namespace WN::Apk
