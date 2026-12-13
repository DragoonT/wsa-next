// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper at work. It follows the foreground window (keymap/GameWindow.h); while an Android
// game with a key map (keymap/Profile.h) is in front, keyboard and mouse go through low-level hooks
// into the game's Mapper, and its frames go to Android's touchscreen (keymap/TouchLink.h), at most
// one per display frame (the compositor's clock), at once when no finger is down. The hooks exist
// only while such a game is in front; everything else reaches Windows untouched.
#pragma once
#include <stop_token>

namespace WN::Keymap {

// Runs on the calling thread until `stop`. Administrator (the Hyper-V socket to Android).
void RunKeymapper(std::stop_token stop);
// Repaint and remeasure any visible editor after the host reloads its language.
void NotifyLanguageChanged(unsigned long threadId);

}  // namespace WN::Keymap
