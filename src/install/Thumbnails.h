// WSA-Next © 2026 Marek Wesołowski - wesmar
// Explorer shows Android apps (.apk, .apks, .apkm, .xapk) with their own icons through
// WsaApkThumb.dll (src/thumbnail), a thumbnail handler that runs in Explorer's dllhost surrogates.
// WSA-Next Setup installs and registers it itself (build_msi.ps1). Without Setup (WSA-Next.zip),
// WSA-Next copies the DLL from beside itself into %ProgramFiles%\WSA-Next with WSA-Next.exe and
// registers it the same way, for every user; removing WSA-Next unregisters and deletes it.
#pragma once
#include <filesystem>

namespace WN::Install {

inline constexpr wchar_t kThumbnailDll[] = L"WsaApkThumb.dll";

// The handler `dll` registered for the machine (HKLM), and Explorer told to read the file types
// again. False when the registry refused it.
bool RegisterThumbnails(const std::filesystem::path& dll);

// The registration removed when it is `dll`'s (not another copy's, such as Setup's), Explorer told,
// and the surrogates holding `dll` ended, so that the file can go.
void UnregisterThumbnails(const std::filesystem::path& dll);

// Ends the dllhost surrogates that keep `dll` loaded (Explorer starts new ones when it needs them).
// Other programs that load the DLL themselves (file managers) are left alone.
void ReleaseThumbnailHandler(const std::filesystem::path& dll);

}  // namespace WN::Install
