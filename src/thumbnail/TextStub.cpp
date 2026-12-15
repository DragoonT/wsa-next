// WSA-Next © 2026 Marek Wesołowski - wesmar
// The thumbnail handler shows no text: the messages of the APK code it shares with WSA-Next.exe
// (src/apk) never reach anyone, so they are just their string ids, and the DLL carries neither the
// string table nor the language files.
#include "support/Text.h"

namespace WN::Text {

std::wstring Get(UINT id) { return std::format(L"#{}", id); }

LANGID SystemLanguage() { return MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US); }

namespace detail {
std::wstring VFormat(UINT id, std::wformat_args) { return Get(id); }
}  // namespace detail

}  // namespace WN::Text
