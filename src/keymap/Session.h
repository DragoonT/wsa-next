// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper at work. It follows the foreground window (keymap/GameWindow.h); while an Android
// game with a key map (keymap/Profile.h) is in front, keyboard and mouse go through low-level hooks
// into the game's Mapper, and its frames go to Android's touchscreen (keymap/TouchLink.h), at most
// one per display frame (the compositor's clock), at once when no finger is down. The hooks exist
// only while such a game is in front; everything else reaches Windows untouched. While any Android
// app is in front the keyboard hook also takes the screenshot and mute keys (keymap/Shortcuts.h).
#pragma once
#include <stop_token>

namespace WN::Keymap {

// Runs on the calling thread until `stop`. Administrator (the Hyper-V socket to Android).
// `mapping`: the keymapper is on; off, only the screenshot and mute keys work.
void RunKeymapper(std::stop_token stop, bool mapping);
// Repaint and remeasure any visible editor after the host reloads its language.
void NotifyLanguageChanged(unsigned long threadId);
// The screenshot or mute key changed in the settings.
void NotifyKeysChanged(unsigned long threadId);

}  // namespace WN::Keymap
