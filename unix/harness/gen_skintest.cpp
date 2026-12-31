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
//   WM_COPYDATA, dwData 3, data SwitchLayout {window, object id}
//     a click on that object of the layout window's layout, as a skin script's Button.leftClick does (its
//     onLeftClick and action): for a button the mouse doesn't reach in Winamp, one without an image
//     (Official_Midnight_Club_2_skin's vistoggle). Returns 2 when clicked, 10-13 when a lookup fails (10 not a
//     Wasabi window, 11 no script object, 12 no findObject, 13 no such object), 14 when it has no leftClick.
//
//   WM_COPYDATA, dwData 4, data SwitchLayout {window, "<sheet>:<page>"}
//     shows that page (from 0) of the layout window's sheet-th TabSheet (Wasabi:TabSheet, the windows walked depth
//     first, a parent before its children), as a script's TabSheet.setCurPage does: a tab state of the plan, whose
//     click point is where our tabs are, not Winamp's. Returns 2 when set, 10 not a Wasabi window, 13 no such
//     sheet.
//
//   WM_COPYDATA, dwData 5, data SetConfig {window, "{item guid}/<attribute>=<value>"}
//     sets that attribute of a script's config item (Config.newItem: registered with Wasabi's config service, so found
//     by its GUID) as the script's ConfigAttribute.setData does, its onDataChanged sent: a "config" step of the plan
//     (Bento's top panel content, chosen from a script's popup menu). Returns 2 when set, 10 a bad spec, 11 no service
//     API, 12 no config service, 13 no config API, 14 no such item, 15 no such attribute or not changed.
//
//   SendMessage(that window, WM_APP + 3, 0, 0): every Text of the skin's windows stops scrolling (ticker="0" through
//     setXmlParam; SongTickers too, ticker="off": see each_window)
//     its setXmlParam, as a script's would: Text::setTickering, which also puts the text back at its start), so
//     tickers aren't caught at some point of their scrolling. Returns how many Text were set.
//
//   SendMessage(that window, WM_APP + 4, 0, 0): every Layout of the skin's windows (hidden ones too) at scale 1, through
//     its setScale(1.0), as a script's would (onScale and all): the windows a skin's scripts scale at start
//     (LeopardxTNV's eq.maki: 0.85) captured unscaled, as foobar2000 has them (/winamp_skin_scale:1). Returns how many
//     Layouts were set.
//
//   SendMessage(that window, WM_APP + 2, command, ms): the virtual clock (only when Winamp was started with
//     SKINTEST_CLOCK=1 in its environment; returns -1 otherwise). Wasabi's timing all comes from timer.w5s: one OS
//     timer (SetTimer(NULL, ..., its server proc)) turns a wheel of timers, and GetTickCount says how many ticks a
//     late timer lost (animated layers and tickers catch up by them). Here timer.w5s's and gen_ff.dll's
//     GetTickCount and QueryPerformanceCounter read the virtual time, and timer.w5s's OS timer is taken over: its
//     proc is called from here once per period of virtual time (in_skintest.dll loads this plug-in before Winamp
//     loads gen_ff, so timer.w5s's SetTimer is hooked as it loads; an OS timer set before is dropped: the
//     multiplexer's first event runs at virtual time 0 when the clock starts, after the skin's load, whatever the
//     load pumped). The virtual time stands at 0 from the start
//     (the skin loads and its scripts start at 0); commands: 0 none, 1 advance to ms at the real pace (then stand
//     still there), 2 run on with real time, 4 (returns) the time of day on it (ms since midnight: gen_ff's
//     _time64 and GetSystemTimeAsFileTime follow the virtual time). Returns the virtual time (ms).
//     Command 7 (with or without the clock): the negative-delay guard (distribute_hook): 1 when patched, plus 16 for
//     every timer a script set with a negative delay, started at 0 ms instead of crashing timer.w5s.
//
// Built for x86 only (the test Winamp is 32-bit). Talks to Wasabi through its dispatch interfaces (Dispatchable:
// one virtual method, each argument passed by pointer); the GUIDs and message numbers are Winamp's
// (api_window.h, guiobject.h, scriptobj.h, objcontroller.h, sa.h, vcputypes.h, wasabi_std_wnd.h, gen.h;
// script functions by their names in container.cpp and layout.cpp).

#include <windows.h>

#include <cwchar>
#include <set>
#include <string>
#include <vector>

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
constexpr GUID kTextGuid = {0xefaa8672, 0x310e, 0x41fa, {0xb7, 0xdc, 0x85, 0xa9, 0x52, 0x5b, 0xcb, 0x4b}}; // scriptguid.h textGuid
constexpr GUID kGroupGuid = {0x45be95e5, 0x2072, 0x4191, {0x93, 0x5c, 0xbb, 0x5f, 0xf9, 0xf1, 0x17, 0xfd}}; // groupGuid
constexpr GUID kLayoutGuid = {0x60906d4e, 0x537e, 0x482e, {0xb0, 0x04, 0xcc, 0x94, 0x61, 0x88, 0x56, 0x72}}; // layoutGuid
constexpr int kCtlGetAncestorController = 1500;
constexpr wchar_t kWasabiClass[] = L"BaseWindow_RootWnd"; // its GWLP_USERDATA: the window's ifc_window

// Maki's value and exported-function shapes: a script function is called from C++ with no command and vsd -1.
// (scriptvar.h: packed, 12 bytes, the value at offset 4)
#pragma pack(push, 1)
struct ScriptVar {
    int type; // 2: int, 4: double, 6: string, 7: object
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
using Fn2 = ScriptVar(__cdecl*)(void* cmd, int vsd, void* object, ScriptVar a, ScriptVar b);

// WM_COPYDATA payload of the layout switch (dwData 2); the window as 32 bits, as window handles are
struct SwitchLayout {
    unsigned int window;
    wchar_t layout[64];
};

// WM_COPYDATA payload of a config step (dwData 5)
struct SetConfig {
    unsigned int window;
    wchar_t spec[256];
};

constexpr int kSvcGetServiceByGuid = 50;     // api_service
constexpr int kFactoryGetInterface = 300;    // waServiceFactory
constexpr int kConfigGetCfgItemByGuid = 50;  // api_config
constexpr int kCfgItemSetData = 820;         // CfgItem
constexpr GUID kConfigApiGuid = {0x470b890c, 0x4747, 0x4113, {0xab, 0xa5, 0xa8, 0xf8, 0xf4, 0xf8, 0xab, 0x7e}}; // configApiServiceGuid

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

// --- the virtual clock ---------------------------------------------------------------------------------------

bool g_clock = false;            // SKINTEST_CLOCK=1: hooks installed
DWORD g_base_tick = 0;           // GetTickCount at the start: the virtual time is added to it
LONGLONG g_base_qpc = 0, g_qpf = 1;
DWORD g_virtual = 0;             // ms
DWORD g_target = 0;              // advancing to (ms); ~0u: with real time
DWORD g_pace_real = 0, g_pace_virtual = 0; // where the real pace started
bool g_advancing = false;
TIMERPROC g_server = nullptr;    // timer.w5s's OS timer, taken over
UINT g_server_ms = 10;
constexpr UINT_PTR kServerId = 0x5157;
// The id its proc is called with: the multiplexer finds its server by it (timerMultiplexerServerProc). kServerId for
// one set through hook_set_timer; the OS timer's own for one set before this plug-in loaded (msg_hook)
UINT_PTR g_server_id = kServerId;
constexpr UINT_PTR kDriverId = 1;

decltype(&GetTickCount) real_tick = GetTickCount;
decltype(&SetTimer) real_set_timer = SetTimer;
decltype(&KillTimer) real_kill_timer = KillTimer;

// A thread waiting for the time to pass in a loop (while (GetTickCount() < t0 + dt): Wasabi has a few) would never
// see it pass while it stands still, and Winamp would hang (Nitrous_Audio_CTI's start did): read more than kSpin
// times with no driver tick between (its timer runs every 5 ms whenever the message loop does), the time creeps
// on by a millisecond.
DWORD g_spin = 0;
constexpr DWORD kSpin = 50000;
void spin() {
    if (++g_spin > kSpin) {
        g_spin = 0;
        ++g_virtual;
    }
}
DWORD WINAPI hook_tick() {
    spin();
    return g_base_tick + g_virtual;
}
// Wasabi tells double-clicks from two presses by GetTickCount (BaseWnd::checkDoubleClick: the last press within
// GetDoubleClickTime, read at every press). With the virtual clock standing still, presses far apart in real time
// (winamp_capture's "#vis_off" clicks in the held tracks state: EMP_2's lcd.normalvis then expanded its visualizer)
// would be a double-click: the delay is shortened by the real time the clock stood still since the previous press.
DWORD g_dbl_real = 0, g_dbl_virtual = 0;
bool g_dbl_seen = false;
UINT WINAPI hook_double_click_time() {
    const UINT delay = GetDoubleClickTime();
    const DWORD real = real_tick(), virt = g_virtual;
    long long held = 0;
    if (g_dbl_seen) held = static_cast<long long>(DWORD(real - g_dbl_real)) - static_cast<long long>(DWORD(virt - g_dbl_virtual));
    g_dbl_real = real, g_dbl_virtual = virt, g_dbl_seen = true;
    return held <= 0 ? delay : held >= static_cast<long long>(delay) ? 0 : static_cast<UINT>(delay - held);
}
// The time of day on the virtual clock too: gen_ff's _time64 (Maki's getTimeOfDay / getDate, through localtime)
// and GetSystemTimeAsFileTime read 2026-01-01 00:00:01 plus the virtual time (start_clock), so a skin's clock stands
// still with its timers and shows a time the capture tool knows exactly (clock command 4).
ULONGLONG g_base_ft = 0; // 2026-01-01 00:00:01 local (FILETIME, UTC): the time of day at virtual time 0
ULONGLONG virtual_ft() { return g_base_ft + ULONGLONG(g_virtual) * 10000; }
void WINAPI hook_system_time_ft(LPFILETIME f) {
    ULARGE_INTEGER u;
    u.QuadPart = virtual_ft();
    f->dwLowDateTime = u.LowPart;
    f->dwHighDateTime = u.HighPart;
}
__int64 __cdecl hook_time64(__int64* p) {
    const __int64 t = __int64((virtual_ft() - 116444736000000000ULL) / 10000000ULL); // since 1970, s
    if (p) *p = t;
    return t;
}
// gen_ff's rand (Maki's System.random, Wasabi's random32: window placement) on a generator of its own, the C
// runtime's (214013 / 2531011, 15 bits) seeded with 1, whatever srand is given (Wasabi seeds it with the time):
// a skin that picks something at random (New_York_Minute_Winamp5_Skin's start layout) picks the same in every run,
// as foobar2000's engine does on its test clock (Engine::random).
// It runs only once this plug-in has loaded: Winamp loads gen_ff first (Winamp/gen.cpp preload), and a script's
// random at onScriptLoaded is called before (a skin that picks its look at load gets a copy per variant in the
// tests, its rand.maki patched: New_York_Minute_Winamp5_Skin_rand0/_rand1).
unsigned g_rand = 1;
LONG g_rand_calls = 0; // command 6 returns it
int __cdecl hook_rand() {
    ++g_rand_calls;
    g_rand = g_rand * 214013u + 2531011u;
    return int(g_rand >> 16 & 0x7fff);
}
void __cdecl hook_srand(unsigned) {}
// The local time of day on it, ms since midnight.
LRESULT virtual_time_of_day() {
    ULARGE_INTEGER u;
    u.QuadPart = virtual_ft();
    FILETIME utc{u.LowPart, u.HighPart}, loc;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&utc, &loc) || !FileTimeToSystemTime(&loc, &st)) return -1;
    return LRESULT(((st.wHour * 60 + st.wMinute) * 60 + st.wSecond) * 1000 + st.wMilliseconds);
}
BOOL WINAPI hook_qpc(LARGE_INTEGER* c) {
    spin();
    c->QuadPart = g_base_qpc + LONGLONG(g_virtual) * g_qpf / 1000;
    return TRUE;
}
// The multiplexer's first event: it sets the resolution (SetTimer again, hooked) and the wheel up, and runs slice 0.
// timer.w5s's first OS timer is set before this plug-in loads (not hooked): its WM_TIMERs are swallowed (msg_hook),
// so the first event doesn't come at some point of the skin's load, but at virtual time 0 when the clock starts
// (clock_command): every timer set while the skin loads is then in the wheel set up by it (slice delay /
// resolution), as foobar2000's engine has them (Engine::first_run_tick).
bool g_first_event = false;
bool g_start_pending = false; // clock_command asked to advance: drive starts it
HHOOK g_msg_hook = nullptr;

UINT_PTR WINAPI hook_set_timer(HWND w, UINT_PTR id, UINT ms, TIMERPROC proc) {
    if (w || !proc) return real_set_timer(w, id, ms, proc);
    // its resolution set again in an event: the first one has come (the first SetTimer, timer.w5s's at its load
    // now that this plug-in loads first, doesn't count: the first event is still to come at virtual time 0)
    if (g_server) g_first_event = true;
    g_server = proc; // the multiplexer's server timer (it sets it again when its resolution changes)
    g_server_ms = ms ? ms : 10;
    g_server_id = kServerId;
    return kServerId;
}
BOOL WINAPI hook_kill_timer(HWND w, UINT_PTR id) {
    if (!w && id == kServerId) { g_server = nullptr; return TRUE; }
    return real_kill_timer(w, id);
}

// Winamp's song name text put back: when a volume or balance set (IPC_SETVOLUME's update_volume_text, a shuffle
// toggle, ...) shows its own text in the classic song name, draw_songname sets main window timer 40
// (UPDATE_DISPLAY_TIMER + 2, 1000 ms) for the title, whose update (main_timer: set_caption, IPC_CB_MISC_TITLE)
// brings the skin's System.onTitleChange. On the OS clock it came at whatever point of the virtual time the
// skin's load left it (a script's setVolume at load: Abducted 33-66 ms, Nokia_3300 264 ms); winamp.exe's
// SetTimer/KillTimer for it hooked, it runs on the virtual clock (drive), as the engine's (Engine::m_title_back_ms).
constexpr UINT_PTR kTitleTimer = 40;
HWND g_title_wnd = nullptr;
DWORD g_title_due = ~0u; // virtual ms
UINT_PTR WINAPI hook_exe_set_timer(HWND w, UINT_PTR id, UINT ms, TIMERPROC proc) {
    if (!w || id != kTitleTimer || proc) return real_set_timer(w, id, ms, proc);
    g_title_wnd = w;
    g_title_due = g_virtual + ms;
    return id;
}
BOOL WINAPI hook_exe_kill_timer(HWND w, UINT_PTR id) {
    if (!w || id != kTitleTimer) return real_kill_timer(w, id);
    if (w == g_title_wnd) g_title_due = ~0u;
    return TRUE;
}
// on a tick of the clock's grid, as the engine runs it (not at a hold's time off it)
void title_timer() {
    if (g_title_due == ~0u || g_virtual < g_title_due) return;
    g_title_due = ~0u;
    SendMessageW(g_title_wnd, WM_TIMER, kTitleTimer, 0);
}

// The import of fn (by name, from any DLL) in module m pointed at hook.
void patch_import(HMODULE m, const char* fn, void* hook) {
    auto* base = reinterpret_cast<BYTE*>(m);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (!d->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
        auto* addrs = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++addrs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto* by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (lstrcmpA(reinterpret_cast<const char*>(by_name->Name), fn) != 0) continue;
            DWORD old = 0;
            VirtualProtect(&addrs->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            addrs->u1.Function = reinterpret_cast<ULONG_PTR>(hook);
            VirtualProtect(&addrs->u1.Function, sizeof(void*), old, &old);
        }
    }
}

void patch_distribute();
std::set<HMODULE> g_patched;
SRWLOCK g_patch_lock = SRWLOCK_INIT; // patching: loads come from several threads (playback's)
void patch_wasabi() {
    AcquireSRWLockExclusive(&g_patch_lock);
    struct Unlock { ~Unlock() { ReleaseSRWLockExclusive(&g_patch_lock); } } unlock;
    patch_distribute(); // timer.w5s's negative-delay guard, as soon as it's loaded (after this plug-in now)
    for (const wchar_t* name : {L"timer.w5s", L"gen_ff.dll"}) {
        HMODULE m = GetModuleHandleW(name);
        if (!m || !g_patched.insert(m).second) continue;
        patch_import(m, "GetTickCount", reinterpret_cast<void*>(hook_tick));
        patch_import(m, "QueryPerformanceCounter", reinterpret_cast<void*>(hook_qpc));
        if (lstrcmpiW(name, L"gen_ff.dll") == 0) {
            patch_import(m, "_time64", reinterpret_cast<void*>(hook_time64));
            patch_import(m, "GetSystemTimeAsFileTime", reinterpret_cast<void*>(hook_system_time_ft));
            patch_import(m, "rand", reinterpret_cast<void*>(hook_rand));
            patch_import(m, "srand", reinterpret_cast<void*>(hook_srand));
            patch_import(m, "GetDoubleClickTime", reinterpret_cast<void*>(hook_double_click_time));
        }
        if (lstrcmpiW(name, L"timer.w5s") == 0) {
            patch_import(m, "SetTimer", reinterpret_cast<void*>(hook_set_timer));
            patch_import(m, "KillTimer", reinterpret_cast<void*>(hook_kill_timer));
        }
    }
}

// Winamp's own LoadLibrary, and that of every module loaded through it (gen_ff loads timer.w5s): a Wasabi module
// loaded after this plug-in is patched as it comes
void patch_loads(HMODULE m);
HMODULE WINAPI hook_load_w(LPCWSTR f) {
    HMODULE m = LoadLibraryW(f);
    if (m) patch_loads(m);
    patch_wasabi();
    return m;
}
HMODULE WINAPI hook_load_ex_w(LPCWSTR f, HANDLE h, DWORD fl) {
    HMODULE m = LoadLibraryExW(f, h, fl);
    if (m && !(fl & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE))) patch_loads(m);
    patch_wasabi();
    return m;
}
std::set<HMODULE> g_load_patched;
// Only Winamp's own modules (its folder: gen_ff, timer.w5s, the other plug-ins), not system ones
bool in_winamp_dir(HMODULE m) {
    wchar_t exe[MAX_PATH], mod[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH || !GetModuleFileNameW(m, mod, MAX_PATH)) return false;
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return false;
    const size_t dir = size_t(slash - exe) + 1;
    return _wcsnicmp(exe, mod, dir) == 0;
}
void patch_loads(HMODULE m) {
    if (m != GetModuleHandleW(L"gen_ff.dll") || !in_winamp_dir(m)) return; // gen_ff: it loads timer.w5s
    AcquireSRWLockExclusive(&g_patch_lock);
    const bool fresh = g_load_patched.insert(m).second;
    ReleaseSRWLockExclusive(&g_patch_lock);
    if (!fresh) return;
    patch_import(m, "LoadLibraryW", reinterpret_cast<void*>(hook_load_w));
    patch_import(m, "LoadLibraryExW", reinterpret_cast<void*>(hook_load_ex_w));
}

bool in_timer_module(const void* p) {
    HMODULE m = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<LPCWSTR>(p), &m) && m == GetModuleHandleW(L"timer.w5s");
}

// timer.w5s's unhooked OS timer: its proc taken over, its messages dropped (the clock calls the proc)
LRESULT CALLBACK msg_hook(int code, WPARAM wp, LPARAM lp) {
    auto* m = reinterpret_cast<MSG*>(lp);
    if (code == HC_ACTION && wp == PM_REMOVE && m->message == WM_TIMER && !m->hwnd && m->lParam &&
        in_timer_module(reinterpret_cast<void*>(m->lParam))) {
        if (!g_server) {
            // its proc from the message: its period is the resolution it was set to already, in an event before this
            // plug-in loaded (else SetTimer would have come here): gen_ff's DEFAULT_TIMERRESOLUTION
            g_server = reinterpret_cast<TIMERPROC>(m->lParam);
            g_server_id = m->wParam;
            g_server_ms = 33;
        }
        m->message = WM_NULL;
    }
    return CallNextHookEx(g_msg_hook, code, wp, lp);
}

void start_clock() {
    wchar_t v[8] = {};
    if (!GetEnvironmentVariableW(L"SKINTEST_CLOCK", v, 8) || v[0] != L'1') return;
    g_clock = true;
    g_base_tick = real_tick();
    LARGE_INTEGER q;
    QueryPerformanceFrequency(&q);
    g_qpf = q.QuadPart;
    QueryPerformanceCounter(&q);
    g_base_qpc = q.QuadPart;
    // the time of day starts just after 2026-01-01's local midnight (00:00:01.000 at virtual time 0), so a skin's clock
    // shows the same time in every capture and its goldens don't change with a recapture. Not 00:00:00: Maki's
    // getTimeOfDay (SystemObject::vcpu_getTimeOfDay) takes a first reading equal to its initial last one (0) as the
    // same second and adds the tick count since boot (Queensryche showed the uptime). The date 2026-01-01, as
    // foobar2000's test clock has it (Engine::unix_time, set_wall_clock): a skin's date the same in both (Azenis_2)
    SYSTEMTIME loc, utc;
    GetLocalTime(&loc);
    loc.wYear = 2026;
    loc.wMonth = loc.wDay = 1;
    loc.wHour = loc.wMinute = loc.wMilliseconds = 0;
    loc.wSecond = 1;
    FILETIME ft;
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &loc, &utc) || !SystemTimeToFileTime(&utc, &ft))
        GetSystemTimeAsFileTime(&ft);
    g_base_ft = (ULONGLONG(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    patch_wasabi();
    HMODULE exe = GetModuleHandleW(nullptr);
    patch_import(exe, "LoadLibraryW", reinterpret_cast<void*>(hook_load_w));
    patch_import(exe, "LoadLibraryExW", reinterpret_cast<void*>(hook_load_ex_w));
    patch_import(exe, "SetTimer", reinterpret_cast<void*>(hook_exe_set_timer));
    patch_import(exe, "KillTimer", reinterpret_cast<void*>(hook_exe_kill_timer));
    g_msg_hook = SetWindowsHookExW(WH_GETMESSAGE, msg_hook, nullptr, GetCurrentThreadId());
}

// The virtual time moved on to what the real pace allows (up to the target), timer.w5s's proc called once per
// period on the way.
void drive() {
    g_spin = 0;
    // a start asked for: the multiplexer's first event first, at the time it stands at (once its proc is known: the
    // first swallowed WM_TIMER), then on from there at the real pace
    if (g_start_pending) {
        if (!g_first_event) {
            if (!g_server) return;
            g_first_event = true;
            g_server(nullptr, WM_TIMER, g_server_id, hook_tick());
        }
        g_start_pending = false;
        g_pace_real = real_tick();
        g_pace_virtual = g_virtual;
        g_advancing = g_target > g_virtual;
    }
    if (!g_advancing) return;
    const DWORD real = real_tick() - g_pace_real;
    DWORD allowed = g_pace_virtual + real;
    if (g_target != ~0u && allowed > g_target) allowed = g_target;
    while (g_virtual < allowed) {
        // on the grid of periods from virtual 0, however long it was held between (at a time off it: a hold's target,
        // the busy-wait creep), as foobar2000's engine ticks (Engine::timer_tick_at)
        const DWORD step = g_server ? g_server_ms - g_virtual % g_server_ms : allowed - g_virtual;
        if (g_virtual + step > allowed) break;
        g_virtual += step;
        if (g_server) g_server(nullptr, WM_TIMER, g_server_id, hook_tick());
        title_timer();
    }
    if (g_target != ~0u && g_virtual + (g_server ? g_server_ms - g_virtual % g_server_ms : 0) > g_target) { // no tick before it
        g_virtual = g_target;
        g_advancing = false;
    }
}

// The VU levels a skin reads now (gen_ff wa2core.cpp core_getLeft/RightVuMeter: Winamp's export_vu_get, else the
// peak of the SA data's oscilloscope half x16): left | right << 8, | 1 << 16 when they came from the SA data.
LRESULT vu_levels() {
    using VuGet = int(__cdecl*)(int);
    using SaGet = char*(__cdecl*)(char*);
    using SaGetOld = char*(__cdecl*)();
    HWND wa = g_plugin.hwnd_parent;
    auto vu = reinterpret_cast<VuGet>(SendMessageW(wa, WM_USER, 0, 801));     // IPC_GETVUDATAFUNC
    if (reinterpret_cast<intptr_t>(vu) == -1) vu = nullptr;
    auto sa = reinterpret_cast<SaGet>(SendMessageW(wa, WM_USER, 2, 800));     // IPC_GETSADATAFUNC: export_sa_get
    auto sa_old = reinterpret_cast<SaGetOld>(SendMessageW(wa, WM_USER, 0, 800)); // export_sa_get_deprecated
    bool from_sa = false;
    auto sa_level = [&]() -> int {
        from_sa = true;
        char data[75 * 2 + 8] = {};
        const char* p = sa ? sa(data) : sa_old ? sa_old() : nullptr;
        if (!p) return 0;
        int m = 0;
        for (int i = 75; i < 150; i++) m = (std::max)(std::abs(m), int(p[i]));
        return (std::min)(255, m * 16);
    };
    int l = vu ? vu(0) : -1;
    if (l == -1) l = sa_level();
    int r = vu ? vu(1) : -1;
    if (r == -1 && vu) r = vu(0);
    if (r == -1) r = sa_level();
    return LRESULT(l & 0xff) | LRESULT(r & 0xff) << 8 | LRESULT(from_sa ? 1 : 0) << 16;
}

extern int g_timer_guard;
extern long g_negative_delays;

LRESULT clock_command(WPARAM cmd, LPARAM ms) {
    if (cmd == 5) return vu_levels();
    if (cmd == 7) return LRESULT(g_timer_guard | g_negative_delays << 4); // distribute_hook: patched (1), timers given 0 ms

    if (!g_clock) return -1;
    if (cmd == 4) return virtual_time_of_day();
    if (cmd == 6) return LRESULT(g_rand_calls);
    if (cmd == 1 || cmd == 2) { // started by drive
        g_target = cmd == 2 ? ~0u : DWORD(ms);
        g_advancing = false;
        g_start_pending = true;
        drive();
    }
    return LRESULT(g_virtual);
}

// An object's script method by name: its class controller's table, then its ancestors' (a Text's setXmlParam is
// GuiObject's).
void* script_function(void* object, const wchar_t* name) {
    void* ctl = call(object, kObjGetController, static_cast<void*>(nullptr));
    for (int depth = 0; ctl && depth < 16; ++depth) {
        const int n = call(ctl, kCtlGetNumFunctions, 0);
        const auto* f = call(ctl, kCtlGetExportedFunctions, static_cast<const FunctionDescriptor*>(nullptr));
        for (int i = 0; f && i < n; ++i)
            if (f[i].name && lstrcmpiW(f[i].name, name) == 0) return f[i].fn;
        ctl = call(ctl, kCtlGetAncestorController, static_cast<void*>(nullptr));
    }
    return nullptr;
}

ScriptVar string_var(const wchar_t* s);

// what each_window does to the objects: every Vis set to mode, (tickers) every Text's ticker off, or (scale) every
// Layout at scale 1
void each_window(void* w, std::set<void*>& seen, int mode, bool tickers, bool scale, int& count) {
    if (!w || !seen.insert(w).second) return;
    if (void* gui = call(w, kWndGetGuiObject, static_cast<void*>(nullptr)))
        if (void* obj = call(gui, kGuiGetScriptObject, static_cast<void*>(nullptr))) {
            if (scale) {
                if (call(obj, kObjGetInterface, static_cast<void*>(nullptr), kLayoutGuid, static_cast<int*>(nullptr)))
                    if (auto set_scale = reinterpret_cast<Fn1>(script_function(obj, L"setScale"))) {
                        ScriptVar v{};
                        v.type = 4; // double
                        v.v.d = 1.0;
                        set_scale(nullptr, -1, obj, v);
                        ++count;
                    }
            } else if (tickers) {
                // a Text: ticker="0"; any other object but a group (no skin script hears it, as a group's onSetXuiParam
                // would) gets ticker="off": gen_ff's SongTicker (no script class of its own) stops, back at its start;
                // the rest have no such parameter
                const bool text = call(obj, kObjGetInterface, static_cast<void*>(nullptr), kTextGuid, static_cast<int*>(nullptr)) != nullptr;
                const bool group = call(obj, kObjGetInterface, static_cast<void*>(nullptr), kGroupGuid, static_cast<int*>(nullptr)) ||
                                   call(obj, kObjGetInterface, static_cast<void*>(nullptr), kLayoutGuid, static_cast<int*>(nullptr));
                if (text || !group)
                    if (auto set_param = reinterpret_cast<Fn2>(script_function(obj, L"setXmlParam"))) {
                        set_param(nullptr, -1, obj, string_var(L"ticker"), string_var(text ? L"0" : L"off"));
                        if (text) ++count;
                    }
            } else if (call(obj, kObjGetInterface, static_cast<void*>(nullptr), kVisGuid, static_cast<int*>(nullptr))) {
                if (auto set_mode = reinterpret_cast<SetModeFn>(script_function(obj, L"setMode"))) {
                    ScriptVar v{};
                    v.type = 2;
                    v.v.i = mode;
                    set_mode(nullptr, -1, obj, v);
                    ++count;
                }
            }
        }
    const int n = call(w, kWndGetNumRootWndChildren, 0);
    for (int i = 0; i < n; ++i) each_window(call(w, kWndEnumRootWndChildren, static_cast<void*>(nullptr), i), seen, mode, tickers, scale, count);
}

struct VisitCtx {
    std::set<void*> seen;
    int mode = 0, count = 0;
    bool tickers = false, scale = false;
};

// Winamp's Wasabi windows (top-level layouts and their real child windows), each walked through its tree
BOOL CALLBACK visit(HWND h, LPARAM lp) {
    auto& c = *reinterpret_cast<VisitCtx*>(lp);
    wchar_t cls[64];
    if (GetClassNameW(h, cls, 64) && lstrcmpW(cls, kWasabiClass) == 0)
        each_window(reinterpret_cast<void*>(GetWindowLongPtrW(h, GWLP_USERDATA)), c.seen, c.mode, c.tickers, c.scale, c.count);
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

int tickers_off() {
    VisitCtx c;
    c.tickers = true;
    EnumWindows(visit_top, reinterpret_cast<LPARAM>(&c));
    return c.count;
}

int scale_one() {
    VisitCtx c;
    c.scale = true;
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

int left_click(HWND layout_wnd, const wchar_t* id) {
    wchar_t cls[64];
    if (!IsWindow(layout_wnd) || !GetClassNameW(layout_wnd, cls, 64) || lstrcmpW(cls, kWasabiClass) != 0) return 10;
    void* w = reinterpret_cast<void*>(GetWindowLongPtrW(layout_wnd, GWLP_USERDATA));
    void* gui = w ? call(w, kWndGetGuiObject, static_cast<void*>(nullptr)) : nullptr;
    void* layout = gui ? call(gui, kGuiGetScriptObject, static_cast<void*>(nullptr)) : nullptr;
    if (!layout) return 11;
    auto find_object = reinterpret_cast<Fn1>(script_function(layout, L"findObject")); // in its groups too
    if (!find_object) return 12;
    void* obj = find_object(nullptr, -1, layout, string_var(id)).v.p;
    if (!obj) return 13;
    auto click = reinterpret_cast<Fn0>(script_function(obj, L"leftClick"));
    if (!click) return 14;
    click(nullptr, -1, obj);
    return 2;
}

// The layout window's TabSheets (script objects with setCurPage: Wasabi:TabSheet), depth first, a parent first
void find_tabsheets(void* w, std::set<void*>& seen, std::vector<void*>& out) {
    if (!w || !seen.insert(w).second) return;
    if (void* gui = call(w, kWndGetGuiObject, static_cast<void*>(nullptr)))
        if (void* obj = call(gui, kGuiGetScriptObject, static_cast<void*>(nullptr)))
            if (script_function(obj, L"setCurPage")) out.push_back(obj);
    const int n = call(w, kWndGetNumRootWndChildren, 0);
    for (int i = 0; i < n; ++i) find_tabsheets(call(w, kWndEnumRootWndChildren, static_cast<void*>(nullptr), i), seen, out);
}

int set_tab(HWND layout_wnd, const wchar_t* spec) {
    wchar_t cls[64];
    if (!IsWindow(layout_wnd) || !GetClassNameW(layout_wnd, cls, 64) || lstrcmpW(cls, kWasabiClass) != 0) return 10;
    int sheet = 0, page = 0;
    if (swscanf_s(spec, L"%d:%d", &sheet, &page) != 2) return 13;
    std::set<void*> seen;
    std::vector<void*> sheets;
    find_tabsheets(reinterpret_cast<void*>(GetWindowLongPtrW(layout_wnd, GWLP_USERDATA)), seen, sheets);
    if (sheet < 0 || sheet >= int(sheets.size())) return 13;
    auto set_page = reinterpret_cast<Fn1>(script_function(sheets[sheet], L"setCurPage"));
    ScriptVar v{};
    v.type = 2;
    v.v.i = page;
    set_page(nullptr, -1, sheets[sheet], v);
    return 2;
}

// "{item guid}/<attribute>=<value>": see the header (dwData 5)
int set_config(const wchar_t* spec) {
    const wchar_t* slash = wcschr(spec, L'/');
    const wchar_t* eq = slash ? wcschr(slash, L'=') : nullptr;
    GUID g{};
    unsigned int d[11]{};
    if (!eq || swscanf_s(spec, L"{%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}", &d[0], &d[1], &d[2], &d[3], &d[4], &d[5], &d[6], &d[7], &d[8],
                         &d[9], &d[10]) != 11)
        return 10;
    g.Data1 = d[0];
    g.Data2 = static_cast<unsigned short>(d[1]);
    g.Data3 = static_cast<unsigned short>(d[2]);
    for (int i = 0; i < 8; ++i) g.Data4[i] = static_cast<unsigned char>(d[3 + i]);
    void* svc = reinterpret_cast<void*>(SendMessageW(g_plugin.hwnd_parent, WM_USER, 0, 3025)); // IPC_GET_API_SERVICE
    if (!svc || svc == reinterpret_cast<void*>(1)) return 11;
    void* factory = call(svc, kSvcGetServiceByGuid, static_cast<void*>(nullptr), kConfigApiGuid);
    if (!factory) return 12;
    void* config = call(factory, kFactoryGetInterface, static_cast<void*>(nullptr), 1);
    if (!config) return 13;
    void* item = call(config, kConfigGetCfgItemByGuid, static_cast<void*>(nullptr), g);
    if (!item) return 14;
    const std::wstring attr(slash + 1, eq);
    return call(item, kCfgItemSetData, 0, attr.c_str(), eq + 1) > 0 ? 2 : 15;
}

LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_APP + 1) return set_vis_mode(int(wp));
    if (msg == WM_APP + 2) return clock_command(wp, lp);
    if (msg == WM_APP + 3) return tickers_off();
    if (msg == WM_APP + 4) return scale_one();
    if (msg == WM_TIMER && wp == kDriverId) {
        drive();
        return 0;
    }
    if (msg == WM_COPYDATA) {
        const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (cd->dwData == 2 && cd->cbData == sizeof(SwitchLayout)) {
            SwitchLayout s = *static_cast<const SwitchLayout*>(cd->lpData);
            s.layout[63] = 0;
            return switch_layout(reinterpret_cast<HWND>(static_cast<UINT_PTR>(s.window)), s.layout);
        }
        if (cd->dwData == 3 && cd->cbData == sizeof(SwitchLayout)) {
            SwitchLayout s = *static_cast<const SwitchLayout*>(cd->lpData);
            s.layout[63] = 0;
            return left_click(reinterpret_cast<HWND>(static_cast<UINT_PTR>(s.window)), s.layout);
        }
        if (cd->dwData == 4 && cd->cbData == sizeof(SwitchLayout)) {
            SwitchLayout s = *static_cast<const SwitchLayout*>(cd->lpData);
            s.layout[63] = 0;
            return set_tab(reinterpret_cast<HWND>(static_cast<UINT_PTR>(s.window)), s.layout);
        }
        if (cd->dwData == 5 && cd->cbData == sizeof(SetConfig)) {
            SetConfig s = *static_cast<const SetConfig*>(cd->lpData);
            s.spec[255] = 0;
            return set_config(s.spec);
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Negative timer delays: timer.w5s's TimerMultiplexer::distribute puts a timer into slice ms / resolution + curslice
// of its wheel, which is past the wheel's start for ms below -resolution * (curslice + 1): a null slice, and Winamp
// crashes (--Vortex--'s scripts set one; timers set while the skin loads wait for the wheel, built at the first tick,
// whose distributeAll then crashes every time). Our engine starts such a timer at 0 ms (Timer::start), and so does
// Winamp here: distribute's two calls (addTimer, distributeAll) go through distribute_hook, which gives the timer
// (MultiplexedTimer: ms at +4) max(ms, 0) first. Only for the test Winamp's timer.w5s (5.9.2): its code checked
// byte for byte, else nothing is patched.
using Distribute = void(__fastcall*)(void* self, void* edx, int* timer); // __thiscall
Distribute g_distribute = nullptr;
int g_timer_guard = 0;      // 1: distribute patched
long g_negative_delays = 0; // the timers given 0 ms

void __fastcall distribute_hook(void* self, void* edx, int* timer) {
    if (timer && timer[1] < 0) {
        timer[1] = 0;
        ++g_negative_delays;
    }
    g_distribute(self, edx, timer);
}

void patch_distribute() {
    auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleW(L"timer.w5s"));
    if (!base || g_timer_guard) return;
    static const unsigned char code[] = {0x55, 0x8b, 0xec, 0x56, 0x8b, 0x75, 0x08, 0x8b, 0x46, 0x04, 0x99, 0xf7, 0x79, 0x08};
    unsigned char* fn = base + 0x47b2;
    unsigned char* calls[] = {base + 0x4698, base + 0x47fd};
    __try {
        if (memcmp(fn, code, sizeof code) != 0) return;
        for (unsigned char* c : calls)
            if (c[0] != 0xe8 || c + 5 + *reinterpret_cast<int*>(c + 1) != fn) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    g_distribute = reinterpret_cast<Distribute>(fn);
    for (unsigned char* c : calls) {
        DWORD old = 0;
        if (!VirtualProtect(c + 1, 4, PAGE_EXECUTE_READWRITE, &old)) return;
        *reinterpret_cast<int*>(c + 1) = static_cast<int>(reinterpret_cast<unsigned char*>(&distribute_hook) - (c + 5));
        VirtualProtect(c + 1, 4, old, &old);
    }
    FlushInstructionCache(GetCurrentProcess(), base, 0x10000);
    g_timer_guard = 1;
}

int __cdecl init() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = g_plugin.instance;
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(0, kClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_plugin.instance, nullptr);
    if (g_clock) {
        patch_wasabi();
        real_set_timer(g_wnd, kDriverId, 5, nullptr);
    }
    return 0;
}

void __cdecl quit() {
    if (g_msg_hook) UnhookWindowsHookEx(g_msg_hook);
    g_msg_hook = nullptr;
    if (g_wnd) DestroyWindow(g_wnd);
    g_wnd = nullptr;
    UnregisterClassW(kClass, g_plugin.instance);
}

} // namespace

extern "C" __declspec(dllexport) Plugin* __cdecl winampGetGeneralPurposePlugin() { return &g_plugin; }

// SKINTEST_CLOCK: the hooks in as soon as this DLL is loaded: by in_skintest.dll, as Winamp loads its input plug-ins,
// before it loads gen_ff (and the skin)
extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        patch_distribute(); // before the timer wheel's first tick, if it hasn't come yet
        start_clock();
    }
    return TRUE;
}
