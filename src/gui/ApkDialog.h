// WSA-Next © 2026 Marek Wesołowski - wesmar
// "WSA-Next.exe open-apk <file>", what a double click on an .apk, .apks, .apkm or .xapk file runs: the
// app's name, package and version with a question, then a progress bar while it installs, then
// the app to open. Not elevated: the background host takes it to Android.
#pragma once
#include <string>

namespace WN::Ui {

int InstallApkDialog(const std::wstring& file);

}  // namespace WN::Ui
