// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <dwmapi.h>
#include "keymap/Session.h"
#include "bluetooth/Log.h"
#include "host/Host.h"
#include "keymap/GameWindow.h"
#include "keymap/Mapper.h"
#include "keymap/Overlay.h"
#include "keymap/Shortcuts.h"
#include "keymap/TouchLink.h"
#include "support/Handle.h"
#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#pragma comment(lib, "dwmapi.lib")

namespace WN::Keymap {
namespace {

constexpr UINT kOverlayUpdate = WM_APP + 1;
constexpr UINT kToggleEditor = WM_APP + 2;
constexpr UINT kEditorKey = WM_APP + 3;
constexpr UINT kEditorWheel = WM_APP + 4;
constexpr UINT kLanguageChanged = WM_APP + 5;
constexpr UINT kPadInput = WM_APP + 6;
constexpr UINT kScreenshot = WM_APP + 7;   // the screenshot key over the window in wParam
constexpr UINT kMute = WM_APP + 8;         // the mute key
constexpr UINT kKeysChanged = WM_APP + 9;  // the settings of the two keys (and the mouse's) changed
constexpr UINT kCaptureChanged = WM_APP + 10;  // Android's pointer capture began (wParam 1) or ended (0)
constexpr UINT kCaptureUpdate = WM_APP + 11;   // the free cursor's key went down or up, the key map's camera on or off

// Held, it gives the cursor back while an app has the mouse (the key map's default free cursor).
constexpr unsigned kCaptureFreeKey = VK_LMENU;

struct PadSample {
    HWND foreground;
    PadState state;
};

struct Session {
    std::mutex lock;
    // Connected from the first game with a key map on (under lock to create; kept to the end).
    std::unique_ptr<TouchLink> link;
    std::optional<GameWindow> game;  // the Android app in front (under lock)
    std::unique_ptr<Mapper> mapper;  // its key map, if it has one (under lock)
    KernelHandle input{CreateEventW(nullptr, FALSE, FALSE, nullptr)};  // the mapper changed
    KernelHandle stopped{CreateEventW(nullptr, TRUE, FALSE, nullptr)};

    // The watch thread's own: the hooks, the WinEvent notices and the overlay run on it.
    std::unique_ptr<Overlay> overlay;
    HHOOK keyboard = nullptr, mouse = nullptr;
    bool holding = false;  // the cursor is held for the look finger
    POINT hold{};
    std::bitset<256> held;  // keys down now, as the hook saw them (Ctrl and Shift make combinations)
    bool modAlone = false;  // the editor: Ctrl or Shift is held and no other key came meanwhile
    bool altAlone = false;       // the editor binds Alt only if no other key came meanwhile
    bool editorChord = false;    // K belongs to the editor until its physical release
    bool overlayPending = false;
    UINT_PTR editGeneration = 0;
    HWND frontWindow = nullptr;
    bool pointerDown = false;     // the free cursor's finger is down: its release is ours, wherever it happens
    std::bitset<256> passedDown;  // keys and buttons whose press the game saw: their release is its too
    std::array<unsigned, 13> keypad{};  // the numeric keypad's keys that are down, as what they went down (KeypadKey)
    std::bitset<8> mouseTaken;    // mouse buttons the key map took over the game: their release is its, wherever it happens
    std::wstring front;           // the package in front, empty when none
    std::mutex padLock;            // controller reader to the watch thread, never the input hooks
    std::deque<PadSample> padSamples;
    PadState padSeen;              // watch thread only
    std::uint64_t padBlocked = 0;
    bool padLeftBlocked = false, padRightBlocked = false;
    bool mapping = true;           // the keymapper is on (off: only the two keys below)
    DWORD watchThread = 0;         // the thread of the hooks and the overlay
    // The relative mouse (#140, setting "NativeMouse"): while an app in Android has pointer
    // capture and its window is in front, the cursor is held and hidden like for the look finger,
    // and the mouse goes to Android as a mouse (TouchLink::SendMouse), not to WsaClient.
    bool nativeMouse = false;      // the setting
    bool androidCapture = false;   // an app in Android has pointer capture (the link says)
    bool capturing = false;        // the mouse is Android's now
    bool captureFreed = false;     // the free cursor's key is held
    bool camera = false;           // the key map's camera is on: the mouse is its, and Android has none (OfferMouse)
    bool cameraLogged = false;     // as the log has it
    // The camera goes off when its game leaves the front: the game's menus need the cursor. With the
    // setting "KeepCamera" the game finds it as it was left, in the same window: a game started again
    // has a new one, and begins in its menus.
    bool keepCamera = false;       // the setting
    std::map<std::wstring, HWND> cameraLeft;  // the windows left with the camera on, by package
    bool cameraHint = false;       // the camera is off since the game came to the front: the overlay names its key
    std::uint8_t captureButtons = 0;
    std::uint8_t captureHeldBefore = 0;  // buttons held when it began: their press went to WsaClient, so does their release
    // Buttons Android had when the mouse stopped being its (the app let go, the free cursor's key):
    // their press went to Android. Still held when the app takes the mouse back, they are Android's
    // again; let go meanwhile, their release is nobody's. A game that lets go of the mouse for a
    // moment every few seconds (#232) no longer drops the held fire button.
    std::uint8_t releasedButtons = 0;
    int wheelRest = 0, hwheelRest = 0;  // parts of a notch (high-resolution wheels)
    Chord screenshotKey, muteKey;  // keymap/Shortcuts.h; the watch thread's own (the hook runs on it)
    unsigned shortcutHeld = 0;     // a shortcut's key, swallowed until its physical release
    std::unique_ptr<Shortcuts> shortcuts;
};
Session* g_session = nullptr;

bool MouseKey(unsigned key) noexcept {
    return key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

// A screen point as a place in the game, 0..1 across it.
Point InGame(const RECT& content, POINT pt) {
    const double width = content.right - content.left, height = content.bottom - content.top;
    if (width <= 0 || height <= 0) return {};
    return {std::clamp((pt.x - content.left + 0.5) / width, 0.0, 1.0), std::clamp((pt.y - content.top + 0.5) / height, 0.0, 1.0)};
}

// Releases can happen on a different foreground window or on the secure desktop. Recover
// the modifiers Windows actually saw (not the ones the keymap swallowed). In particular,
// a quick Alt+Tab round-trip can leave the same game in front by the next WinEvent refresh.
void ForgetReleasedModifiers(Session& s) {
    for (const unsigned key : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN}) {
        if (s.held.test(key) && s.passedDown.test(key) && !(GetAsyncKeyState(static_cast<int>(key)) & 0x8000)) {
            s.held.reset(key);
            s.passedDown.reset(key);
            s.modAlone = s.altAlone = false;
            if (KeyMatches(VK_MENU, key) || key == kSprintKey) {
                const std::lock_guard guard(s.lock);
                if (s.mapper) {
                    if (key == kSprintKey) s.mapper->SprintHeld(false);
                    else s.mapper->Button(key, false);
                }
            }
        }
    }
}

// Ctrl and Shift held now (kCtrl, kShift), either side.
unsigned Mods(const Session& s) noexcept {
    return (s.held[VK_LCONTROL] || s.held[VK_RCONTROL] || s.held[VK_CONTROL] ? kCtrl : 0u) |
           (s.held[VK_LSHIFT] || s.held[VK_RSHIFT] || s.held[VK_SHIFT] ? kShift : 0u);
}

// The editor is open for the app in front.
bool EditingFront(const Session& s) { return s.overlay->Editing() && !s.front.empty() && s.overlay->EditedPackage() == s.front; }

// The key map of the game that had the front goes: whether its camera was on, for TakeCamera (under
// s.lock). While the game's editor is open that was noted when it opened.
void LeaveCamera(Session& s, const std::wstring& package, HWND window) {
    if (!s.mapper || s.overlay->EditedPackage() == package) return;
    if (s.mapper->CameraOn()) s.cameraLeft[package] = window;
    else s.cameraLeft.erase(package);
}

// The key map in play is new, or its editor closed: with the setting on the camera is as it was left
// (under s.lock). A button held beside the game's picture moves or closes its window and needs the
// cursor.
void TakeCamera(Session& s) {
    if (!s.mapper || !s.game || s.overlay->EditedPackage() == s.game->package) return;
    if (const auto left = s.cameraLeft.find(s.game->package); left != s.cameraLeft.end()) {
        const bool same = left->second == s.game->window;
        s.cameraLeft.erase(left);
        POINT pt{};
        const bool held = ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0;
        if (s.keepCamera && same && !(held && GetCursorPos(&pt) && !PtInRect(&s.game->content, pt))) s.mapper->KeepCamera();
    }
    s.cameraHint = s.mapper->profile().Looks() && !s.mapper->CameraOn();
}

// "9 controls, camera key Grave", for the log.
std::string Described(const Profile& profile) {
    const auto look = std::ranges::find(profile.controls, ControlKind::Look, &Control::kind);
    return std::format("{} controls, {}", profile.controls.size(),
                       look == profile.controls.end() ? "no camera" : "camera key " + (look->key ? ToUtf8(KeyName(look->key)) : "none"));
}

// The screenshot and mute keys as the settings have them now (keymap/Shortcuts.h).
void ReadKeys(Session& s) {
    s.screenshotKey = ShortcutChord(Host::ScreenshotKey());
    s.muteKey = ShortcutChord(Host::MuteKey());
}

// The user's shortcut pressed now over the app in front: its message, 0 for none. With exactly its
// Ctrl and Shift, and never with Alt (Windows' combinations and the free cursor's key).
UINT ShortcutPressed(const Session& s, unsigned key, bool altContext) {
    if (altContext || s.held[VK_LMENU] || s.held[VK_RMENU] || s.held[VK_MENU]) return 0;
    const unsigned mods = Mods(s);
    const auto is = [&](const Chord& chord) { return chord.key && KeyMatches(chord.key, key) && chord.mods == mods; };
    if (is(s.screenshotKey)) return kScreenshot;
    if (is(s.muteKey)) return kMute;
    return 0;
}

void BlockHeldPad(Session& s) {
    s.padBlocked = s.padSeen.buttons;
    s.padLeftBlocked = s.padSeen.left != PadStick{};
    s.padRightBlocked = s.padSeen.right != PadStick{};
}

void QueuePad(Session& s, DWORD thread, const PadState& state) {
    const PadSample sample{GetForegroundWindow(), state};
    const std::lock_guard guard(s.padLock);
    // Keep button edges, even when a short press and its release arrive before the next render.
    // Analog-only changes can be coalesced, and an overloaded queue fails neutral instead of
    // retaining a press whose release may have been dropped.
    if (!s.padSamples.empty() && s.padSamples.back().foreground == sample.foreground && s.padSamples.back().state.buttons == state.buttons) {
        s.padSamples.back() = sample;
    } else if (s.padSamples.size() >= 64) {
        s.padSamples.clear();
        s.padSamples.push_back({sample.foreground, {}});
    } else {
        if (s.padSamples.empty() && !PostThreadMessageW(thread, kPadInput, 0, 0)) return;
        s.padSamples.push_back(sample);
    }
}

void HandlePad(Session& s) {
    std::deque<PadSample> samples;
    {
        const std::lock_guard guard(s.padLock);
        samples.swap(s.padSamples);
    }
    bool wake = false;
    for (const auto& sample : samples) {
        const auto pressed = sample.state.buttons & ~s.padSeen.buttons;
        s.padSeen = sample.state;
        if (!s.frontWindow || sample.foreground != s.frontWindow || GetForegroundWindow() != s.frontWindow) {
            BlockHeldPad(s);
            continue;
        }
        s.padBlocked &= sample.state.buttons;
        s.padLeftBlocked = s.padLeftBlocked && sample.state.left != PadStick{};
        s.padRightBlocked = s.padRightBlocked && sample.state.right != PadStick{};
        if (EditingFront(s)) {
            if (const auto fresh = pressed & ~s.padBlocked; fresh)
                s.overlay->EditorPad(kPadKeyBase + static_cast<unsigned>(std::countr_zero(fresh)));
            continue;
        }
        PadState effective = sample.state;
        effective.buttons &= ~s.padBlocked;
        if (s.padLeftBlocked) effective.left = {};
        if (s.padRightBlocked) effective.right = {};
        const std::lock_guard guard(s.lock);
        if (s.mapper && s.game) {
            s.mapper->Gamepad(effective);
            wake = true;
        }
    }
    if (wake) SetEvent(s.input.get());
}

// What the overlay shows: the editor, the key map in play, or nothing.
void ShowOverlay(Session& s) {
    std::optional<GameWindow> game;
    std::optional<Profile> profile;
    bool enabled = false;
    int aiming = -1;
    {
        const std::lock_guard guard(s.lock);
        game = s.game;
        if (s.mapper) {
            profile = s.mapper->profile();
            enabled = s.mapper->Enabled();
            aiming = s.mapper->AimingSkill();
        }
    }
    if (s.overlay->Editing()) {
        if (game && EditingFront(s)) s.overlay->Follow(*game);
        else s.overlay->Hide();
        return;
    }
    if (game && s.capturing && !(profile && enabled)) {
        // Over the whole game, drawing nothing: the cursor rests on it, hidden (Overlay::Play). With a
        // key map in play its hints stay: a game that lets go of the mouse for a moment every few
        // seconds made them blink (#293).
        Profile cover;
        cover.package = game->package;
        cover.hints = false;
        s.overlay->Play(*game, cover, true, true, s.hold, -1, false);
    } else if (game && profile) {
        s.overlay->Play(*game, *profile, enabled, s.holding, s.hold, aiming, s.cameraHint);
    } else {
        s.overlay->Hide();
    }
}

void QueueOverlay(Session& s) {
    if (!s.overlayPending)
        s.overlayPending = PostThreadMessageW(GetCurrentThreadId(), kOverlayUpdate, 0, 0) != FALSE;
}

void QueueEditorKey(Session& s, unsigned key, unsigned mods = 0) {
    PostThreadMessageW(GetCurrentThreadId(), kEditorKey, key | (static_cast<WPARAM>(mods) << 16),
                       static_cast<LPARAM>(s.editGeneration));
}

// The cursor stays in the middle of the game while the mouse looks around: the hook takes every
// movement, so the cursor does not move and each one is the distance from there. The overlay
// owns the pixel it rests on, which hides it.
void HoldCursor(Session& s) {
    bool camera = false, looking = false;
    RECT content{};
    {
        const std::lock_guard guard(s.lock);
        camera = s.mapper && s.game && s.mapper->CameraOn();
        looking = (s.mapper && s.game && s.mapper->Looking()) || (s.capturing && s.game);
        if (s.game) content = s.game->content;
    }
    if (camera != s.camera) {  // decided anew whose the mouse is, as a message: the hook calls this too
        s.camera = camera;
        if (camera) s.cameraHint = false;
        PostThreadMessageW(GetCurrentThreadId(), kCaptureUpdate, 0, 0);
    }
    looking = looking && !EditingFront(s);
    if (looking == s.holding) return;
    s.holding = looking;
    if (looking) s.hold = {content.left + (content.right - content.left) / 2, content.top + (content.bottom - content.top) / 2};
    if (looking) SetCursorPos(s.hold.x, s.hold.y);
}

void Hook(Session& s);

// The link to Android's touchscreen, made on first need (under s.lock). Pointer capture's changes
// come to the watch thread as messages.
void EnsureLinkLocked(Session& s) {
    if (s.link) return;
    s.link = std::make_unique<TouchLink>([thread = s.watchThread](bool captured) {
        PostThreadMessageW(thread, kCaptureChanged, captured ? 1 : 0, 0);
    });
    s.link->SetMouseDevice(s.nativeMouse && !s.camera);
}

// Android's own mouse is there while the setting is on and the key map's camera is off. The camera is
// a finger, and a game that sees a mouse may take the mouse and stop looking at touches: with both,
// the player's camera key seemed dead in ReStrike (#293). While the camera is on the game is played
// as on a phone, the same as with the setting off; its key gives the mouse back.
void OfferMouse(Session& s) {
    const std::lock_guard guard(s.lock);
    if (s.nativeMouse) EnsureLinkLocked(s);
    if (s.link) s.link->SetMouseDevice(s.nativeMouse && !s.camera);
}

// Whether the mouse is Android's now: an app there has pointer capture, its window is in front, the
// editor is closed, the free cursor's key is not held and the key map's camera is off (OfferMouse).
// True when that changed.
bool CaptureChanged(Session& s) {
    if (s.captureFreed && !(GetAsyncKeyState(kCaptureFreeKey) & 0x8000)) s.captureFreed = false;  // let go elsewhere
    bool want = s.nativeMouse && s.androidCapture && !s.captureFreed && !s.camera && s.frontWindow &&
                s.frontWindow == GetForegroundWindow() && !EditingFront(s);
    {
        const std::lock_guard guard(s.lock);
        want = want && s.game && s.link;
        if (want == s.capturing) return false;
        if (!want && s.captureButtons && s.link) s.link->SendMouse({});  // no button stays held in Android
    }
    const std::uint8_t had = s.captureButtons;
    s.capturing = want;
    s.captureButtons = 0;
    s.captureHeldBefore = 0;
    if (!want) {
        // Only while the same window stays in front: another window's presses are not Android's.
        s.releasedButtons = s.frontWindow && s.frontWindow == GetForegroundWindow() ? had : 0;
    } else {
        // A button Android had before the app let go and still held (its release clears it from
        // releasedButtons) is Android's again, pressed at once. Windows does not know it is down:
        // the hook took its press, so GetAsyncKeyState says up.
        s.captureButtons = s.releasedButtons;
        // An app may ask for the mouse when a button goes down (a click into the game): WsaClient
        // has that press as a finger, and only its release lifts it.
        constexpr std::pair<int, std::uint8_t> kButtons[] = {{VK_LBUTTON, Touch::kMouseLeft}, {VK_RBUTTON, Touch::kMouseRight},
                                                             {VK_MBUTTON, Touch::kMouseMiddle}, {VK_XBUTTON1, Touch::kMouseBack},
                                                             {VK_XBUTTON2, Touch::kMouseForward}};
        for (const auto& [key, bit] : kButtons) {
            if (!(s.releasedButtons & bit) && (GetAsyncKeyState(key) & 0x8000)) s.captureHeldBefore |= bit;
        }
        s.releasedButtons = 0;
        if (s.captureButtons) {
            Touch::MouseReport report;
            report.buttons = s.captureButtons;
            const std::lock_guard guard(s.lock);
            if (s.link) s.link->SendMouse(report);
        }
    }
    s.wheelRest = s.hwheelRest = 0;
    return true;
}

// Between two captures: the release of a button Android had is nobody's (Android was told when the
// app let go, WsaClient never saw it go down), a new press is WsaClient's. True when taken.
bool ReleasedButton(Session& s, WPARAM message, const MSLLHOOKSTRUCT& m) {
    std::uint8_t bit = 0;
    bool down = false;
    switch (message) {
    case WM_LBUTTONDOWN: down = true; [[fallthrough]];
    case WM_LBUTTONUP: bit = Touch::kMouseLeft; break;
    case WM_RBUTTONDOWN: down = true; [[fallthrough]];
    case WM_RBUTTONUP: bit = Touch::kMouseRight; break;
    case WM_MBUTTONDOWN: down = true; [[fallthrough]];
    case WM_MBUTTONUP: bit = Touch::kMouseMiddle; break;
    case WM_XBUTTONDOWN: down = true; [[fallthrough]];
    case WM_XBUTTONUP: bit = HIWORD(m.mouseData) == XBUTTON2 ? Touch::kMouseForward : Touch::kMouseBack; break;
    default: return false;
    }
    if (!(s.releasedButtons & bit)) return false;
    s.releasedButtons = static_cast<std::uint8_t>(s.releasedButtons & ~bit);
    return !down;
}

void UpdateCapture(Session& s) {
    OfferMouse(s);
    if (!CaptureChanged(s)) return;
    Hook(s);
    HoldCursor(s);
    ShowOverlay(s);
}

// The settings of the mouse in games, applied: Android gets its mouse (or loses it) through the link.
void ReadMouse(Session& s) {
    s.keepCamera = Host::KeepCameraEnabled();
    const bool on = Host::NativeMouseEnabled();
    if (on != s.nativeMouse) Bt::Log("keymapper: Android's mouse for games that capture it {}", on ? "on" : "off");
    s.nativeMouse = on;
    UpdateCapture(s);
}

// The mouse while an app in Android has it: the movement from the held cursor, the wheels in whole
// notches and the buttons go to Android's mouse; WsaClient gets nothing but the release of a button
// it saw go down. True when taken.
bool CaptureMouse(Session& s, WPARAM message, const MSLLHOOKSTRUCT& m) {
    Touch::MouseReport report;
    std::uint8_t bit = 0;
    bool down = false;
    switch (message) {
    case WM_MOUSEMOVE:
        report.dx = static_cast<std::int16_t>(std::clamp<LONG>(m.pt.x - s.hold.x, -32767, 32767));  // physical pixels
        report.dy = static_cast<std::int16_t>(std::clamp<LONG>(m.pt.y - s.hold.y, -32767, 32767));
        if (!report.dx && !report.dy) return true;
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        int& rest = message == WM_MOUSEWHEEL ? s.wheelRest : s.hwheelRest;
        rest += static_cast<short>(HIWORD(m.mouseData));
        const int notches = rest / WHEEL_DELTA;
        if (!notches) return true;
        rest -= notches * WHEEL_DELTA;
        (message == WM_MOUSEWHEEL ? report.wheel : report.hwheel) = static_cast<std::int8_t>(std::clamp(notches, -127, 127));
        break;
    }
    case WM_LBUTTONDOWN: down = true; [[fallthrough]];
    case WM_LBUTTONUP: bit = Touch::kMouseLeft; break;
    case WM_RBUTTONDOWN: down = true; [[fallthrough]];
    case WM_RBUTTONUP: bit = Touch::kMouseRight; break;
    case WM_MBUTTONDOWN: down = true; [[fallthrough]];
    case WM_MBUTTONUP: bit = Touch::kMouseMiddle; break;
    case WM_XBUTTONDOWN: down = true; [[fallthrough]];
    case WM_XBUTTONUP: bit = HIWORD(m.mouseData) == XBUTTON2 ? Touch::kMouseForward : Touch::kMouseBack; break;
    default: return true;
    }
    if (bit && !down && (s.captureHeldBefore & bit)) {
        s.captureHeldBefore = static_cast<std::uint8_t>(s.captureHeldBefore & ~bit);
        return false;
    }
    if (bit && down) s.captureHeldBefore = static_cast<std::uint8_t>(s.captureHeldBefore & ~bit);
    if (bit) s.captureButtons = static_cast<std::uint8_t>(down ? (s.captureButtons | bit) : (s.captureButtons & ~bit));
    report.buttons = s.captureButtons;
    const std::lock_guard guard(s.lock);
    if (s.link) s.link->SendMouse(report);
    return true;
}

// Ctrl+Shift+K: the editor for the app in front opens, or closes saving.
void ToggleEditor(Session& s) {
    if (s.overlay->Editing()) {
        s.overlay->Finish(true);
        return;
    }
    std::optional<GameWindow> game;
    {
        const std::lock_guard guard(s.lock);
        game = s.game;
        if (s.game) LeaveCamera(s, s.game->package, s.game->window);
        if (s.mapper) s.mapper->Reset();  // its fingers are lifted while the key map is edited
        s.pointerDown = false;
        s.modAlone = false;
    }
    if (!game) return;
    auto profile = LoadProfile(game->package);
    if (!profile && GetFileAttributesW((ProfileFolder() / (game->package + L".json")).c_str()) != INVALID_FILE_ATTRIBUTES)
        Bt::Log("keymapper: {} - editing a new key map", ToUtf8(profile.error()));
    Profile edited = profile ? std::move(*profile) : Profile{};
    edited.package = game->package;
    Bt::Log("keymapper: editing the key map of {}", ToUtf8(game->package));
    ++s.editGeneration;
    s.overlay->Edit(*game, std::move(edited));
    UpdateCapture(s);  // the mouse is the editor's: left with a game that had it, the editor took no click
    HoldCursor(s);
    ShowOverlay(s);
    Hook(s);
    SetEvent(s.input.get());
}

// The editor closed: a saved key map is in play at once.
void EditorDone(Session& s, std::optional<Profile> saved) {
    ++s.editGeneration;
    BlockHeldPad(s);
    if (saved) {
        if (auto r = SaveProfile(*saved); !r) {
            Bt::Log("keymapper: the key map was not saved: {}", ToUtf8(r.error()));
        } else {
            Bt::Log("keymapper: key map of {} saved ({})", ToUtf8(saved->package), Described(*saved));
            const std::lock_guard guard(s.lock);
            if (s.game && s.game->package == saved->package) {
                EnsureLinkLocked(s);
                s.link->SetTarget(s.game->package);
                s.link->ReleaseAll();  // the old key map's fingers go with it
                s.mapper = std::make_unique<Mapper>(std::move(*saved));
            }
        }
    }
    {
        const std::lock_guard guard(s.lock);
        TakeCamera(s);
    }
    Hook(s);
    HoldCursor(s);
    UpdateCapture(s);  // and back to the game that wants it
    ShowOverlay(s);
    SetEvent(s.input.get());
}

// A key for the editor, which binds it to the chosen control, except Windows' own: the Windows key
// and whatever is pressed with it (Win+D, Win+Tab), Alt+Tab, Alt+Esc and Alt+F4. Switching away
// keeps the editor open for when the game comes back. Alt itself reaches Windows and binds on its
// release, when no other key came while it was held. Ctrl and Shift do the same, as a key pressed
// while they are held binds the combination (Ctrl+Q, #155). True when Windows must not see the key.
bool EditorTakes(Session& s, unsigned key, bool down, bool repeat) {
    if (KeyMatches(VK_MENU, key)) {
        if (down) {
            if (!repeat) s.altAlone = true;
            s.modAlone = false;  // AltGr is LCtrl with RAlt: it binds RAlt, not the Ctrl
        } else {
            if (s.altAlone) QueueEditorKey(s, key);
            s.altAlone = false;
        }
        return false;
    }
    if (down) s.altAlone = false;
    if (ModifierKey(key)) {
        if (down && !repeat) {  // alone when no other Ctrl or Shift is down (two together bind nothing)
            constexpr unsigned kModifiers[] = {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT};
            s.modAlone = std::ranges::none_of(kModifiers, [&](unsigned other) { return other != key && s.held.test(other); });
        } else if (!down) {
            const bool bind = s.modAlone;
            s.modAlone = false;
            if (bind) QueueEditorKey(s, key);
        }
        return true;
    }
    if (down) {
        s.modAlone = false;
        if (!repeat) QueueEditorKey(s, key, Mods(s));
    }
    return true;
}

// A key or button through the editor or the mapper; true when the game must not see it.
bool Through(Session& s, unsigned key, bool down, bool altContext = false) {
    ForgetReleasedModifiers(s);
    const bool repeat = down && key < s.held.size() && s.held.test(key);  // the keyboard's auto-repeat
    if (key < s.held.size()) s.held.set(key, down);
    if (key == kCaptureFreeKey && s.nativeMouse && s.androidCapture && down != s.captureFreed) {
        // The cursor comes back while the key is held (it still reaches the game); not here: the
        // hook must not move the cursor or draw.
        s.captureFreed = down;
        PostThreadMessageW(GetCurrentThreadId(), kCaptureUpdate, 0, 0);
    }
    bool taken = false;
    const bool altKey = KeyMatches(VK_MENU, key);
    const bool winKey = key == VK_LWIN || key == VK_RWIN;
    const bool shell = !MouseKey(key) && (winKey || s.held[VK_LWIN] || s.held[VK_RWIN] ||
        (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000) ||
        ((altContext || s.held[VK_LMENU] || s.held[VK_RMENU] || s.held[VK_MENU]) &&
         (key == VK_TAB || key == VK_ESCAPE || key == VK_F4)) ||
        (key == VK_ESCAPE && (Mods(s) & kCtrl)));
    // Only the first press toggles; the keyboard's auto-repeat is swallowed. K held a little longer
    // toggled the editor some 30 times a second, so it flashed and ended open or closed by chance
    // (#177, #179), and its repeats must not bind Ctrl+Shift+K in the editor either.
    if (key == 'K' && s.editorChord) {
        s.editorChord = down;
        taken = true;
    } else if (s.shortcutHeld && key == s.shortcutHeld) {  // its auto-repeat and its release are the shortcut's too
        if (!down) s.shortcutHeld = 0;
        taken = true;
    } else if (shell) {
        // Windows combinations win over a profile binding, even in the editor and even if Tab
        // is mapped. LLKHF_ALTDOWN also covers Alt pressed before the hook was installed.
        s.modAlone = s.altAlone = false;
        if (!down && !winKey && key < s.passedDown.size() && !s.passedDown.test(key) && !EditingFront(s)) {
            // A plain mapped key can be held when Alt goes down. Its release still lifts
            // the mapped finger even though the shortcut itself belongs to Windows.
            const std::lock_guard guard(s.lock);
            if (s.mapper) s.mapper->Button(key, false, Mods(s));
        }
    } else if (down && s.mapping && key == 'K' && Mods(s) == (kCtrl | kShift) &&
               !altContext && !s.held[VK_LMENU] && !s.held[VK_RMENU] && !s.held[VK_MENU] && s.frontWindow) {
        if (!repeat) s.editorChord = PostThreadMessageW(GetCurrentThreadId(), kToggleEditor,
                                                      reinterpret_cast<WPARAM>(s.frontWindow), 0) != FALSE;
        taken = s.editorChord;
    } else if (const UINT shortcut = down && !repeat && !EditingFront(s) ? ShortcutPressed(s, key, altContext) : 0) {
        // The game never sees the key (the editor binds it like any other key while it is open).
        // The picture and the sound are the shortcuts' thread's work, never the hook's.
        PostThreadMessageW(GetCurrentThreadId(), shortcut, reinterpret_cast<WPARAM>(s.frontWindow), 0);
        s.shortcutHeld = key;
        taken = true;
    } else if (EditingFront(s)) {
        if (!MouseKey(key)) {
            taken = EditorTakes(s, key, down, repeat);
        } else if (down) {
            s.modAlone = s.altAlone = false;  // a click binds its button: the modifier held meanwhile is not bound after it
        }  // clicks go to the overlay itself
    } else {
        const std::lock_guard guard(s.lock);
        if (s.mapper && s.game) {
            // Walking and skills aim at the cursor (the hook's thread is per-monitor aware: physical pixels).
            if (POINT pt{}; GetCursorPos(&pt)) s.mapper->Cursor(InGame(s.game->content, pt));
        }
        if (s.mapper) {
            s.mapper->SprintHeld(s.held[kSprintKey]);
            taken = s.mapper->Button(key, down, Mods(s)) && !altKey;
        }
    }
    if (key < s.passedDown.size()) {
        if (down && !taken) s.passedDown.set(key);
        if (!down && s.passedDown.test(key)) {  // pressed before the key map took the key: no stuck key in the game
            s.passedDown.reset(key);
            taken = false;
        }
    }
    SetEvent(s.input.get());
    HoldCursor(s);
    QueueOverlay(s);  // rendering and profile I/O must never run inside the input hook
    return taken;
}

// An injected mouse is not the user's: the cursor the host moves itself comes back injected. Debug
// builds take what a test sends with SendInput and this mark in dwExtraInfo.
#ifdef _DEBUG
constexpr bool TestInput(ULONG_PTR extra) noexcept { return extra == 0x57534154; }  // 'WSAT'
#else
constexpr bool TestInput(ULONG_PTR) noexcept { return false; }
#endif

// A key of the numeric keypad stays until its release what it was when it went down. With Num Lock
// on, Windows reports the keypad's 8 as Up while Shift is held: pressed before Shift and let go
// during it, the key went down as Numpad8 and came up as Up. A joystick on the keypad stayed
// pushed, and one on the arrows let go of a key its player still held (#229). The arrow keys have
// the keypad's scan codes too, but with LLKHF_EXTENDED.
unsigned KeypadKey(Session& s, const KBDLLHOOKSTRUCT& k, bool down) noexcept {
    constexpr DWORD kFirst = 0x47;  // Numpad7; the last of them is the decimal point, 0x53
    if ((k.flags & LLKHF_EXTENDED) || k.scanCode < kFirst || k.scanCode - kFirst >= s.keypad.size()) return k.vkCode;
    unsigned& pressed = s.keypad[k.scanCode - kFirst];
    const unsigned key = pressed ? pressed : k.vkCode;
    pressed = down ? key : 0;
    return key;
}

LRESULT CALLBACK OnKeyboard(int code, WPARAM message, LPARAM data) {
    const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
    // Injected keys are the user's all the same: the host sends none, but a remote session does
    // (Sunshine and Moonlight, D#216), and so does the on-screen keyboard. VK_PACKET is a character, no key.
    if (code == HC_ACTION && g_session && k->vkCode != VK_PACKET) {
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const unsigned key = KeypadKey(*g_session, *k, down);  // also over another window, or a release there would be missed
        if (g_session->frontWindow && g_session->frontWindow == GetForegroundWindow() &&
            Through(*g_session, key, down, (k->flags & LLKHF_ALTDOWN) != 0)) return 1;
    }
    return CallNextHookEx(nullptr, code, message, data);
}

LRESULT CALLBACK OnMouse(int code, WPARAM message, LPARAM data) {
    const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
    const bool injected = (m->flags & LLMHF_INJECTED) && !TestInput(m->dwExtraInfo);
    if (code != HC_ACTION || !g_session || injected) return CallNextHookEx(nullptr, code, message, data);
    Session& s = *g_session;
    if (s.frontWindow != GetForegroundWindow()) return CallNextHookEx(nullptr, code, message, data);
    unsigned key = 0;
    bool down = false;
    switch (message) {
    case WM_LBUTTONDOWN: down = true; [[fallthrough]];
    case WM_LBUTTONUP: key = VK_LBUTTON; break;
    case WM_RBUTTONDOWN: down = true; [[fallthrough]];
    case WM_RBUTTONUP: key = VK_RBUTTON; break;
    case WM_MBUTTONDOWN: down = true; [[fallthrough]];
    case WM_MBUTTONUP: key = VK_MBUTTON; break;
    case WM_XBUTTONDOWN: down = true; [[fallthrough]];
    case WM_XBUTTONUP: key = HIWORD(m->mouseData) == XBUTTON2 ? VK_XBUTTON2 : VK_XBUTTON1; break;
    default: break;
    }
    // The release of a press the key map took is the key map's, also when an app in Android took the
    // mouse meanwhile (games take it at a click): given to Android, it left the key map's finger on
    // the screen until the game left the front (#293).
    const bool pointerUp = key == VK_LBUTTON && !down && s.pointerDown;
    const bool takenUp = key && !down && s.mouseTaken.test(key);
    if (down && s.capturing) s.mouseTaken.reset(key);  // this press is Android's, and so is its release
    if (s.capturing && !pointerUp && !takenUp)
        return CaptureMouse(s, message, *m) ? 1 : CallNextHookEx(nullptr, code, message, data);
    if (s.releasedButtons && ReleasedButton(s, message, *m)) return 1;
    if (message == WM_MOUSEMOVE) {
        bool changed = false;
        {
            const std::lock_guard guard(s.lock);
            if (s.mapper && s.game) {
                if (s.pointerDown) {  // the cursor's finger follows it: a drag
                    s.mapper->PointerMove(InGame(s.game->content, m->pt));
                    changed = true;
                }
                if (s.mapper->FollowsCursor()) {  // the hero walks toward it, or a skill aims at it
                    s.mapper->Cursor(InGame(s.game->content, m->pt));
                    changed = true;
                }
            }
        }
        if (changed) SetEvent(s.input.get());
        if (!s.holding) return CallNextHookEx(nullptr, code, message, data);
        {
            const std::lock_guard guard(s.lock);
            if (s.mapper) s.mapper->Move(m->pt.x - s.hold.x, m->pt.y - s.hold.y);  // per-monitor aware: physical pixels
        }
        SetEvent(s.input.get());
        return 1;
    }
    if (message == WM_MOUSEWHEEL) {
        if (EditingFront(s)) {
            const std::lock_guard guard(s.lock);
            if (s.game && PtInRect(&s.game->content, m->pt) &&
                PostThreadMessageW(GetCurrentThreadId(), kEditorWheel,
                                   (s.editGeneration << 16) | HIWORD(m->mouseData),
                                   std::bit_cast<LPARAM>(m->pt))) return 1;
        }
        return CallNextHookEx(nullptr, code, message, data);  // otherwise the game's
    }
    if (!key) return CallNextHookEx(nullptr, code, message, data);
    const bool editing = EditingFront(s);
    bool inGame = false, playing = false;
    Point at;
    {
        const std::lock_guard guard(s.lock);
        if (s.game) {
            inGame = PtInRect(&s.game->content, m->pt) != FALSE;
            at = InGame(s.game->content, m->pt);
        }
        playing = s.mapper && s.mapper->Enabled();
    }
    // A free cursor outside the game (the taskbar, WsaClient's caption, another window) is not
    // the key map's, except the release of a press it took (the walk button let go beside the game).
    if (!s.holding && !editing && !inGame && !pointerUp && !takenUp) return CallNextHookEx(nullptr, code, message, data);
    bool taken = Through(s, key, down);
    if (key < s.mouseTaken.size()) s.mouseTaken.set(key, down && taken && !editing);
    if (pointerUp) {  // whoever has the mouse by now: the camera, or a game that took it at this click
        const std::lock_guard guard(s.lock);
        if (s.mapper) s.mapper->Pointer(false, at);
        s.pointerDown = false;
        taken = true;
        s.cameraHint = false;  // the cursor is what this player wants now
        QueueOverlay(s);
    } else if (!taken && down && key == VK_LBUTTON && !editing && !s.holding && playing && inGame) {
        // The free cursor clicks with a finger of the keys' touchscreen where it points
        // (Mapper::Pointer): a click through WsaClient would cancel the fingers of held keys.
        const std::lock_guard guard(s.lock);
        if (s.mapper) {
            s.mapper->Pointer(true, at);
            s.pointerDown = taken = true;
        }
    }
    if (taken) {
        SetEvent(s.input.get());
        return 1;
    }
    return CallNextHookEx(nullptr, code, message, data);
}

// The keyboard is hooked while an Android app is in front (Ctrl+Shift+K opens the editor for
// any), the mouse while its key map plays or is edited, while the app has the mouse, and while a
// button Android had is still held after the app let go. Nothing is hooked otherwise.
void Hook(Session& s) {
    bool mapped = false;
    {
        const std::lock_guard guard(s.lock);
        mapped = s.mapper != nullptr;
    }
    const bool keyboard = !s.front.empty();
    const bool mouse = keyboard && (mapped || EditingFront(s) || s.capturing || s.releasedButtons);
    if (keyboard && !s.keyboard) {
        // Ctrl or Shift may have gone down before this window became foreground.
        for (const unsigned key : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU}) {
            const bool down = (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
            s.held.set(key, down);
            s.passedDown.set(key, down);
        }
        s.keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, OnKeyboard, GetModuleHandleW(nullptr), 0);
        if (!s.keyboard) Bt::Log("keymapper: cannot hook the keyboard (error {})", GetLastError());
    } else if (!keyboard && s.keyboard) {
        UnhookWindowsHookEx(s.keyboard);
        s.keyboard = nullptr;
        s.passedDown.reset();
        s.held.reset();
        s.keypad = {};
        s.modAlone = s.altAlone = s.editorChord = s.captureFreed = false;
        s.shortcutHeld = 0;
    }
    if (mouse && !s.mouse) {
        s.mouse = SetWindowsHookExW(WH_MOUSE_LL, OnMouse, GetModuleHandleW(nullptr), 0);
        if (!s.mouse) Bt::Log("keymapper: cannot hook the mouse (error {})", GetLastError());
    } else if (!mouse && s.mouse) {
        UnhookWindowsHookEx(s.mouse);
        s.mouse = nullptr;
        s.pointerDown = false;
        s.mouseTaken.reset();
    }
}

// An Android app came to the front, moved, or left (nullopt). Its key map is read anew each
// time it comes to the front, so an edited file counts from the next time.
void OnGame(Session& s, const std::optional<GameWindow>& game) {
    const bool arrived = game && game->package != s.front;  // not only moved or resized
    const bool switched = s.frontWindow != (game ? game->window : nullptr);
    if (switched) {
        BlockHeldPad(s);
        s.releasedButtons = 0;  // a press held over to another window is not Android's
    }
    if (arrived || !game) {
        const std::lock_guard guard(s.lock);
        LeaveCamera(s, s.front, s.frontWindow);
        s.cameraHint = false;
    }
    s.frontWindow = game ? game->window : nullptr;
    s.front = game ? game->package : std::wstring();
    {
        const std::lock_guard guard(s.lock);
        s.game = game;
        if ((arrived || !game) && s.mapper) {
            s.mapper.reset();
            s.link->ReleaseAll();
            s.pointerDown = false;
        } else if (switched && s.mapper) s.mapper->Gamepad({});
    }
    if (arrived && s.mapping) {
        auto profile = LoadProfile(game->package);
        if (profile) {
            Bt::Log("keymapper: {} in front, {} (toggle {})", ToUtf8(game->package), Described(*profile),
                    ToUtf8(KeyName(profile->toggle)));
            const std::lock_guard guard(s.lock);
            EnsureLinkLocked(s);
            if (s.game && s.game->package == game->package) {
                s.mapper = std::make_unique<Mapper>(std::move(*profile));
                TakeCamera(s);
            }
        } else if (GetFileAttributesW((ProfileFolder() / (game->package + L".json")).c_str()) != INVALID_FILE_ATTRIBUTES) {
            Bt::Log("keymapper: {}", ToUtf8(profile.error()));  // there is a file, and it is wrong
        }
    }
    if (game) {
        // Android puts the touchscreen on the display of the app in front (a monitor each).
        const std::lock_guard guard(s.lock);
        if (s.link) s.link->SetTarget(game->package);
    }
    CaptureChanged(s);  // the window in front decides whose the mouse is
    Hook(s);
    HoldCursor(s);
    ShowOverlay(s);
    SetEvent(s.input.get());
}

using CompositorClockWait = DWORD(WINAPI*)(UINT count, const HANDLE* handles, DWORD timeoutMs);

// Frames to Android: at once when nothing is down (a tap is not delayed), then on the compositor's
// clock while fingers are down (the mouse moves a thousand times a second; Android takes one
// frame per display frame). After a frame that changed nothing, the next change goes out at once
// too: a turn of the camera starts without waiting for the display's next frame (#143). After a
// frame that put a non-camera finger down, the next waits a whole display frame: a tick can come a moment
// after that frame, and the game would see the touch begin and move in one of its frames, so a
// skill's quick press would begin beside the skill's button.
void RunFrames(Session& s) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // the display in physical pixels
    // Windows 11; Windows 10 waits for DWM's next frame.
    const HMODULE dcomp = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto waitClock = dcomp ? reinterpret_cast<CompositorClockWait>(GetProcAddress(dcomp, "DCompositionWaitForCompositorClock")) : nullptr;
    const HANDLE stopped = s.stopped.get();
    bool clockFailed = false;  // logged once
    // The display's next frame, or (takeInput) the key map's next change; false: stop.
    const auto tick = [&](bool takeInput) {
        if (waitClock) {
            const UINT count = takeInput ? 2 : 1;
            const HANDLE handles[] = {stopped, s.input.get()};
            const DWORD waited = waitClock(count, handles, INFINITE);
            if (waited == WAIT_OBJECT_0) return false;
            if (waited <= WAIT_OBJECT_0 + count) return true;
            // The compositor clock can answer at once with an error (0xC01E0006, present
            // occluded, on a T14 with Intel Arc): frames then went out back to back, a core busy
            // for as long as a key was held. DWM's next frame paces this one.
            if (!clockFailed) Bt::Log("keymapper: the compositor clock failed (0x{:X}), frames follow DWM", waited);
            clockFailed = true;
        }
        if (takeInput) {
            const HANDLE handles[] = {stopped, s.input.get()};
            const DWORD ready = WaitForMultipleObjects(2, handles, FALSE, 0);
            if (ready == WAIT_OBJECT_0) return false;
            if (ready == WAIT_OBJECT_0 + 1) return true;
        }
        DwmFlush();
        return WaitForSingleObject(stopped, 0) != WAIT_OBJECT_0;
    };
    bool quiet = false;  // the last frame changed nothing
    bool began = false;  // the last frame put a finger down
    for (;;) {
        bool busy = false;
        {
            const std::lock_guard guard(s.lock);
            busy = s.mapper && s.mapper->Busy();
        }
        if (busy) {
            if (began && !tick(false)) break;
            if (!tick(quiet)) break;
        } else {
            const HANDLE events[] = {s.input.get(), stopped};
            if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0) break;
        }
        std::vector<Touch::Contact> frame;
        TouchLink* link = nullptr;
        {
            const std::lock_guard guard(s.lock);
            if (s.mapper && s.game) {
                // On the Android display of the game's monitor, which starts at the monitor's corner.
                const RECT& monitor = s.game->monitor;
                RECT content = s.game->content;
                OffsetRect(&content, -monitor.left, -monitor.top);
                frame = s.mapper->Frame(content, {monitor.right - monitor.left, monitor.bottom - monitor.top});
                began = s.mapper->Began();
            } else {
                began = false;
            }
            link = s.link.get();
        }
        quiet = frame.empty();
        if (link && !frame.empty()) link->Send(frame);
    }
    if (dcomp) FreeLibrary(dcomp);
}

}  // namespace

void NotifyLanguageChanged(unsigned long threadId) {
    if (threadId) PostThreadMessageW(threadId, kLanguageChanged, 0, 0);
}

void NotifyKeysChanged(unsigned long threadId) {
    if (threadId) PostThreadMessageW(threadId, kKeysChanged, 0, 0);
}

void RunKeymapper(std::stop_token stop, bool mapping) {
    // Physical pixels everywhere: the overlay's window, the cursor, the hooks' points.
    const DPI_AWARENESS_CONTEXT awareness = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Session s;
    s.mapping = mapping;
    ReadKeys(s);
    s.shortcuts = std::make_unique<Shortcuts>();
    const auto name = [](const Chord& chord) { return chord.key ? ToUtf8(ChordName(chord.key, chord.mods)) : std::string("none"); };
    Bt::Log("keymapper: watching Android windows ({}screenshot key {}, mute key {})", mapping ? "" : "key maps off, ",
            name(s.screenshotKey), name(s.muteKey));
    s.overlay = std::make_unique<Overlay>([&s](std::optional<Profile> saved) { EditorDone(s, std::move(saved)); });
    g_session = &s;
    std::jthread frames([&s] { RunFrames(s); });
    const DWORD watchThread = GetCurrentThreadId();
    s.watchThread = watchThread;
    MSG queued;
    PeekMessageW(&queued, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    ReadMouse(s);  // with the queue in place: the link posts pointer capture's changes to it
    std::jthread pad([&](std::stop_token done) { RunPad(done, [&](const PadState& state) { QueuePad(s, watchThread, state); }); });
    {
        const std::stop_callback onStop(stop, [&s] { SetEvent(s.stopped.get()); });
        RunGameWindowWatch(stop, [&s](const std::optional<GameWindow>& game) { OnGame(s, game); },
                           [&s](const MSG& msg) {
            if (msg.message == kOverlayUpdate) {
                s.overlayPending = false;
                ShowOverlay(s);
            } else if (msg.message == kLanguageChanged) {
                s.overlay->RefreshLabels();
            } else if (msg.message == kPadInput) {
                HandlePad(s);
            } else if (msg.message == kKeysChanged) {
                ReadKeys(s);
                ReadMouse(s);
            } else if (msg.message == kCaptureChanged) {
                s.androidCapture = msg.wParam != 0;
                Bt::Log("keymapper: an app in Android {} the mouse", s.androidCapture ? "captured" : "let go of");
                UpdateCapture(s);
            } else if (msg.message == kCaptureUpdate) {
                if (s.camera != s.cameraLogged) Bt::Log("keymapper: camera {}", s.camera ? "on" : "off");
                s.cameraLogged = s.camera;
                UpdateCapture(s);
            } else if (msg.message == kMute) {
                s.shortcuts->ToggleMute();
            } else if (msg.message == kScreenshot && s.frontWindow == reinterpret_cast<HWND>(msg.wParam)) {
                std::optional<GameWindow> game;
                {
                    const std::lock_guard guard(s.lock);
                    game = s.game;
                }
                if (game && game->window == s.frontWindow) s.shortcuts->Screenshot(*game);
            } else if (msg.message == kToggleEditor && s.frontWindow == reinterpret_cast<HWND>(msg.wParam) &&
                       s.frontWindow == GetForegroundWindow()) {
                ToggleEditor(s);
            } else if (msg.message == kEditorKey && static_cast<UINT_PTR>(msg.lParam) == s.editGeneration &&
                       s.frontWindow == GetForegroundWindow() && EditingFront(s)) {
                s.overlay->EditorKey(LOWORD(msg.wParam), true, HIWORD(msg.wParam));
            } else if (msg.message == kEditorWheel && (msg.wParam >> 16) == s.editGeneration &&
                       s.frontWindow == GetForegroundWindow() && EditingFront(s)) {
                s.overlay->EditorWheel(std::bit_cast<POINT>(msg.lParam), static_cast<short>(LOWORD(msg.wParam)));
            }
        });
    }
    s.front.clear();
    Hook(s);  // unhooks
    g_session = nullptr;
    SetEvent(s.stopped.get());
    frames.join();
    s.shortcuts.reset();  // a picture or the mute under way is finished first
    s.overlay.reset();
    if (s.link) s.link->ReleaseAll();
    if (awareness) SetThreadDpiAwarenessContext(awareness);
}

}  // namespace WN::Keymap
