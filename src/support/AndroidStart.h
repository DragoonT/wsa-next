// WSA-Next © 2026 Marek Wesołowski - wesmar
// How far Android's start is. The background host sees it (host/AndroidLock.cpp): WSA's VM appears,
// Android answers, its boot is complete, Microsoft's SystemApp is ready. It keeps the step in
// HKCU and signals the window (support/HostEvents.h), which shows it after a Launch.
#pragma once
#include "support/Settings.h"
#include <Windows.h>

namespace WN {

enum class StartStep : DWORD { None, System, Services, Apps, Locked, Ready };

inline constexpr wchar_t kStartStep[] = L"AndroidStartStep";
inline constexpr wchar_t kStartBegan[] = L"AndroidStartBegan";      // the low half of GetTickCount64
inline constexpr wchar_t kStartSeconds[] = L"AndroidStartSeconds";  // what the last finished start took

// No start takes longer: a step older than this was left by a host that was ended, or belongs to a
// VM that WSA started ahead and holds until an app opens.
inline constexpr DWORD kLongestStartSeconds = 15 * 60;

struct AndroidStart {
    StartStep step = StartStep::None;
    DWORD seconds = 0;  // so far
    DWORD last = 0;     // the last finished start on this PC; 0: none yet
};

inline AndroidStart ReadAndroidStart() {
    AndroidStart start;
    start.last = Settings::ReadDword(kStartSeconds, 0);
    start.step = static_cast<StartStep>(Settings::ReadDword(kStartStep, 0));
    start.seconds = (static_cast<DWORD>(GetTickCount64()) - Settings::ReadDword(kStartBegan, 0)) / 1000;
    const bool under = start.step == StartStep::System || start.step == StartStep::Services || start.step == StartStep::Apps;
    if (start.step > StartStep::Ready || (under && start.seconds > kLongestStartSeconds)) start.step = StartStep::None;
    return start;
}

}  // namespace WN
