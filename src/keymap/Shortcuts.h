// WSA-Next © 2026 Marek Wesołowski - wesmar
// Two keys of the user's over an Android window in front (D#216): a picture of the app, saved as
// PNG at Android's own resolution, and WSA's sound turned off and on again in Windows. The
// keymapper's keyboard hook (keymap/Session.cpp) takes the keys; the work runs on a thread of its
// own here, never on the hook's.
//
// The picture is Android's part of the window: WsaClient's caption is cut off (GameWindow::content),
// and WSA gives every monitor an Android display that covers it pixel for pixel, so the window's
// physical pixels are Android's. PrintWindow takes it from WsaClient's window alone (its
// DirectComposition content too), so the keymapper's overlay and windows in front of it are not in it.
//
// The sound is WsaClient's: it plays everything Android plays. Muting sets the mute of its audio
// sessions on every playback device, the one Windows' volume mixer shows; while WSA is muted, a
// session WsaClient opens later (another device, Android started again) is muted as it appears.
#pragma once
#include "keymap/GameWindow.h"
#include "keymap/Profile.h"
#include "support/Common.h"
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace WN::Keymap {

// A shortcut's key from its name as key maps write it ("Ctrl+Shift+S", "F11"): a key alone or with
// Ctrl and Shift; not Alt, the Windows key, a mouse or controller button, nor the key map editor's
// Ctrl+Shift+K. The key 0 when the name is not such a key.
Chord ShortcutChord(std::wstring_view name);

// The Android app's window in front, or the one nearest the top of the others: nullopt when no
// Android window is shown. Measured at once (it waits for WsaClient): for a command, never for the
// keymapper's thread.
std::optional<GameWindow> TopAndroidWindow();

// The picture of `game` in `folder` (made if missing): "<window title> <date> <time>.png".
Result<std::filesystem::path> SaveScreenshot(const GameWindow& game, const std::filesystem::path& folder);

// WSA's sound in Windows, once (a command): `muted` for every audio session WsaClient has now;
// nullopt turns it the other way (muted when any of them plays). The new state; an error when
// WsaClient has no audio session (Android has played nothing yet, or WSA does not run).
Result<bool> SetWsaMuted(std::optional<bool> muted);

// The keys' work for the keymapper: queued from its thread, done on a thread of its own. Their
// outcome is a notification from the host's icon.
class Shortcuts {
public:
    Shortcuts();
    ~Shortcuts();
    Shortcuts(const Shortcuts&) = delete;
    Shortcuts& operator=(const Shortcuts&) = delete;

    void Screenshot(const GameWindow& game);
    void ToggleMute();

private:
    struct Worker;
    std::unique_ptr<Worker> m_worker;
};

}  // namespace WN::Keymap
