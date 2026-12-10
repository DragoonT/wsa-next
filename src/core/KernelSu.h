// WSA-Next © 2026 Marek Wesołowski - wesmar
// KernelSU-Next mode: root for Android apps through KernelSU-Next (su for the apps granted in its
// manager, App Profiles, modules such as Zygisk Next and LSPosed), the other choice next to Magisk
// mode; one of the two at a time. "0" confirmed with Windows Hello stays as it is.
//
// Its kernel part, kernelsu.ko, is in the signed system_ext image, built together with the release's
// kernel (android/tools/kernel). A release that has it names its KernelSU-Next release in the
// manifest ("kernelsu", core/Manifest.h); only then is the mode offered. WSA-Next downloads that
// very release's manager APK from GitHub (KernelSU-Next/KernelSU-Next), checks it against the
// SHA-256 GitHub lists, and keeps it in %ProgramFiles%\WSA-Next\KernelSU-Next (core/ApkStore.h).
// The background host hands it to Android, where its ksud runs with the module before zygote
// (android/device/wsa/wsa_x86_64/kernelsu). The kernel itself admits only a manager signed with
// KernelSU-Next's key.
#pragma once
#include "core/ApkStore.h"
#include "core/Manifest.h"
#include "support/Common.h"
#include <filesystem>
#include <optional>
#include <stop_token>

namespace WN::Core::KernelSu {

using Manager = ApkStore::Source;  // version = the tag ("v3.4.2"), url, size, sha256

// The KernelSU-Next release of the installed Android release (its release.json, vouched for by its
// catalog); none when the installed release does not offer KernelSU-Next mode.
[[nodiscard]] std::optional<KernelSuRelease> Installed();

// The manager APK of `release` on GitHub: KernelSU_Next_<tag>_<version>-release.apk, with the
// SHA-256 GitHub lists. When the API refuses (60 anonymous requests an hour, #80) or cannot be
// reached: the APK already kept here if it is of that release, else the release this WSA-Next
// knows, if it is that one.
Result<Manager> Find(const KernelSuRelease& release, std::stop_token stop);

// Downloads and checks it, then keeps it as the APK KernelSU-Next mode uses.
Result<> Download(const Manager& manager, const ProgressFn& progress, const LogFn& log, std::stop_token stop);

// The manager kept for KernelSU-Next mode, if its file still has the SHA-256 recorded with it.
[[nodiscard]] std::optional<ApkStore::Stored> Verified();

// The folder (%ProgramFiles%\WSA-Next\KernelSU-Next); removed with WSA-Next.
[[nodiscard]] std::filesystem::path Folder();

}  // namespace WN::Core::KernelSu
