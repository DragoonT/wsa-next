// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "gui/Accessibility.h"
#include <ole2.h>  // `interface`, which WIN32_LEAN_AND_MEAN leaves out of Windows.h
#include <UIAutomation.h>
#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

#pragma comment(lib, "uiautomationcore.lib")

namespace WN::Ui::Access {
namespace detail {

struct Pending {
    int id = 0;
    Action action = Action::Invoke;
    std::wstring value;
};

struct Shared {
    HWND hwnd = nullptr;
    Content* host = nullptr;  // nullptr once the window is gone: every call answers "not available"
    std::deque<Pending> pending;
    IRawElementProviderSimple* root = nullptr;  // the window's own provider (one reference), until Detach
};

}  // namespace detail

namespace {

using detail::Shared;

UINT ActionMessage() {
    static const UINT message = RegisterWindowMessageW(L"WSA-Next.Accessibility.Action");
    return message;
}
constexpr WPARAM kFocusArrived = 1;  // ActionMessage's wParam: say where the keyboard is (0: run the queued actions)

const Element* Find(const std::vector<Element>& all, int id) {
    for (const Element& e : all)
        if (e.id == id) return &e;
    return nullptr;
}

int Depth(const std::vector<Element>& all, const Element& e) {
    int depth = 0;
    for (int parent = e.parent; parent != 0 && depth < 64; ++depth) {
        const Element* p = Find(all, parent);
        parent = p ? p->parent : 0;
    }
    return depth;
}

bool Inside(const std::vector<Element>& all, const Element& e, int ancestor) {
    if (ancestor == 0) return true;
    int parent = e.parent;
    for (int guard = 0; parent != 0 && guard < 64; ++guard) {
        if (parent == ancestor) return true;
        const Element* p = Find(all, parent);
        parent = p ? p->parent : 0;
    }
    return false;
}

CONTROLTYPEID ControlType(Role role) {
    switch (role) {
    case Role::Group: return UIA_GroupControlTypeId;
    case Role::Text:
    case Role::Heading: return UIA_TextControlTypeId;
    case Role::ProgressBar: return UIA_ProgressBarControlTypeId;
    case Role::List: return UIA_ListControlTypeId;
    case Role::ListItem: return UIA_ListItemControlTypeId;
    case Role::MenuBar: return UIA_MenuBarControlTypeId;
    case Role::MenuItem: return UIA_MenuItemControlTypeId;
    case Role::Button: return UIA_ButtonControlTypeId;
    case Role::Edit: return UIA_EditControlTypeId;
    case Role::Window: return UIA_WindowControlTypeId;
    }
    return UIA_CustomControlTypeId;
}

void SetString(VARIANT* v, const std::wstring& text) {
    v->bstrVal = SysAllocString(text.c_str());
    if (v->bstrVal) v->vt = VT_BSTR;
}
void SetInt(VARIANT* v, int value) {
    v->vt = VT_I4;
    v->lVal = value;
}
void SetBool(VARIANT* v, bool value) {
    v->vt = VT_BOOL;
    v->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
}

SAFEARRAY* IntArray(const int* values, LONG count) {
    SAFEARRAY* array = SafeArrayCreateVector(VT_I4, 0, static_cast<ULONG>(count));
    if (!array) return nullptr;
    for (LONG i = 0; i < count; ++i) {
        LONG value = values[i];
        SafeArrayPutElement(array, &i, &value);
    }
    return array;
}

// One element as UI Automation sees it. Made for each request and given away: a screen reader
// holding one keeps asking through it, and it answers from the window's state at that moment.
class Node final : public IRawElementProviderSimple,
                   public IRawElementProviderFragment,
                   public IRawElementProviderFragmentRoot,
                   public IRawElementProviderHwndOverride,
                   public IInvokeProvider,
                   public IValueProvider,
                   public IRangeValueProvider,
                   public ISelectionProvider,
                   public ISelectionItemProvider,
                   public IExpandCollapseProvider,
                   public IToggleProvider,
                   public IScrollItemProvider {
public:
    // id 0: the window itself. `child`: an element that is a child window (an override provider).
    Node(std::shared_ptr<Shared> shared, int id, HWND child) : m_shared(std::move(shared)), m_id(id), m_child(child) {}
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    static Node* Make(const std::shared_ptr<Shared>& shared, const Element& e) {
        return new Node(shared, e.id, e.role == Role::Window ? e.hwnd : nullptr);
    }

    // IUnknown
    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_refs)); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const LONG left = InterlockedDecrement(&m_refs);
        if (left == 0) delete this;
        return static_cast<ULONG>(left);
    }
    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple)) *out = static_cast<IRawElementProviderSimple*>(this);
        else if (iid == __uuidof(IRawElementProviderFragment)) *out = static_cast<IRawElementProviderFragment*>(this);
        else if (iid == __uuidof(IRawElementProviderFragmentRoot) && Root()) *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        else if (iid == __uuidof(IRawElementProviderHwndOverride) && Root()) *out = static_cast<IRawElementProviderHwndOverride*>(this);
        else if (iid == __uuidof(IInvokeProvider)) *out = static_cast<IInvokeProvider*>(this);
        else if (iid == __uuidof(IValueProvider)) *out = static_cast<IValueProvider*>(this);
        else if (iid == __uuidof(IRangeValueProvider)) *out = static_cast<IRangeValueProvider*>(this);
        else if (iid == __uuidof(ISelectionProvider)) *out = static_cast<ISelectionProvider*>(this);
        else if (iid == __uuidof(ISelectionItemProvider)) *out = static_cast<ISelectionItemProvider*>(this);
        else if (iid == __uuidof(IExpandCollapseProvider)) *out = static_cast<IExpandCollapseProvider*>(this);
        else if (iid == __uuidof(IToggleProvider)) *out = static_cast<IToggleProvider*>(this);
        else if (iid == __uuidof(IScrollItemProvider)) *out = static_cast<IScrollItemProvider*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    // IRawElementProviderSimple
    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* out) override {
        if (!out) return E_INVALIDARG;
        int options = ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading;
        if (m_child) options |= ProviderOptions_OverrideProvider;
        *out = static_cast<ProviderOptions>(options);
        return S_OK;
    }
    IFACEMETHODIMP GetPatternProvider(PATTERNID pattern, IUnknown** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        bool supported = false;
        switch (pattern) {
        case UIA_InvokePatternId: supported = e.invoke; break;
        case UIA_ValuePatternId: supported = e.role == Role::Edit; break;
        case UIA_RangeValuePatternId: supported = e.role == Role::ProgressBar && e.percent >= 0; break;
        case UIA_SelectionPatternId: supported = e.role == Role::List && e.selectable; break;
        case UIA_SelectionItemPatternId: supported = e.role == Role::ListItem && e.selectable; break;
        case UIA_ExpandCollapsePatternId: supported = e.expanded.has_value(); break;
        case UIA_TogglePatternId: supported = e.toggled.has_value(); break;
        case UIA_ScrollItemPatternId: supported = e.role == Role::ListItem && e.focusable && !Root(); break;
        default: break;
        }
        if (supported) {
            *out = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
        }
        return S_OK;
    }
    IFACEMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* out) override {
        if (!out) return E_INVALIDARG;
        VariantInit(out);  // VT_EMPTY: UI Automation asks the next provider (the window's own)
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        const bool drawn = !Root() && !m_child;  // only this provider knows the element
        switch (property) {
        case UIA_ControlTypePropertyId:
            if (e.role != Role::Window) SetInt(out, ControlType(e.role));
            break;
        case UIA_NamePropertyId:
            if (!e.name.empty()) SetString(out, e.name);
            break;
        case UIA_HelpTextPropertyId:
            if (!e.help.empty()) SetString(out, e.help);
            break;
        case UIA_ItemStatusPropertyId:
            if (!e.status.empty()) SetString(out, e.status);
            break;
        case UIA_AccessKeyPropertyId:
            if (!e.accessKey.empty()) SetString(out, e.accessKey);
            break;
        case UIA_AutomationIdPropertyId:
            if (drawn) SetString(out, std::to_wstring(e.id));
            break;
        case UIA_FrameworkIdPropertyId:
            if (drawn) SetString(out, L"Win32");
            break;
        case UIA_IsKeyboardFocusablePropertyId:
            if (drawn) SetBool(out, e.focusable);
            break;
        case UIA_HasKeyboardFocusPropertyId:
            if (drawn) SetBool(out, e.focusable && ::GetFocus() == m_shared->hwnd && m_shared->host->AccessFocus() == e.id);
            break;
        case UIA_IsEnabledPropertyId:
            if (drawn) SetBool(out, e.enabled);
            break;
        case UIA_IsOffscreenPropertyId:
            if (drawn) SetBool(out, e.offscreen || !IsWindowVisible(m_shared->hwnd));
            break;
        case UIA_IsControlElementPropertyId:
            if (drawn) SetBool(out, true);
            break;
        case UIA_IsContentElementPropertyId:
            if (drawn) SetBool(out, e.role != Role::Group && e.role != Role::MenuBar);
            break;
        case UIA_HeadingLevelPropertyId:
            if (e.role == Role::Heading) SetInt(out, HeadingLevel1 + std::clamp(e.level, 1, 9) - 1);
            break;
        case UIA_PositionInSetPropertyId:
            if (e.position > 0) SetInt(out, e.position);
            break;
        case UIA_SizeOfSetPropertyId:
            if (e.count > 0) SetInt(out, e.count);
            break;
        case UIA_IsDialogPropertyId:
            if (e.dialog) SetBool(out, true);
            break;
        default: break;
        }
        return S_OK;
    }
    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        if (Root()) return UiaHostProviderFromHwnd(m_shared->hwnd, out);
        if (m_child) return UiaHostProviderFromHwnd(m_child, out);
        return S_OK;
    }

    // IRawElementProviderFragment
    IFACEMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        std::size_t at = 0;
        int parent = 0;
        if (!Root()) {
            const auto it = std::ranges::find(all, m_id, &Element::id);
            if (it == all.end()) return UIA_E_ELEMENTNOTAVAILABLE;
            at = static_cast<std::size_t>(it - all.begin());
            parent = it->parent;
        }
        const Element* found = nullptr;
        switch (direction) {
        case NavigateDirection_Parent:
            if (Root()) return S_OK;  // above the window: UI Automation knows
            if (parent == 0) return RootAs(out);
            found = Find(all, parent);
            break;
        case NavigateDirection_NextSibling:
            if (Root()) return S_OK;
            for (std::size_t i = at + 1; i < all.size() && !found; ++i)
                if (all[i].parent == parent) found = &all[i];
            break;
        case NavigateDirection_PreviousSibling:
            if (Root()) return S_OK;
            for (std::size_t i = at; i-- > 0 && !found;)
                if (all[i].parent == parent) found = &all[i];
            break;
        case NavigateDirection_FirstChild:
        case NavigateDirection_LastChild: {
            if (m_child) return S_OK;  // a child window has its own
            const int self = Root() ? 0 : m_id;
            for (const Element& e : all) {
                if (e.parent != self) continue;
                found = &e;
                if (direction == NavigateDirection_FirstChild) break;
            }
            break;
        }
        }
        if (found) *out = Make(m_shared, *found);
        return S_OK;
    }
    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        if (Root() || m_child) return S_OK;  // a window's comes from its handle
        const int id[] = {UiaAppendRuntimeId, m_id};
        *out = IntArray(id, 2);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    IFACEMETHODIMP get_BoundingRectangle(UiaRect* out) override {
        if (!out) return E_INVALIDARG;
        *out = {};
        if (Root()) return Alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;  // the window's own
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        RECT r = e.bounds;
        if (m_child) {
            GetWindowRect(m_child, &r);
        } else {
            POINT corners[2] = {{r.left, r.top}, {r.right, r.bottom}};
            MapWindowPoints(m_shared->hwnd, nullptr, corners, 2);
            r = {std::min(corners[0].x, corners[1].x), std::min(corners[0].y, corners[1].y), std::max(corners[0].x, corners[1].x),
                 std::max(corners[0].y, corners[1].y)};
        }
        *out = {static_cast<double>(r.left), static_cast<double>(r.top), static_cast<double>(r.right - r.left), static_cast<double>(r.bottom - r.top)};
        return S_OK;
    }
    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        if (m_child) return Alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;  // the child window's own provider does it
        return Ask(Action::Focus);
    }
    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive() || !m_shared->root) return UIA_E_ELEMENTNOTAVAILABLE;
        return m_shared->root->QueryInterface(IID_PPV_ARGS(out));
    }

    // IRawElementProviderFragmentRoot (the window itself)
    IFACEMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        POINT p{static_cast<LONG>(std::lround(x)), static_cast<LONG>(std::lround(y))};
        ScreenToClient(m_shared->hwnd, &p);
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        const Element* best = nullptr;
        int bestDepth = -1;
        for (const Element& e : all) {
            if (e.role == Role::Window || e.offscreen || !PtInRect(&e.bounds, p)) continue;
            if (const int depth = Depth(all, e); depth >= bestDepth) {
                best = &e;
                bestDepth = depth;
            }
        }
        if (best) *out = Make(m_shared, *best);
        return S_OK;
    }
    IFACEMETHODIMP GetFocus(IRawElementProviderFragment** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        const int id = m_shared->host->AccessFocus();
        if (id <= 0) return S_OK;
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        if (const Element* e = Find(all, id)) *out = Make(m_shared, *e);
        return S_OK;
    }

    // IRawElementProviderHwndOverride: the window's child windows at their place in the reading order.
    IFACEMETHODIMP GetOverrideProviderForHwnd(HWND hwnd, IRawElementProviderSimple** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        for (const Element& e : all)
            if (e.role == Role::Window && e.hwnd == hwnd) {
                *out = Make(m_shared, e);
                break;
            }
        return S_OK;
    }

    // IInvokeProvider
    IFACEMETHODIMP Invoke() override { return Ask(Action::Invoke); }

    // IValueProvider (the edit field) and IRangeValueProvider (the progress bar, read only)
    IFACEMETHODIMP SetValue(LPCWSTR value) override {
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!e.editable) return UIA_E_ELEMENTNOTENABLED;
        return Ask(Action::SetValue, value ? value : L"");
    }
    IFACEMETHODIMP get_Value(BSTR* out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = SysAllocString(e.value.c_str());
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    IFACEMETHODIMP get_IsReadOnly(BOOL* out) override {
        if (!out) return E_INVALIDARG;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = e.role == Role::Edit && e.editable ? FALSE : TRUE;
        return S_OK;
    }
    IFACEMETHODIMP SetValue(double) override { return UIA_E_ELEMENTNOTENABLED; }
    IFACEMETHODIMP get_Value(double* out) override {
        if (!out) return E_INVALIDARG;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = std::clamp(e.percent, 0.0, 100.0);
        return S_OK;
    }
    IFACEMETHODIMP get_Maximum(double* out) override { return Constant(out, 100); }
    IFACEMETHODIMP get_Minimum(double* out) override { return Constant(out, 0); }
    IFACEMETHODIMP get_LargeChange(double* out) override { return Constant(out, 10); }
    IFACEMETHODIMP get_SmallChange(double* out) override { return Constant(out, 1); }

    // ISelectionProvider (a list) and ISelectionItemProvider (its items)
    IFACEMETHODIMP GetSelection(SAFEARRAY** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        std::vector<const Element*> chosen;
        for (const Element& e : all)
            if (e.role == Role::ListItem && e.selected && Inside(all, e, m_id)) chosen.push_back(&e);
        *out = SafeArrayCreateVector(VT_UNKNOWN, 0, static_cast<ULONG>(chosen.size()));
        if (!*out) return E_OUTOFMEMORY;
        for (LONG i = 0; i < static_cast<LONG>(chosen.size()); ++i) {
            Node* node = Make(m_shared, *chosen[static_cast<std::size_t>(i)]);
            SafeArrayPutElement(*out, &i, static_cast<IRawElementProviderSimple*>(node));  // adds its own reference
            node->Release();
        }
        return S_OK;
    }
    IFACEMETHODIMP get_CanSelectMultiple(BOOL* out) override { return Flag(out, false); }
    IFACEMETHODIMP get_IsSelectionRequired(BOOL* out) override { return Flag(out, false); }
    IFACEMETHODIMP Select() override { return Ask(Action::Select); }
    IFACEMETHODIMP AddToSelection() override { return Ask(Action::Select); }
    IFACEMETHODIMP RemoveFromSelection() override { return Alive() ? UIA_E_INVALIDOPERATION : UIA_E_ELEMENTNOTAVAILABLE; }
    IFACEMETHODIMP get_IsSelected(BOOL* out) override {
        if (!out) return E_INVALIDARG;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = e.selected ? TRUE : FALSE;
        return S_OK;
    }
    IFACEMETHODIMP get_SelectionContainer(IRawElementProviderSimple** out) override {
        if (!out) return E_INVALIDARG;
        *out = nullptr;
        if (!Alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        const Element* e = Find(all, m_id);
        if (!e) return UIA_E_ELEMENTNOTAVAILABLE;
        for (int guard = 0; e && e->parent != 0 && guard < 64; ++guard) {
            e = Find(all, e->parent);
            if (e && e->role == Role::List) {
                *out = Make(m_shared, *e);
                break;
            }
        }
        return S_OK;
    }

    // IExpandCollapseProvider, IToggleProvider, IScrollItemProvider
    IFACEMETHODIMP Expand() override { return Ask(Action::Expand); }
    IFACEMETHODIMP Collapse() override { return Ask(Action::Collapse); }
    IFACEMETHODIMP get_ExpandCollapseState(ExpandCollapseState* out) override {
        if (!out) return E_INVALIDARG;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = e.expanded.value_or(false) ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed;
        return S_OK;
    }
    IFACEMETHODIMP Toggle() override { return Ask(Action::Toggle); }
    IFACEMETHODIMP get_ToggleState(ToggleState* out) override {
        if (!out) return E_INVALIDARG;
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = e.toggled.value_or(false) ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }
    IFACEMETHODIMP ScrollIntoView() override { return Ask(Action::ScrollIntoView); }

private:
    ~Node() = default;

    [[nodiscard]] bool Root() const noexcept { return m_id == 0 && !m_child; }
    [[nodiscard]] bool Alive() const noexcept { return m_shared->host != nullptr; }

    // The element this node stands for (the window itself: what its host says about it).
    bool Get(Element& out) const {
        if (!Alive()) return false;
        if (Root()) {
            out = {};
            out.role = Role::Window;
            m_shared->host->AccessRoot(out);
            return true;
        }
        std::vector<Element> all;
        m_shared->host->AccessElements(all);
        const Element* e = Find(all, m_id);
        if (!e) return false;
        out = *e;
        return true;
    }

    HRESULT RootAs(IRawElementProviderFragment** out) const {
        return m_shared->root ? m_shared->root->QueryInterface(IID_PPV_ARGS(out)) : UIA_E_ELEMENTNOTAVAILABLE;
    }

    // Posted: the window does it once this call has returned.
    HRESULT Ask(Action action, std::wstring value = {}) {
        Element e;
        if (!Get(e)) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!e.enabled) return UIA_E_ELEMENTNOTENABLED;
        m_shared->pending.push_back({m_id, action, std::move(value)});
        PostMessageW(m_shared->hwnd, ActionMessage(), 0, 0);
        return S_OK;
    }

    HRESULT Constant(double* out, double value) const {
        if (!out) return E_INVALIDARG;
        *out = value;
        return Alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT Flag(BOOL* out, bool value) const {
        if (!out) return E_INVALIDARG;
        *out = value ? TRUE : FALSE;
        return Alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }

    LONG m_refs = 1;
    std::shared_ptr<Shared> m_shared;
    int m_id;
    HWND m_child;
};

// A provider for element `id` of the window (0: the window itself), one reference; nullptr if gone.
IRawElementProviderSimple* ProviderFor(const std::shared_ptr<Shared>& shared, int id) {
    if (!shared || !shared->host) return nullptr;
    if (id == 0) {
        if (shared->root) shared->root->AddRef();
        return shared->root;
    }
    std::vector<Element> all;
    shared->host->AccessElements(all);
    const Element* e = Find(all, id);
    return e ? static_cast<IRawElementProviderSimple*>(Node::Make(shared, *e)) : nullptr;
}

struct Released {
    void operator()(IRawElementProviderSimple* p) const noexcept {
        if (p) p->Release();
    }
};
using ProviderRef = std::unique_ptr<IRawElementProviderSimple, Released>;

using NotificationFunction = HRESULT(WINAPI*)(IRawElementProviderSimple*, NotificationKind, NotificationProcessing, BSTR, BSTR);

// UiaRaiseNotificationEvent came with Windows 10 1709: looked up, so an older Windows still starts.
NotificationFunction RaiseNotification() {
    static const auto function = [] {
        const HMODULE core = GetModuleHandleW(L"UIAutomationCore.dll");
        return core ? reinterpret_cast<NotificationFunction>(reinterpret_cast<void*>(GetProcAddress(core, "UiaRaiseNotificationEvent"))) : nullptr;
    }();
    return function;
}

}  // namespace

bool ClientsListening() { return UiaClientsAreListening() != FALSE; }

void NameControl(HWND control, const std::wstring& name) {
    // PROPID_ACC_NAME (oleacc.h declares it; defined here so no GUID library is needed).
    static constexpr GUID kName{0x608d3df8, 0x8128, 0x4aa7, {0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91}};
    IAccPropServices* services = nullptr;
    if (!control || FAILED(CoCreateInstance(__uuidof(CAccPropServices), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&services)))) return;
    MSAAPROPID props[] = {kName};
    if (name.empty()) services->ClearHwndProps(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, props, 1);
    else services->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, kName, name.c_str());
    services->Release();
}

std::wstring Plain(std::wstring text) {
    std::wstring out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'&') {
            if (i + 1 < text.size() && text[i + 1] == L'&') out += L'&', ++i;
            continue;
        }
        out += text[i];
    }
    return out;
}

Window::~Window() { Detach(); }

void Window::Attach(HWND hwnd, Content& host) {
    Detach();
    m_shared = std::make_shared<Shared>();
    m_shared->hwnd = hwnd;
    m_shared->host = &host;
    m_shared->root = new Node(m_shared, 0, nullptr);
}

void Window::Detach() {
    if (!m_shared) return;
    const auto shared = std::move(m_shared);
    shared->host = nullptr;
    shared->pending.clear();
    if (IsWindow(shared->hwnd)) UiaReturnRawElementProvider(shared->hwnd, 0, 0, nullptr);  // UI Automation lets go of the window
    if (IRawElementProviderSimple* root = std::exchange(shared->root, nullptr)) {
        UiaDisconnectProvider(root);
        root->Release();
    }
}

bool Window::Handle(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result) {
    if (!m_shared || !m_shared->host) return false;
    if (message == WM_GETOBJECT && static_cast<long>(lParam) == static_cast<long>(UiaRootObjectId)) {
        result = UiaReturnRawElementProvider(m_shared->hwnd, wParam, lParam, m_shared->root);
        return true;
    }
    if (message == ActionMessage()) {
        if (wParam == kFocusArrived) {
            FocusChanged();  // no-op if the keyboard moved on meanwhile
            result = 0;
            return true;
        }
        const auto shared = m_shared;  // an action may close the window
        while (shared->host && !shared->pending.empty()) {
            const detail::Pending next = std::move(shared->pending.front());
            shared->pending.pop_front();
            shared->host->AccessAction(next.id, next.action, next.value);
        }
        result = 0;
        return true;
    }
    // The keyboard came to the window. Windows turns its own focus event into UI Automation's for
    // a window with a provider only now and then (not for a button, not when the keyboard returns
    // from a dialog), so the window says it: the element focused inside, or the window itself.
    // Posted, so the window first does its own WM_SETFOCUS (the log puts its cursor on a line) and
    // a focus that only passes through (a parent handing it to a child) is not spoken.
    if (message == WM_SETFOCUS && ClientsListening()) PostMessageW(m_shared->hwnd, ActionMessage(), kFocusArrived, 0);
    return false;
}

void Window::FocusChanged() const {
    if (!m_shared || !m_shared->host || ::GetFocus() != m_shared->hwnd || !ClientsListening()) return;
    // Nothing focused inside: the window itself.
    if (const ProviderRef p{ProviderFor(m_shared, std::max(m_shared->host->AccessFocus(), 0))}) UiaRaiseAutomationEvent(p.get(), UIA_AutomationFocusChangedEventId);
}

void Window::Selected(int id) const {
    if (!ClientsListening()) return;
    if (const ProviderRef p{ProviderFor(m_shared, id)}) UiaRaiseAutomationEvent(p.get(), UIA_SelectionItem_ElementSelectedEventId);
}

void Window::ChildrenChanged(int id) const {
    if (!ClientsListening()) return;
    const ProviderRef p{ProviderFor(m_shared, id)};
    if (!p) return;
    // The runtime id of the element whose children changed; a window's: 42 and its handle.
    int runtime[2] = {UiaAppendRuntimeId, id};
    if (id == 0) runtime[0] = 42, runtime[1] = static_cast<int>(reinterpret_cast<INT_PTR>(m_shared->hwnd));
    UiaRaiseStructureChangedEvent(p.get(), StructureChangeType_ChildrenInvalidated, runtime, 2);
}

namespace {

void RaiseProperty(const std::shared_ptr<Shared>& shared, int id, PROPERTYID property, VARIANT before, VARIANT after) {
    if (const ProviderRef p{ProviderFor(shared, id)}) UiaRaiseAutomationPropertyChangedEvent(p.get(), property, before, after);
    VariantClear(&before);
    VariantClear(&after);
}

}  // namespace

void Window::NameChanged(int id, const std::wstring& before, const std::wstring& after) const {
    if (before == after || !ClientsListening()) return;
    VARIANT a{}, b{};  // VT_EMPTY, nothing left over from the stack
    SetString(&a, before);
    SetString(&b, after);
    RaiseProperty(m_shared, id, UIA_NamePropertyId, a, b);
}

void Window::ToggleChanged(int id, bool on) const {
    if (!ClientsListening()) return;
    VARIANT a{}, b{};
    SetInt(&a, on ? ToggleState_Off : ToggleState_On);
    SetInt(&b, on ? ToggleState_On : ToggleState_Off);
    RaiseProperty(m_shared, id, UIA_ToggleToggleStatePropertyId, a, b);
}

void Window::ExpandChanged(int id, bool expanded) const {
    if (!ClientsListening()) return;
    VARIANT a{}, b{};
    SetInt(&a, expanded ? ExpandCollapseState_Collapsed : ExpandCollapseState_Expanded);
    SetInt(&b, expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed);
    RaiseProperty(m_shared, id, UIA_ExpandCollapseExpandCollapseStatePropertyId, a, b);
}

void Window::PercentChanged(int id, double before, double after) const {
    if (before == after || !ClientsListening()) return;
    VARIANT a{}, b{};
    a.vt = b.vt = VT_R8;
    a.dblVal = before;
    b.dblVal = after;
    RaiseProperty(m_shared, id, UIA_RangeValueValuePropertyId, a, b);
}

void Window::Announce(const std::wstring& text, Speech speech) const {
    if (text.empty() || !m_shared || !m_shared->root || !m_shared->host || !ClientsListening()) return;
    const NotificationFunction raise = RaiseNotification();
    if (!raise) return;
    const NotificationProcessing processing =
        speech == Speech::Important ? NotificationProcessing_ImportantAll : NotificationProcessing_MostRecent;
    const wchar_t* activity = speech == Speech::Important ? L"WSA-Next.Important" : speech == Speech::Progress ? L"WSA-Next.Progress" : L"WSA-Next.Status";
    BSTR display = SysAllocString(text.c_str());
    BSTR activityId = SysAllocString(activity);
    if (display && activityId) raise(m_shared->root, NotificationKind_Other, processing, display, activityId);
    SysFreeString(display);
    SysFreeString(activityId);
}

}  // namespace WN::Ui::Access
