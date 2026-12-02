// WSA-Next © 2026 Marek Wesołowski - wesmar
// Screen readers (Narrator, NVDA, JAWS) through UI Automation. What the windows draw themselves with
// Direct2D - the cards, the progress, the status line, the log, the apps panel, the dialogs' texts,
// the menu bar - is invisible to them otherwise. A window describes what it shows as a list of
// elements (Access::Content); Access::Window turns that into UI Automation providers, answers
// WM_GETOBJECT and raises the events.
//
// The window's child windows (buttons, edit fields) keep their own providers. An element of kind
// Role::Window puts one of them at its place in the reading order (IRawElementProviderHwndOverride).
//
// UI Automation calls arrive on the window's thread (ProviderOptions_UseComThreading on an STA
// thread), so a host reads its own state directly. What a screen reader asks to be done (Invoke,
// Expand, Select...) is posted back to the window: a menu or a dialog must not run inside a call.
#pragma once
#include <Windows.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace WN::Ui::Access {

enum class Role { Group, Text, Heading, ProgressBar, List, ListItem, MenuBar, MenuItem, Button, Edit, Window };
enum class Action { Invoke, Expand, Collapse, Toggle, Select, Focus, ScrollIntoView, SetValue };
enum class Speech {
    Polite,     // a new status: the newest replaces one not read yet
    Important,  // a warning or an error: always read
    Progress,   // how far a job is: the newest replaces one not read yet
};

struct Element {
    int id = 0;            // > 0, unique in the window and kept while the element shows the same thing
    int parent = 0;        // 0: the window itself
    Role role = Role::Text;
    std::wstring name;     // read first (Role::Window: empty keeps the control's own)
    std::wstring help;     // read after it: a package name, a note
    std::wstring status;   // what happens to it now ("Uninstalling…")
    std::wstring value;    // Role::Edit: its text
    std::wstring accessKey;  // "Alt+F"
    RECT bounds{};         // client pixels of the window (Role::Window: its own rectangle)
    HWND hwnd = nullptr;   // Role::Window: the child window placed here
    int level = 0;         // Role::Heading: 1, 2...
    int position = 0, count = 0;  // Role::ListItem: its place in its list or group (from 1), and how many
    double percent = -1;   // Role::ProgressBar: 0..100, below 0 while it has no value
    bool focusable = false;
    bool selectable = false;  // Role::ListItem: can be selected; Role::List: holds the selection
    bool selected = false, enabled = true, offscreen = false;
    bool invoke = false;      // Content::AccessAction(Invoke) does what a click does
    bool editable = false;    // Role::Edit: Content::AccessAction(SetValue)
    bool dialog = false;      // the window itself: a dialog, read whole as it opens
    std::optional<bool> expanded;  // collapsed or expanded (the log's expander, a menu)
    std::optional<bool> toggled;   // off or on (a button that stays pressed while something is on)
};

class Content {
public:
    // The window itself; Role::Window (the default) keeps its own kind and name.
    virtual void AccessRoot(Element& root) { (void)root; }
    // What the window shows, in reading order, a parent before its children.
    virtual void AccessElements(std::vector<Element>& out) { (void)out; }
    // The element that has the keyboard focus while the window has it; 0: the window itself.
    virtual int AccessFocus() { return 0; }
    // What a screen reader asked for, posted to the window's thread (id 0: the window itself).
    virtual void AccessAction(int id, Action action, const std::wstring& value) { (void)id, (void)action, (void)value; }

protected:
    ~Content() = default;
};

namespace detail {
struct Shared;
}

class Window {
public:
    Window() = default;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    void Attach(HWND hwnd, Content& host);  // WM_CREATE (or right after the window exists)
    void Detach();                       // WM_DESTROY: screen readers let go of the window
    // WM_GETOBJECT and the posted actions; true: handled, `result` is the window procedure's result.
    bool Handle(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result);

    // Events. Each costs nothing while no screen reader (or other UI Automation client) listens.
    void FocusChanged() const;                 // Content::AccessFocus changed while the window has the focus
    void Selected(int id) const;               // a list item became the selected one
    void ChildrenChanged(int id = 0) const;    // elements under `id` (0: the window) came or went
    void NameChanged(int id, const std::wstring& before, const std::wstring& after) const;
    void ToggleChanged(int id, bool on) const;
    void ExpandChanged(int id, bool expanded) const;
    void PercentChanged(int id, double before, double after) const;
    void Announce(const std::wstring& text, Speech speech) const;  // read out without moving the focus

private:
    std::shared_ptr<detail::Shared> m_shared;
};

[[nodiscard]] bool ClientsListening();

// A name for a system control that has no label of its own (an edit field under a drawn label), for
// every screen reader (Dynamic Annotation); an empty name takes it away again.
void NameControl(HWND control, const std::wstring& name);

// The text of a control or menu label without its '&' marks.
[[nodiscard]] std::wstring Plain(std::wstring text);

}  // namespace WN::Ui::Access
