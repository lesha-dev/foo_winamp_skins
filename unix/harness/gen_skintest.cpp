// Test helper plug-in for Winamp (not shipped; winamp_capture installs it in the portable test Winamp's Plugins
// for a capture and removes it after). Lets winamp_capture change Winamp's state from inside where nothing
// outside can, for the steps the tests choose:
//
//   SendMessage(FindWindowEx(HWND_MESSAGE, 0, L"skintest_winamp", 0), WM_APP + 1, mode, 0)
//     sets every Vis of the skin's windows to mode (0 off, 1 spectrum, 2 oscilloscope), as a skin script's
//     Vis.setMode does: also one that no click reaches (ghost="1": Vodafone_Zoozoo's). Changing Wasabi's
//     "Spectrum analyzer mode" setting doesn't: an existing Vis never takes the change (SAWnd::viewer_onEvent
//     compares the setting's wide name as a narrow string). Returns how many Vis were set.
//
//   WM_COPYDATA, dwData 2, data SwitchLayout {window, layout id}
//     shows that layout in the container of the given layout window (a top-level Wasabi window), as a skin
//     script's Container.switchToLayout does: for a mode the skin's own click doesn't reach in Winamp
//     (Official_Midnight_Club_2_skin's top panel). Returns 1 when the container already shows it, 2 when
//     switched, 10-15 when a lookup fails (10 not a Wasabi window, 11 no script object, 12 no
//     getContainer, 13 no container, 14 no Container functions, 15 no such layout).
//
// Built for x86 only (the test Winamp is 32-bit). Talks to Wasabi through its dispatch interfaces (Dispatchable:
// one virtual method, each argument passed by pointer); the GUIDs and message numbers are Winamp's
// (api_window.h, guiobject.h, scriptobj.h, objcontroller.h, sa.h, vcputypes.h, wasabi_std_wnd.h, gen.h;
// script functions by their names in container.cpp and layout.cpp).

#include <windows.h>

#include <set>

namespace {

struct Dispatchable {
    virtual int dispatch(int msg, void* retval, void** params, int nparams) = 0;
};

template <class R, class... A>
R call(void* obj, int msg, R def, A... a) {
    void* params[sizeof...(A) + 1] = {&a...};
    R r = def;
    static_cast<Dispatchable*>(obj)->dispatch(msg, &r, params, int(sizeof...(A)));
    return r;
}

constexpr int kWndGetNumRootWndChildren = 3980; // ifc_window
constexpr int kWndEnumRootWndChildren = 3975;
constexpr int kWndGetGuiObject = 6620;
constexpr int kGuiGetScriptObject = 560;        // GuiObject
constexpr int kObjGetInterface = 50;            // ScriptObject
constexpr int kObjGetController = 500;
constexpr int kCtlGetNumFunctions = 400;        // ScriptObjectController
constexpr int kCtlGetExportedFunctions = 500;
constexpr GUID kVisGuid = {0xce4f97be, 0x77b0, 0x4e19, {0x99, 0x56, 0xd4, 0x98, 0x33, 0xc9, 0x6c, 0x27}};
constexpr wchar_t kWasabiClass[] = L"BaseWindow_RootWnd"; // its GWLP_USERDATA: the window's ifc_window

// Maki's value and exported-function shapes: a script function is called from C++ with no command and vsd -1.
// (scriptvar.h: packed, 12 bytes, the value at offset 4)
#pragma pack(push, 1)
struct ScriptVar {
    int type; // 2: int, 6: string, 7: object
    union { int i; double d; void* p; } v;
};
#pragma pack(pop)
static_assert(sizeof(ScriptVar) == 12, "Maki's scriptVar is 12 bytes");
struct FunctionDescriptor {
    const wchar_t* name;
    int nparams;
    void* fn;
};
using SetModeFn = ScriptVar(__cdecl*)(void* cmd, int vsd, void* object, ScriptVar mode);
using Fn0 = ScriptVar(__cdecl*)(void* cmd, int vsd, void* object);
using Fn1 = ScriptVar(__cdecl*)(void* cmd, int vsd, void* object, ScriptVar a);

// WM_COPYDATA payload of the layout switch (dwData 2); the window as 32 bits, as window handles are
struct SwitchLayout {
    unsigned int window;
    wchar_t layout[64];
};

struct Plugin {
    int version;
    const char* description;
    int(__cdecl* init)();
    void(__cdecl* config)();
    void(__cdecl* quit)();
    HWND hwnd_parent;
    HINSTANCE instance;
};

int __cdecl init();
void __cdecl config() {}
void __cdecl quit();
Plugin g_plugin{0x10, "skintest helper (test only)", init, config, quit, nullptr, nullptr};
HWND g_wnd = nullptr;
constexpr wchar_t kClass[] = L"skintest_winamp";

// The Vis's script method by name (its class controller's table).
void* script_function(void* object, const wchar_t* name) {
    void* ctl = call(object, kObjGetController, static_cast<void*>(nullptr));
    if (!ctl) return nullptr;
    const int n = call(ctl, kCtlGetNumFunctions, 0);
    const auto* f = call(ctl, kCtlGetExportedFunctions, static_cast<const FunctionDescriptor*>(nullptr));
    for (int i = 0; f && i < n; ++i)
        if (f[i].name && lstrcmpiW(f[i].name, name) == 0) return f[i].fn;
    return nullptr;
}

void each_window(void* w, std::set<void*>& seen, int mode, int& count) {
    if (!w || !seen.insert(w).second) return;
    if (void* gui = call(w, kWndGetGuiObject, static_cast<void*>(nullptr)))
        if (void* obj = call(gui, kGuiGetScriptObject, static_cast<void*>(nullptr)))
            if (call(obj, kObjGetInterface, static_cast<void*>(nullptr), kVisGuid, static_cast<int*>(nullptr)))
                if (auto set_mode = reinterpret_cast<SetModeFn>(script_function(obj, L"setMode"))) {
                    ScriptVar v{};
                    v.type = 2;
                    v.v.i = mode;
                    set_mode(nullptr, -1, obj, v);
                    ++count;
                }
    const int n = call(w, kWndGetNumRootWndChildren, 0);
    for (int i = 0; i < n; ++i) each_window(call(w, kWndEnumRootWndChildren, static_cast<void*>(nullptr), i), seen, mode, count);
}

struct VisitCtx {
    std::set<void*> seen;
    int mode = 0, count = 0;
};

// Winamp's Wasabi windows (top-level layouts and their real child windows), each walked through its tree
BOOL CALLBACK visit(HWND h, LPARAM lp) {
    auto& c = *reinterpret_cast<VisitCtx*>(lp);
    wchar_t cls[64];
    if (GetClassNameW(h, cls, 64) && lstrcmpW(cls, kWasabiClass) == 0)
        each_window(reinterpret_cast<void*>(GetWindowLongPtrW(h, GWLP_USERDATA)), c.seen, c.mode, c.count);
    return TRUE;
}

BOOL CALLBACK visit_top(HWND h, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    visit(h, lp);
    EnumChildWindows(h, visit, lp);
    return TRUE;
}

int set_vis_mode(int mode) {
    VisitCtx c;
    c.mode = mode;
    EnumWindows(visit_top, reinterpret_cast<LPARAM>(&c));
    return c.count;
}

ScriptVar string_var(const wchar_t* s) {
    ScriptVar v{};
    v.type = 6; // string
    v.v.p = const_cast<wchar_t*>(s);
    return v;
}

int switch_layout(HWND layout_wnd, const wchar_t* layout) {
    wchar_t cls[64];
    if (!IsWindow(layout_wnd) || !GetClassNameW(layout_wnd, cls, 64) || lstrcmpW(cls, kWasabiClass) != 0) return 10;
    void* w = reinterpret_cast<void*>(GetWindowLongPtrW(layout_wnd, GWLP_USERDATA));
    void* gui = w ? call(w, kWndGetGuiObject, static_cast<void*>(nullptr)) : nullptr;
    void* obj = gui ? call(gui, kGuiGetScriptObject, static_cast<void*>(nullptr)) : nullptr;
    auto get_container = obj ? reinterpret_cast<Fn0>(script_function(obj, L"getContainer")) : nullptr;
    void* container = get_container ? get_container(nullptr, -1, obj).v.p : nullptr;
    if (!obj) return 11;
    if (!get_container) return 12;
    if (!container) return 13;
    auto get_layout = reinterpret_cast<Fn1>(script_function(container, L"getLayout"));
    auto get_cur = reinterpret_cast<Fn0>(script_function(container, L"getCurLayout"));
    auto switch_to = reinterpret_cast<Fn1>(script_function(container, L"switchToLayout"));
    if (!get_layout || !get_cur || !switch_to) return 14;
    // an unknown id would switch to the first layout (Container::switchToLayout): refused
    void* target = get_layout(nullptr, -1, container, string_var(layout)).v.p;
    if (!target) return 15;
    if (get_cur(nullptr, -1, container).v.p == target) return 1;
    switch_to(nullptr, -1, container, string_var(layout));
    return 2;
}

LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_APP + 1) return set_vis_mode(int(wp));
    if (msg == WM_COPYDATA) {
        const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (cd->dwData == 2 && cd->cbData == sizeof(SwitchLayout)) {
            SwitchLayout s = *static_cast<const SwitchLayout*>(cd->lpData);
            s.layout[63] = 0;
            return switch_layout(reinterpret_cast<HWND>(static_cast<UINT_PTR>(s.window)), s.layout);
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int __cdecl init() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = g_plugin.instance;
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(0, kClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_plugin.instance, nullptr);
    return 0;
}

void __cdecl quit() {
    if (g_wnd) DestroyWindow(g_wnd);
    g_wnd = nullptr;
    UnregisterClassW(kClass, g_plugin.instance);
}

} // namespace

extern "C" __declspec(dllexport) Plugin* __cdecl winampGetGeneralPurposePlugin() { return &g_plugin; }
