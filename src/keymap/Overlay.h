// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper's window over the game (on the session's watch thread, keymap/Session.cpp).
//
// In play it draws the key map's controls over the game, click-through; while the mouse looks
// around it also hides the cursor where the session holds it. In the editor, controls are added
// from a toolbar, dragged onto the game's buttons with the mouse and given keys by pressing them.
// The editor's tuning panel adjusts the chosen control in the same unsaved draft.
// The game stays the foreground window all along: the overlay never activates (WSA would cover an
// Android window that is not in front with its placeholder), and the editor gets its keys and the
// wheel from the session's hooks. Drawn with Direct2D into a premultiplied DIB shown with
// UpdateLayeredWindow, in the GUI's palette and fonts (gui/Theme.h).
#pragma once
#include <Windows.h>
#include "keymap/GameWindow.h"
#include "keymap/Profile.h"
#include <functional>
#include <memory>
#include <optional>

namespace WN::Keymap {

class Overlay {
public:
    // `done` runs when the editor closes: the profile to save, or nullopt when it was canceled.
    explicit Overlay(std::function<void(std::optional<Profile>)> done);
    ~Overlay();
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    // In play over `game`. `looking`: the cursor is held at `hold` (screen) for the look finger.
    // `aiming`: the skill whose key is held (its control's index, -1: none), its range drawn.
    // `cameraOff`: a line at the top says which key turns the camera on.
    void Play(const GameWindow& game, const Profile& profile, bool enabled, bool looking, POINT hold, int aiming, bool cameraOff);
    void Hide();

    // The editor for `profile` over `game`; Follow moves it with the game (or shows it again).
    void Edit(const GameWindow& game, Profile profile);
    void Follow(const GameWindow& game);
    void RefreshLabels();
    [[nodiscard]] bool Editing() const noexcept;
    [[nodiscard]] std::wstring EditedPackage() const;  // empty when not editing
    // Ends the editor as if Save or Cancel was clicked.
    void Finish(bool save);
    // The editor's keyboard and wheel, from the session's hooks; true when taken.
    bool EditorKey(unsigned key, bool down, unsigned mods = 0);
    void EditorPad(unsigned key);
    bool EditorWheel(POINT screen, int delta);

    struct Impl;

private:
    std::unique_ptr<Impl> m;
};

}  // namespace WN::Keymap
