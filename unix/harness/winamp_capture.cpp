// Development tool (not shipped): runs a portable Winamp once per skin and saves every visible
// top-level window of its process as a PNG, for side-by-side comparison with modern_harness.
//
//   winamp_capture.exe <winamp_dir> <out_dir> [--wait secs] [--list file] [--modes plan.txt] [--tracks folder] [--plugin gen_skintest.dll] [--close-running] [skin.wal ...]
//
// <winamp_dir> must be a portable copy (paths.ini with inidir=<winamp_dir>\Settings). On first use
// the current Settings folder is saved as Settings.clean; before each skin Settings is restored
// from it, so every skin starts with its defaults; the Settings found at the start are put back at the
// end. --plugin: the test helper gen_skintest.dll, installed in Winamp's Plugins for the run (it turns the
// visualizers off in the tracks state). A running Winamp is waited for (single instance), or closed with --close-running. Output: <out_dir>\<skin>\NN_<title>_WxH.png and
// windows.txt (first line "#workarea<TAB>l,t,r,b": the primary work area, which skin scripts read as the
// viewport; then one line per window: index, class, title, rect, ex-style, state, "t=" the local time it was taken
// (HH:MM:SS.mmm; also in tracks.txt and modes.txt), child texts). A skin the --modes plan
// marks "#about" (it declares skin.about.group) also gets about_WxH.png: that group as Preferences > Skins >
// Modern Skins > Current skin shows it. Preferences isn't opened for other skins (or without a plan).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "capture_util.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

// Sets skin= in [Winamp] and [WinampReg] of Winamp.ini, keeping the file's encoding as-is
// (Winamp writes it as ANSI/UTF-8 without BOM).
static bool set_skin(const fs::path& ini, const std::wstring& skin) {
    std::ifstream in(ini, std::ios::binary);
    if (!in) return false;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const std::string value = "skin=" + utf8(skin);
    std::string out, section;
    bool done_winamp = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos);
        std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos + 1);
        pos = e == std::string::npos ? text.size() : e + 1;
        std::string bare = line;
        while (!bare.empty() && (bare.back() == '\n' || bare.back() == '\r')) bare.pop_back();
        if (!bare.empty() && bare[0] == '[') {
            if (section == "[Winamp]" && !done_winamp) { out += value + "\r\n"; done_winamp = true; }
            section = bare;
        } else if ((section == "[Winamp]" || section == "[WinampReg]") && _strnicmp(bare.c_str(), "skin=", 5) == 0) {
            out += value + line.substr(bare.size());
            if (section == "[Winamp]") done_winamp = true;
            continue;
        }
        out += line;
    }
    if (!done_winamp) out += (section == "[Winamp]" ? "" : "[Winamp]\r\n") + value + "\r\n";
    std::ofstream o(ini, std::ios::binary | std::ios::trunc);
    o << out;
    return static_cast<bool>(o);
}

// [section] key=value in an ini file (added if missing).
static void set_ini_value(const fs::path& ini, const std::string& section, const std::string& key, const std::string& value) {
    std::ifstream in(ini, std::ios::binary);
    std::string t((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const size_t sec = t.find("[" + section + "]");
    if (sec == std::string::npos) return;
    const size_t next = t.find("\n[", sec + 1), end = next == std::string::npos ? t.size() : next + 1;
    const size_t k = t.find("\n" + key + "=", sec);
    if (k != std::string::npos && k < end) {
        const size_t v = k + 2 + key.size(), e = t.find_first_of("\r\n", v);
        t.replace(v, (e == std::string::npos ? t.size() : e) - v, value);
    } else {
        t.insert(t.find('\n', sec) + 1, key + "=" + value + "\r\n");
    }
    std::ofstream o(ini, std::ios::binary | std::ios::trunc);
    o << t;
}

static void set_winamp_value(const fs::path& ini, const std::string& key, const std::string& value) { set_ini_value(ini, "Winamp", key, value); }

struct Found { HWND hwnd; RECT rect; };

// Any winamp.exe running (the user's, or ours still shutting down). Winamp is single-instance: a second
// one hands its start-up to the running one and quits, which would leave nothing to capture.
// WINAMP_CAPTURE_TIMES=1: each phase's time since the tool started, on stdout.
static void mark(const char* what) {
    static const ULONGLONG t0 = GetTickCount64();
    static const bool on = getenv("WINAMP_CAPTURE_TIMES") != nullptr;
    if (on) printf("  %6llu ms  %s\n", GetTickCount64() - t0, what);
}

static bool g_close_running = false; // --close-running: ask a running Winamp to close instead of waiting

// which: the running one's PID and path, for the message; pid: its PID.
static bool winamp_running(std::wstring* which = nullptr, DWORD* pid = nullptr) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return FindWindowW(L"Winamp v1.x", nullptr) != nullptr;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        found = _wcsicmp(pe.szExeFile, L"winamp.exe") == 0;
        if (found && pid) *pid = pe.th32ProcessID;
        if (found && which) {
            wchar_t path[MAX_PATH] = L"?";
            DWORD n = MAX_PATH;
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                QueryFullProcessImageNameW(h, 0, path, &n);
                CloseHandle(h);
            }
            *which = L"PID " + std::to_wstring(pe.th32ProcessID) + L", " + path;
        }
    }
    CloseHandle(snap);
    return found || FindWindowW(L"Winamp v1.x", nullptr) != nullptr || FindWindowW(L"WinampPortable", nullptr) != nullptr;
}

// Asks a Winamp to close as its own Close does (WM_CLOSE to its main window, so it saves its settings).
static void close_winamp(DWORD pid) {
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (p == static_cast<DWORD>(lp) && (wcscmp(cls, L"Winamp v1.x") == 0 || wcscmp(cls, L"WinampPortable") == 0))
            PostMessageW(h, WM_CLOSE, 0, 0);
        return TRUE;
    }, static_cast<LPARAM>(pid));
}

// Waits (up to 10 minutes) for a running Winamp to be closed (with --close-running, asks it to close
// first); false if it stays.
static bool wait_for_no_winamp() {
    mark("waiting for no Winamp");
    std::wstring which;
    DWORD pid = 0;
    if (!winamp_running(&which, &pid)) return true;
    if (g_close_running) {
        fwprintf(stderr, L"Winamp is running (%ls): closing it...\n", which.c_str());
        close_winamp(pid);
    } else {
        fwprintf(stderr, L"Winamp is running (%ls): close it to continue (waiting)...\n", which.c_str());
    }
    for (int i = 0; i < 600; ++i) {
        Sleep(1000);
        if (!winamp_running()) {
            Sleep(500); // let it finish writing its settings
            mark("no Winamp");
            return true;
        }
    }
    fwprintf(stderr, L"Winamp still running: stopped\n");
    return false;
}

// Winamp gives the skin's main window its own title ("Winamp <version>", "<song> - Winamp") only when Explorer's
// taskbar registers a button for it (RegisterThumbnailTab, then on every status change): in the sandbox, run without
// Explorer (its "Activate Windows" watermark lands in the captures), that window keeps its container's name ("Main
// Window"). Done here as the taskbar would have it: the dialog box parent gen_ff sets (IPC_GETDIALOGBOXPARENT: the
// main layout, a new window after a layout switch) gets the title of Winamp's own main window. Called before each
// look at Winamp's windows; with Explorer there it changes nothing.
static void sync_main_title(DWORD pid) {
    struct Ctx { DWORD pid; HWND main; } c{pid, nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto& c = *reinterpret_cast<Ctx*>(lp);
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (p == c.pid && (wcscmp(cls, L"Winamp v1.x") == 0 || wcscmp(cls, L"WinampPortable") == 0)) { c.main = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&c));
    if (!c.main) return;
    DWORD_PTR r = 0;
    if (!SendMessageTimeoutW(c.main, WM_USER, 0, 365, SMTO_ABORTIFHUNG, 500, &r)) return; // IPC_GETDIALOGBOXPARENT
    const HWND parent = reinterpret_cast<HWND>(r);
    if (!parent || parent == c.main || !IsWindow(parent)) return;
    const std::wstring title = window_text(c.main);
    if (title.empty() || window_text(parent) == title) return;
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(parent, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title.c_str()), SMTO_ABORTIFHUNG, 500, &ignored);
}

static BOOL CALLBACK enum_proc(HWND h, LPARAM lp) {
    auto* p = reinterpret_cast<std::pair<DWORD, std::vector<Found>*>*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != p->first || !IsWindowVisible(h)) return TRUE;
    RECT r;
    GetWindowRect(h, &r);
    if (r.right - r.left < 2 || r.bottom - r.top < 2) return TRUE;
    // Winamp keeps its classic main window "visible" but fully transparent while a modern skin runs.
    BYTE alpha = 255;
    DWORD flags = 0;
    if ((GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_LAYERED) && GetLayeredWindowAttributes(h, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0)
        return TRUE;
    p->second->push_back({h, r});
    return TRUE;
}

static BOOL CALLBACK child_text_proc(HWND h, LPARAM lp) {
    std::wstring t = window_text(h);
    for (auto& c : t)
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    if (!t.empty()) *reinterpret_cast<std::wstring*>(lp) += L" | " + t;
    return TRUE;
}

// Every top-level window of Winamp (pid), to stderr: what a window the plan expects but didn't find was instead
// (class, title, rect, layered alpha; hidden and alpha-0 ones too).
static void list_windows(DWORD pid) {
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != static_cast<DWORD>(lp)) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, L"BaseWindow_RootWnd") != 0 && !IsWindowVisible(h)) return TRUE;
        RECT r{};
        GetWindowRect(h, &r);
        BYTE alpha = 255;
        DWORD flags = 0;
        const bool layered = (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_LAYERED) && GetLayeredWindowAttributes(h, nullptr, &alpha, &flags) && (flags & LWA_ALPHA);
        fwprintf(stderr, L"    window %ls \"%ls\" %ld,%ld %ldx%ld%ls alpha %d\n", cls, window_text(h).c_str(), r.left, r.top, r.right - r.left,
                 r.bottom - r.top, IsWindowVisible(h) ? L"" : L" hidden", layered ? int(alpha) : -1);
        return TRUE;
    }, static_cast<LPARAM>(pid));
}

// --modes: the click plan (capture_util.h). Each entry: a fresh Winamp, the steps, then that window captured in
// its new layout as M<n>_<title>_<layout>_WxH.png, listed in modes.txt ("id<TAB>layout<TAB>png").
static std::map<std::wstring, std::vector<PlanEntry>> g_plan; // by skin file stem
static std::set<std::wstring> g_about; // the plan's "#about<TAB>skin" lines: skins declaring skin.about.group
static std::map<std::wstring, int> g_settle; // the plan's "#settle" lines: the wait after the start, by skin stem
static std::map<std::wstring, int> g_settle_tracks; // "#settle_tracks": the wait after the tracks state is set up
static std::map<std::wstring, std::vector<PlanStep>> g_vis_off; // "#vis_off": the clicks that turn the visualizer off
static std::map<std::wstring, std::map<std::wstring, std::vector<PlanStep>>> g_vis_off_mode; // "#vis_off_mode": a tracks shade's
static std::map<std::wstring, std::wstring> g_color_theme; // "#colortheme": the gammaset the skin starts in
static std::map<std::wstring, std::vector<std::pair<std::wstring, std::wstring>>> g_configs; // "#config": script settings
static std::map<std::wstring, int> g_tracks_pos;    // "#tracks_pos": where the tracks state is paused (ms; else 0:05)

// Added to the plan's waits (after the start and after a click): they're the harness's simulated time, Winamp runs
// behind it (loading the skin's images and scripts in real time); a capture 0.7 s later caught The_HP_Winamp_Skin
// and The_Official_Grind settled, where the plain wait caught them still changing.
// The harness and foobar2000's clock follow the capture's own time ("t="), so clocks aren't affected.
constexpr int kRealTimeMargin = 700;

// The wait after the start: the plan's measure for the skin (+ kRealTimeMargin), else --wait.
static int start_wait(const fs::path& skin_src, int wait_ms) {
    const auto it = g_settle.find(skin_src.stem().wstring());
    return it != g_settle.end() ? it->second + kRealTimeMargin : wait_ms;
}
static std::map<std::wstring, std::vector<std::string>> g_windows; // plan's "#container" lines: names by skin stem

// Every declared window of the skin open at start: Wasabi's saved "activated" (and "everloaded") windows in
// studio.xnf, keyed by window name, set to 1 for each.
static void open_all(const fs::path& settings, const fs::path& skin_src) {
    const auto it = g_windows.find(skin_src.stem().wstring());
    if (it == g_windows.end()) return;
    const fs::path xnf = settings / L"studio.xnf";
    std::ifstream in(xnf, std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    auto esc = [](const std::string& s) {
        std::string r;
        for (char c : s) r += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '"' ? "&quot;" : std::string(1, c);
        return r;
    };
    for (const char* section : {"activated", "everloaded"}) {
        const std::string open = std::string("<section name=\"") + section + "\">";
        size_t a = d.find(open);
        if (a == std::string::npos) {
            fprintf(stderr, "%s: studio.xnf has no %s section: windows not opened\n", utf8(skin_src.filename().wstring()).c_str(), section);
            continue;
        }
        for (const std::string& name : it->second) {
            const size_t end = d.find("</section>", a);
            const std::string entry = "<entry name=\"" + esc(name) + "\" value=\"";
            const size_t e = d.find(entry, a);
            if (e != std::string::npos && e < end) {
                const size_t v = e + entry.size(), q = d.find('"', v);
                d.replace(v, q - v, "1");
            } else {
                const size_t line = d.rfind('\n', end) + 1; // before the closing tag's indentation
                d.insert(line, "        " + entry + "1\" />\r\n");
            }
        }
    }
    std::ofstream o(xnf, std::ios::binary | std::ios::trunc);
    o << d;
}

// A global Wasabi setting in studio.xnf (the "{00000000-...}" section): key="value", replaced or added.
static void set_xnf_value(const fs::path& xnf, const std::string& key, const std::string& value) {
    std::ifstream in(xnf, std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const std::string sec = "<section name=\"{00000000-0000-0000-0000-000000000000}\">", entry = "<entry name=\"" + key + "\" value=\"";
    const size_t s = d.find(sec);
    if (s == std::string::npos) return;
    if (const size_t e = d.find(entry, s); e != std::string::npos) {
        const size_t v = e + entry.size();
        d.replace(v, d.find('"', v) - v, value);
    } else {
        const size_t line = d.find('\n', s) + 1;
        d.insert(line, "      " + entry + value + "\" />\r\n");
    }
    std::ofstream o(xnf, std::ios::binary | std::ios::trunc);
    o << d;
}

// The skin's color theme as Wasabi saved it last (SkinApi::colortheme_setColorSet: "Color Themes/<skin name>", the
// skin's file name without its extension; GammaMgr::loadDefault reads it at the skin's load): studio.xnf's global
// section's "Color Themes" section, made when there's none.
static void set_color_theme(const fs::path& xnf, const std::wstring& skin, const std::wstring& theme) {
    std::ifstream in(xnf, std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    auto esc = [](const std::string& s) {
        std::string r;
        for (char c : s) r += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '"' ? "&quot;" : std::string(1, c);
        return r;
    };
    const std::string entry = "<entry name=\"" + esc(utf8(skin)) + "\" value=\"", value = esc(utf8(theme));
    // the global section's own child (6 spaces in): skins' windows have "Color Themes" sections of their own deeper
    const std::string glob = "<section name=\"{00000000-0000-0000-0000-000000000000}\">", sec = "\n      <section name=\"Color Themes\">";
    const size_t g = d.find(glob);
    if (g == std::string::npos) return;
    size_t s = d.find(sec, g);
    if (s == std::string::npos) {
        const size_t line = d.find('\n', g) + 1;
        d.insert(line, "      <section name=\"Color Themes\">\r\n        " + entry + value + "\" />\r\n      </section>\r\n");
    } else {
        s += sec.size();
        const size_t end = d.find("</section>", s), e = d.find(entry, s);
        if (e != std::string::npos && e < end) {
            const size_t v = e + entry.size();
            d.replace(v, d.find('"', v) - v, value);
        } else {
            d.insert(d.rfind('\n', end) + 1, "        " + entry + value + "\" />\r\n");
        }
    }
    std::ofstream o(xnf, std::ios::binary | std::ios::trunc);
    o << d;
}

// studio.xnf without the windows Wasabi saved per skin ('<section name="Skin:...">': positions, sizes, layouts):
// every skin starts with its own defaults, as foobar2000's test profiles start without our saved skin state.
static void clear_skin_state(const fs::path& xnf) {
    std::ifstream in(xnf, std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const std::string open = "<section name=\"Skin:", sec = "<section", close = "</section>";
    for (size_t s; (s = d.find(open)) != std::string::npos;) {
        size_t p = s + open.size();
        int depth = 1;
        while (depth > 0) {
            const size_t o = d.find(sec, p), c = d.find(close, p);
            if (c == std::string::npos) return; // malformed: leave it
            if (o != std::string::npos && o < c) {
                ++depth;
                p = o + sec.size();
            } else {
                --depth;
                p = c + close.size();
            }
        }
        const size_t from = d.rfind('\n', s) + 1, to = d.find('\n', p);
        d.erase(from, (to == std::string::npos ? d.size() : to + 1) - from);
    }
    std::ofstream o(xnf, std::ios::binary | std::ios::trunc);
    o << d;
}

// The fresh Settings for a capture: every declared window of the skin open, Winamp's own Media Library, Video and
// AVS closed (they aren't tested, and foobar2000 doesn't open its elements for them at start: the skin's buttons
// for them are lit the same way in both), the title standing still (foobar2000's tests: the same).
// tracks: for the tracks state (the visualizer off).
static void prepare_settings(const fs::path& settings, const fs::path& skin_src, bool tracks = false) {
    clear_skin_state(settings / L"studio.xnf");
    if (const auto t = g_color_theme.find(skin_src.stem().wstring()); t != g_color_theme.end())
        set_color_theme(settings / L"studio.xnf", skin_src.stem().wstring(), t->second);
    // the skin's script settings the tests start with (#config): a script's ConfigAttribute is kept by its name
    // alone in the global section (Attribute::mkTag: its item's prefix, none for a script's newItem, and the name)
    if (const auto c = g_configs.find(skin_src.stem().wstring()); c != g_configs.end())
        for (const auto& [name, value] : c->second) {
            auto esc = [](const std::string& s) {
                std::string r;
                for (char ch : s) r += ch == '&' ? "&amp;" : ch == '<' ? "&lt;" : ch == '>' ? "&gt;" : ch == '"' ? "&quot;" : std::string(1, ch);
                return r;
            };
            set_xnf_value(settings / L"studio.xnf", esc(utf8(name)), esc(utf8(value)));
        }
    open_all(settings, skin_src);
    set_ini_value(settings / L"Plugins" / L"gen_ml.ini", "gen_ml_config", "visible", "0");
    set_winamp_value(settings / L"Winamp.ini", "video_open", "0");
    // no video support (In.cpp: no_video clears g_has_video_plugin), as foobar2000 has none: System.hasVideoSupport 0,
    // so skins lay out without their video parts (Bento's Video tab, before Visualization)
    set_winamp_value(settings / L"Winamp.ini", "no_video", "1");
    set_winamp_value(settings / L"Winamp.ini", "visplugin_autoexec", "0");
    set_winamp_value(settings / L"Winamp.ini", "autoscrollname", "0");
    // The visualizer (foobar2000's test profiles the same): the spectrum without tracks, off with them: starting a
    // track it plays a loading animation that the paused tracks state freezes at any frame. Modern skins follow
    // Wasabi's own setting, classic ones Winamp.ini's sa.
    set_xnf_value(settings / L"studio.xnf", "Spectrum analyzer mode", tracks ? "0" : "1");
    set_winamp_value(settings / L"Winamp.ini", "sa", tracks ? "0" : "1");
}

// Wasabi's script failure (Guru::spawn: a skin's MAKI script stopped, "Winamp Script Failure" with its Guru Meditation
// code and the script's file, only painted): a window of Winamp's in Guru's place (guru_like) holding its thread's mouse capture,
// Winamp's message loop serving nothing else until it's clicked. Its picture kept as script_failure.png (the
// first one) and each one listed in script_failures.txt ("state<TAB>png") in the skin's capture folder, so skintest
// reports the skin (to be fixed as <name>_patched); then clicked away. The skin's capture ends there (its script
// is dead, what follows isn't the skin): broken.txt says so (end_on_script_failure), as for a skin Winamp can't show.
static fs::path g_skin_out;   // the skin's capture folder
static std::wstring g_state;  // what's being captured: "start", "<id>:<layout>" (a plan entry), "tracks"
static std::wstring g_script_failed; // why, once a script failure showed: "Winamp Script Failure in <state> (...)"
// Guru::spawn's place: 640 px wide, centred at the top of the primary monitor's work area (Wasabi's viewport), as
// tall as 7 or 9 lines of 14 pt text. A skin's own 640 px window holding the capture (Abducted's stick slider while
// dragged) isn't one.
static bool guru_like(const RECT& r) {
    if (r.right - r.left != 640 || r.bottom - r.top > 240) return false;
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) return false;
    for (const RECT& v : {mi.rcWork, mi.rcMonitor})
        if (r.top == v.top && r.left == v.left + (v.right - v.left - 640) / 2) return true;
    return false;
}
static void script_failure(const std::vector<Found>& wins) {
    for (const auto& f : wins) {
        if (!guru_like(f.rect)) continue;
        GUITHREADINFO gi{}; gi.cbSize = sizeof(gi);
        const bool captures = GetGUIThreadInfo(GetWindowThreadProcessId(f.hwnd, nullptr), &gi) && gi.hwndCapture == f.hwnd;
        // or a blank-titled tool window (Guru's: ex 0x80; the skin's windows are titled, ex 0x10), once the mouse
        // capture is gone (resubmitted.LichtenStein's Seek.maki in the tracks state: lost to the tool's activations)
        const LONG_PTR ex = GetWindowLongPtrW(f.hwnd, GWL_EXSTYLE);
        const bool guru_window = window_text(f.hwnd).empty() && (ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_ACCEPTFILES);
        if (!captures && !guru_window) continue;
        Sleep(3500); // its text blinks for 3.2 s (Guru::timerCallback), then stays
        std::error_code ec;
        const fs::path png = g_skin_out / L"script_failure.png";
        if (!g_skin_out.empty() && !fs::exists(png, ec)) {
            bool from_screen = false;
            const std::vector<BYTE> px = grab(f.hwnd, f.rect, from_screen);
            if (!px.empty()) write_png(px, f.rect.right - f.rect.left, f.rect.bottom - f.rect.top, png.wstring());
        }
        if (!g_skin_out.empty())
            std::ofstream(g_skin_out / L"script_failures.txt", std::ios::binary | std::ios::app) << utf8(g_state) << "\tscript_failure.png\r\n";
        fwprintf(stderr, L"%ls: %ls: Winamp Script Failure (script_failure.png)\n", g_skin_out.filename().c_str(), g_state.c_str());
        if (g_script_failed.empty()) g_script_failed = L"Winamp Script Failure in " + g_state + L" (script_failure.png)";
        const LPARAM at = MAKELPARAM(320, 10);
        PostMessageW(f.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at);
        PostMessageW(f.hwnd, WM_LBUTTONUP, 0, at);
        Sleep(300);
    }
}

// Winamp's start-up prompts that would block it (e.g. ml_pmp asking whether a removable drive is a portable
// player): answered No. Internet Explorer's "Script Error" dialogs (a skin's browser object showing a page whose
// scripts fail, Shark_by_HH's): closed, as they'd cover the skin's windows in the captures. Called before every capture.
static void dismiss_prompts(DWORD pid) {
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
    sync_main_title(ctx.first);
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    script_failure(wins);
    bool dismissed = false;
    for (const auto& f : wins) {
        wchar_t cls[64] = {};
        GetClassNameW(f.hwnd, cls, 64);
        if (wcscmp(cls, L"Internet Explorer_TridentDlgFrame") == 0) {
            PostMessageW(f.hwnd, WM_CLOSE, 0, 0);
            dismissed = true;
            continue;
        }
        if (wcscmp(cls, L"#32770") != 0 || window_text(f.hwnd) != L"Winamp Portable Music Player Support") continue;
        if (HWND no = GetDlgItem(f.hwnd, IDNO)) SendMessageW(no, BM_CLICK, 0, 0);
        else PostMessageW(f.hwnd, WM_CLOSE, 0, 0);
        dismissed = true;
    }
    if (dismissed) Sleep(300);
}

static HWND find_window(DWORD pid, const std::wstring& id, const std::wstring& name);

// A dialog of Winamp's other than the start-up prompts dismiss_prompts answers (e.g. "error parsing xml layer"):
// its title and texts, '' if none.
static std::wstring error_dialog(DWORD pid) {
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
    sync_main_title(ctx.first);
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    for (const auto& f : wins) {
        wchar_t cls[64] = {};
        GetClassNameW(f.hwnd, cls, 64);
        if (wcscmp(cls, L"#32770") != 0) continue;
        std::wstring t = window_text(f.hwnd);
        if (t == L"Winamp Portable Music Player Support") continue;
        EnumChildWindows(f.hwnd, child_text_proc, reinterpret_cast<LPARAM>(&t));
        for (auto& c : t)
            if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        return t;
    }
    return L"";
}

// Winamp crashed: its Error Reporter (gen_crasher's dialog in Winamp, then reporter.exe, which tries to mail the
// report: "no email program" in the sandbox) instead of the skin's windows (--Vortex--). Why, or ''.
static std::wstring crashed(HANDLE process) {
    if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return L"Winamp exited";
    bool found = false;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        if (window_text(h).rfind(L"Winamp Error Reporter", 0) == 0) *reinterpret_cast<bool*>(lp) = true;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    if (!found) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
                found = _wcsicmp(pe.szExeFile, L"reporter.exe") == 0;
            CloseHandle(snap);
        }
    }
    return found ? L"Winamp crashed (Error Reporter)" : L"";
}

// Ends Winamp's Error Reporter (reporter.exe) left by a crash, so its windows don't stay for the next skin.
static void kill_reporter() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, L"reporter.exe") == 0)
            if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID)) {
                TerminateProcess(h, 0);
                WaitForSingleObject(h, 5000);
                CloseHandle(h);
            }
    CloseHandle(snap);
}

// --clock (with --plugin): the start state captured at a fixed virtual time (gen_skintest's virtual clock, by
// SKINTEST_CLOCK=1 in Winamp's environment): Wasabi's time stands at 0 while the skin loads, then advances at
// the real pace to the skin's settle time and stands still there for the captures, so every looping animation
// shows the frame of that moment. Modes and tracks run on real time.
static bool g_clock = false;
static int g_clock_held = -1; // the virtual time the last start was held at (ms; -1: none)
static std::string g_clock_tod; // the time of day when it got there (skins' clocks stand still at it, as their timers)

// gen_skintest's clock command (0 none, 1 advance to ms, 2 real time): the virtual time, -1 without it.
static long long clock_command(int cmd, int ms = 0) {
    HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
    return h ? static_cast<long long>(static_cast<LONG_PTR>(SendMessageW(h, WM_APP + 2, static_cast<WPARAM>(cmd), ms))) : -1;
}

// gen_skintest: every Layout at scale 1 (Layout.setScale(1.0)) once the skin's scripts have started: windows a skin's
// scripts scale (LeopardxTNV's EQ at 0.85) are captured unscaled, as foobar2000 sets its own (/winamp_skin_scale:1).
// How many Layouts were set; -1 without the plug-in.
static int scale_one() {
    HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
    return h ? static_cast<int>(SendMessageW(h, WM_APP + 4, 0, 0)) : -1;
}

// gen_skintest: every Text's ticker off (and its text back at the start), so no capture catches a ticker part way;
// foobar2000 and the harness don't scroll them either (/winamp_skin_tickers:off). Sent as the skin shows (nothing
// has scrolled yet on the held clock), and again before captures (a layout a click switched to, or a text that
// changed, starts with its own ticker); then a moment to repaint. How many Text were set; -1 without the plug-in.
static int tickers_off(bool repaint = true) {
    HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
    const int scaled = scale_one();
    const int n = h ? static_cast<int>(SendMessageW(h, WM_APP + 3, 0, 0)) : -1;
    if ((n > 0 || scaled > 0) && repaint) Sleep(150);
    return n;
}

// The time of day on gen_skintest's virtual clock (what Wasabi reads, so what a held skin's clock shows):
// "HH:MM:SS.mmm"; the real one without it.
static std::string clock_time_of_day() {
    const long long v = clock_command(4);
    if (v < 0 || v >= 24LL * 3600 * 1000) return local_time_ms();
    char b[16];
    snprintf(b, sizeof b, "%02d:%02d:%02d.%03d", int(v / 3600000), int(v / 60000 % 60), int(v / 1000 % 60), int(v % 1000));
    return b;
}

// A modern skin's main window title: "Winamp <version>", or "<song> - Winamp" (" - Winamp" after a layout switch
// without one; "<song> - Winamp [Paused]" in the tracks state). "Winamp " and a digit only: not a container titled
// "Winamp Browser" (Framy's, listed before the main window in the tracks state).
static bool winamp_main_title(const std::wstring& title) {
    return title == L"Winamp" || (title.rfind(L"Winamp ", 0) == 0 && title.size() > 7 && iswdigit(title[7])) ||
           (title.size() >= 9 && title.compare(title.size() - 9, 9, L" - Winamp") == 0) ||
           (title.size() >= 18 && title.compare(title.size() - 18, 18, L" - Winamp [Paused]") == 0);
}

// The skin's main window shown, faded in or not (with the virtual clock held, Wasabi's fade-in doesn't run).
static bool main_window_up(DWORD pid) {
    sync_main_title(pid);
    struct Ctx { DWORD pid; bool found; } c{pid, false};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto& c = *reinterpret_cast<Ctx*>(lp);
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != c.pid || !IsWindowVisible(h)) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        const std::wstring title = window_text(h);
        if (wcscmp(cls, L"BaseWindow_RootWnd") == 0 && winamp_main_title(title)) { c.found = true; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&c));
    return c.found;
}

// Waits until the process uses under 5 ms of CPU in each of 3 periods of 50 ms in a row: how long that took, -1
// after 5 s.
static int wait_idle(HANDLE process) {
    auto cpu = [&] {
        FILETIME c, e, k, u;
        if (!GetProcessTimes(process, &c, &e, &k, &u)) return 0ULL;
        return ((ULARGE_INTEGER{{k.dwLowDateTime, k.dwHighDateTime}}.QuadPart) +
                (ULARGE_INTEGER{{u.dwLowDateTime, u.dwHighDateTime}}.QuadPart)) / 10000; // ms
    };
    const ULONGLONG t0 = GetTickCount64();
    unsigned long long last = cpu();
    for (int quiet = 0; quiet < 3;) {
        if (GetTickCount64() - t0 > 5000) return -1;
        Sleep(50);
        const unsigned long long now = cpu();
        quiet = now - last < 5 ? quiet + 1 : 0;
        last = now;
    }
    return static_cast<int>(GetTickCount64() - t0) - 150;
}

// gen_skintest's virtual clock advanced to ms (at the real pace) and held there; false (with a message) when it
// doesn't get there.
static bool advance_clock(const fs::path& skin_src, int ms) {
    const long long at = clock_command(1, ms);
    long long now = at;
    // it moves at the real pace: standing still for 1 s, it's stuck (Winamp's thread in a loop of its own that
    // doesn't dispatch gen_skintest's timer, e.g. a press on a resize grip), not worth the whole wait
    ULONGLONG moved = GetTickCount64();
    for (int i = 0; now >= 0 && now < ms && i < (ms + 15000) / 20; ++i) {
        Sleep(20);
        const long long was = now;
        now = clock_command(0);
        if (now != was) moved = GetTickCount64();
        else if (GetTickCount64() - moved > 1000) break;
    }
    if (now == ms) {
        printf("%s: virtual clock held at %d ms (from %lld)\n", utf8(skin_src.filename().wstring()).c_str(), ms, at);
        return true;
    }
    fwprintf(stderr, L"%ls: virtual clock %ls (at %lld ms)\n", skin_src.filename().c_str(),
             now < 0 ? L"not running (no gen_skintest?)" : L"didn't reach its time", now);
    return false;
}

// After Winamp's start: its skin window shown (the skin's scripts start then), then the skin's settle time.
// '' when it started; else why the skin is broken in Winamp: Winamp exited, an error dialog with no skin window
// (for 1 s), or no skin window in 15 s.
static fs::path g_crash_out; // the skin's capture folder (keep_crash)
static std::wstring wait_started(PROCESS_INFORMATION& pi, const fs::path& skin_src, int wait_ms, bool clock = false) {
    mark("started");
    WaitForInputIdle(pi.hProcess, 10000);
    mark("input idle");
    int dialog_for = 0;
    for (int i = 0; !find_window(pi.dwProcessId, L"main", L"") && !(clock && main_window_up(pi.dwProcessId)); ++i) {
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            wchar_t why[64];
            swprintf_s(why, L"Winamp exited at start (%08lx)", code);
            return why;
        }
        if (i >= 300) return L"no skin window in 15 s";
        dismiss_prompts(pi.dwProcessId);
        if (!g_script_failed.empty()) return g_script_failed;
        const std::wstring err = error_dialog(pi.dwProcessId);
        dialog_for = err.empty() ? 0 : dialog_for + 1;
        if (dialog_for >= 20) return L"error dialog: " + err;
        Sleep(50);
    }
    mark("skin window shown");
    if (clock) {
        // gen_skintest answers once Winamp has run its init(), after gen_ff's and gen_ml's (gen.cpp's preload order):
        // a prompt during theirs (Dragon_v3.0's start) holds it up while the skin already shows. Waited for, the
        // prompts dismissed meanwhile; its clock is held at 0 until then (DllMain), so the wait doesn't count.
        int i = 0;
        for (; i < 500 && !FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr); ++i) {
            if (i == 10) {
                if (const std::wstring d = error_dialog(pi.dwProcessId); !d.empty())
                    fwprintf(stderr, L"%ls: dialog while gen_skintest waits: %ls\n", skin_src.filename().c_str(), d.c_str());
            }
            dismiss_prompts(pi.dwProcessId);
            Sleep(20);
        }
        if (i >= 10) printf("%s: gen_skintest up after %d ms\n", utf8(skin_src.filename().wstring()).c_str(), i * 20);
    }
    if (clock) {
        // Held at 0 until Winamp is idle: it is still busy after its skin window shows, and what it sends the
        // skin then came at some point of the running virtual time (Abducted's notifier fade, started from a
        // 100 ms timer of a start-up callback: from ~0.5 s, now ~0.17 s, a tick apart between runs).
        const int ms = wait_idle(pi.hProcess);
        if (ms < 0) printf("%s: Winamp not idle after 5 s\n", utf8(skin_src.filename().wstring()).c_str());
        else printf("%s: Winamp idle after %d ms\n", utf8(skin_src.filename().wstring()).c_str(), ms);
        mark("idle");
    }
    tickers_off(false);
    const int settle = start_wait(skin_src, wait_ms);
    g_clock_held = -1;
    if (clock) {
        if (advance_clock(skin_src, settle)) {
            g_clock_held = settle;
            g_clock_tod = clock_time_of_day();
        }
    } else {
        Sleep(static_cast<DWORD>(settle));
    }
    tickers_off();
    dismiss_prompts(pi.dwProcessId);
    mark("settled");
    return crashed(pi.hProcess); // a crash once the skin showed (in its scripts' start, its settle time)
}

// A crash's report (gen_crasher's _crash.log and _crash.dmp in Settings\Plugins, which the next start's fresh
// Settings would delete): kept as crash.log / crash.dmp with the skin's capture (the last crash of its run).
static void keep_crash(const fs::path& winamp) {
    const fs::path dir = winamp / L"Settings" / L"Plugins";
    std::error_code ec;
    if (g_crash_out.empty() || !fs::exists(dir / L"_crash.log", ec)) return;
    for (const wchar_t* f : {L"log", L"dmp"}) {
        fs::copy_file(dir / (std::wstring(L"_crash.") + f), g_crash_out / (std::wstring(L"crash.") + f), fs::copy_options::overwrite_existing, ec);
        fs::remove(dir / (std::wstring(L"_crash.") + f), ec);
    }
}

static bool reporter_running() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        found = _wcsicmp(pe.szExeFile, L"reporter.exe") == 0;
    CloseHandle(snap);
    return found;
}

static void kill(PROCESS_INFORMATION& pi) {
    // a crash: gen_crasher writes its dump, then starts reporter.exe; ended once that runs (15 s at most), so the
    // dump is whole (keep_crash)
    if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0 && !crashed(pi.hProcess).empty())
        for (int i = 0; i < 300 && !reporter_running(); ++i) Sleep(50);
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 10000);
    kill_reporter();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

// Settings restored, the skin selected, Winamp started and given the skin's settle time (start_wait).
// clock: on gen_skintest's virtual clock (held at 0 while the skin loads, then at its settle time: wait_started).
static bool launch(const fs::path& winamp, const fs::path& skin_src, int wait_ms, PROCESS_INFORMATION& pi, bool tracks = false,
                   bool clock = false) {
    if (!wait_for_no_winamp()) return false;
    keep_crash(winamp);
    const fs::path settings = winamp / L"Settings", clean = winamp / L"Settings.clean";
    std::error_code ec;
    fs::remove_all(settings, ec);
    fs::copy(clean, settings, fs::copy_options::recursive, ec);
    if (ec) { fwprintf(stderr, L"%ls: can't restore Settings\n", skin_src.filename().c_str()); return false; }
    prepare_settings(settings, skin_src, tracks);
    const fs::path skin_dst = winamp / L"Skins" / skin_src.filename();
    if (!fs::equivalent(skin_src, skin_dst, ec)) fs::copy_file(skin_src, skin_dst, fs::copy_options::overwrite_existing, ec);
    if (!set_skin(settings / L"Winamp.ini", skin_src.filename().wstring())) {
        fwprintf(stderr, L"%ls: can't edit Winamp.ini\n", skin_src.filename().c_str());
        return false;
    }
    std::wstring cmd = L"\"" + (winamp / L"winamp.exe").wstring() + L"\"";
    park_cursor();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    pi = {};
    if (clock) SetEnvironmentVariableW(L"SKINTEST_CLOCK", L"1"); // gen_skintest's virtual clock, for this start only
    const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, winamp.c_str(), &si, &pi);
    if (clock) SetEnvironmentVariableW(L"SKINTEST_CLOCK", nullptr);
    if (!started) {
        fwprintf(stderr, L"%ls: can't start Winamp\n", skin_src.filename().c_str());
        return false;
    }
    const std::wstring why = wait_started(pi, skin_src, wait_ms, clock);
    if (!why.empty()) {
        fwprintf(stderr, L"%ls: broken in Winamp: %ls\n", skin_src.filename().c_str(), why.c_str());
        kill(pi);
        // the crash reporter's log, before the next start resets Settings
        for (int i = 0; i < 20 && !fs::exists(winamp / L"Settings" / L"Plugins" / L"_crash.log"); ++i) Sleep(250);
        Sleep(500);
        keep_crash(winamp);
        return false;
    }
    return true;
}

static void quit(PROCESS_INFORMATION& pi) {
    mark("quit");
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 10000);
    kill_reporter();
    mark("quit done");
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

// The window of a container: the main one is Winamp's (classic main window, or the skin window titled with
// Winamp's version), the others are titled with their name.
static HWND find_window(DWORD pid, const std::wstring& id, const std::wstring& name) {
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
    sync_main_title(ctx.first);
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    for (const auto& f : wins) {
        wchar_t cls[64] = {};
        GetClassNameW(f.hwnd, cls, 64);
        const std::wstring title = window_text(f.hwnd);
        if (_wcsicmp(id.c_str(), L"main") == 0) {
            if (wcscmp(cls, L"Winamp v1.x") == 0 || wcscmp(cls, L"WinampPortable") == 0) return f.hwnd;
            const bool winamp_title = winamp_main_title(title); // its title (winamp_main_title)
            // or the container's own name: a layout window sync_main_title didn't reach (Winamp's dialog parent still
            // the layout switched from: Tewnz's shade, "Main Window")
            if (wcscmp(cls, L"BaseWindow_RootWnd") == 0 && (winamp_title || (!name.empty() && title == name))) return f.hwnd;
        } else if (title == name) {
            return f.hwnd;
        }
    }
    return nullptr;
}

static fs::path g_plugin;     // gen_skintest.dll (--plugin): installed in Winamp's Plugins for the run

// gen_skintest (unix/harness/gen_skintest.cpp): every Vis of the skin's windows set to mode, as a script's
// Vis.setMode. How many were set; -1 without the plug-in.
static int set_vis_mode(int mode) {
    HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
    return h ? static_cast<int>(SendMessageW(h, WM_APP + 1, static_cast<WPARAM>(mode), 0)) : -1;
}

// gen_skintest: the container of layout window w shown in layout (its Container.switchToLayout). 1: it was
// already, 2: switched, 0: no such window or layout, -1: no plug-in.
static int ensure_layout(HWND w, const std::wstring& layout) {
    HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
    if (!h) return -1;
    struct { unsigned int window; wchar_t layout[64]; } s{static_cast<unsigned int>(reinterpret_cast<UINT_PTR>(w)), {}};
    wcsncpy_s(s.layout, layout.c_str(), _TRUNCATE);
    COPYDATASTRUCT cd{2, sizeof(s), &s};
    return static_cast<int>(SendMessageW(h, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd)));
}

// A plan step's click. "leftclick" (modern_harness --modes: a button without an image, which Winamp's mouse doesn't
// reach: Official_Midnight_Club_2_skin's vistoggle): gen_skintest clicks the object (st.target) as a script's
// Button.leftClick; without the plug-in or the object, the mouse click as for any other step. "tab" (a TabSheet page,
// target "<sheet>:<page>"): gen_skintest's TabSheet.setCurPage, the click point being where our tab is. "config"
// (target "{item guid}/<attribute>=<value>", a skin setting a script's popup menu changes: Bento's top panel content):
// gen_skintest sets it; no click.
static void click_step(HWND w, const PlanStep& st, const fs::path& skin_src) {
    if (st.kind == L"config") {
        HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
        struct { unsigned int window; wchar_t spec[256]; } s{static_cast<unsigned int>(reinterpret_cast<UINT_PTR>(w)), {}};
        wcsncpy_s(s.spec, st.target.c_str(), _TRUNCATE);
        COPYDATASTRUCT cd{5, sizeof(s), &s};
        const LRESULT r = h ? SendMessageW(h, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd)) : -1;
        if (r != 2) fwprintf(stderr, L"%ls: config %ls not set by gen_skintest (%d)\n", skin_src.filename().c_str(), st.target.c_str(), int(r));
        return;
    }
    if (st.kind == L"leftclick") {
        HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
        struct { unsigned int window; wchar_t id[64]; } s{static_cast<unsigned int>(reinterpret_cast<UINT_PTR>(w)), {}};
        wcsncpy_s(s.id, st.target.c_str(), _TRUNCATE);
        COPYDATASTRUCT cd{3, sizeof(s), &s};
        const LRESULT r = h ? SendMessageW(h, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd)) : -1;
        if (r == 2) return;
        fwprintf(stderr, L"%ls: %ls not clicked by gen_skintest (%d): a mouse click instead\n", skin_src.filename().c_str(), st.target.c_str(), int(r));
    }
    if (st.kind == L"tab") { // a tab state: gen_skintest's TabSheet.setCurPage (Winamp's tabs aren't where ours are)
        HWND h = FindWindowExW(HWND_MESSAGE, nullptr, L"skintest_winamp", nullptr);
        struct { unsigned int window; wchar_t id[64]; } s{static_cast<unsigned int>(reinterpret_cast<UINT_PTR>(w)), {}};
        wcsncpy_s(s.id, st.target.c_str(), _TRUNCATE);
        COPYDATASTRUCT cd{4, sizeof(s), &s};
        const LRESULT r = h ? SendMessageW(h, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd)) : -1;
        if (r == 2) return;
        fwprintf(stderr, L"%ls: tab %ls not set by gen_skintest (%d): a mouse click instead\n", skin_src.filename().c_str(), st.target.c_str(), int(r));
    }
    post_click(w, st);
}

// After a click: its settle wait (and the margin), on the virtual clock where it runs (t: the virtual time the
// clicks have reached, ms; -1: real time).
static void settle_wait(const fs::path& skin_src, int& t, int ms) {
    if (t >= 0 && advance_clock(skin_src, t + ms + kRealTimeMargin)) t += ms + kRealTimeMargin;
    else { t = -1; Sleep(static_cast<DWORD>(ms + kRealTimeMargin)); }
}

// A plan entry's clicks in Winamp (pid), each followed by the window it leads to changing and its settle wait.
// false: a window to click wasn't there.
static bool play_steps(DWORD pid, const PlanEntry& m, const fs::path& skin_src, int& t, bool panel) {
    auto settle = [&](int ms) { settle_wait(skin_src, t, ms); };
    for (const PlanStep& st : m.steps) {
        if (st.kind == L"open" && find_window(pid, st.target, st.target_name)) continue; // open already
        HWND w = find_window(pid, st.id, st.name);
        if (!w) {
            fwprintf(stderr, L"%ls: no window for %ls\n", skin_src.filename().c_str(), st.name.c_str());
            return false;
        }
        const bool last = &st == &m.steps.back();
        // last step: the entry's window, which must change (shown, or another window or size); else the window the
        // next step clicks, which must be there
        const PlanStep* next = last ? nullptr : &st + 1;
        const std::wstring& id = last ? m.id : next->id;
        const std::wstring& name = last ? m.name : next->name;
        const HWND before = find_window(pid, id, name);
        RECT rb{};
        if (before) GetWindowRect(before, &rb);
        click_step(w, st, skin_src);
        if (t >= 0) settle(st.settle_ms); // the time for the click's effects first: it stands still otherwise
        // the window the click leads to changed first (Winamp rebuilds a window to switch its layout), then
        // the step's settle time
        for (int i = 0; i < 60; ++i) { // 3 s at most
            const HWND now = find_window(pid, id, name);
            RECT rn{};
            if (now) GetWindowRect(now, &rn);
            if (now && (!last || panel || now != before || rn.right - rn.left != rb.right - rb.left || rn.bottom - rn.top != rb.bottom - rb.top)) break;
            Sleep(50);
        }
        // then its size steady for 100 ms (Winamp resizes a window in steps, e.g. to shade it)
        for (int i = 0, steady = 0; i < 60 && steady < 2; ++i) {
            const HWND a = find_window(pid, id, name);
            RECT ra{}, rb2{};
            if (a) GetWindowRect(a, &ra);
            Sleep(50);
            const HWND b = find_window(pid, id, name);
            if (b) GetWindowRect(b, &rb2);
            steady = a == b && EqualRect(&ra, &rb2) ? steady + 1 : 0;
        }
        if (t < 0) settle(st.settle_ms);
    }
    return true;
}

static void run_modes(const fs::path& winamp, const fs::path& skin_src, const fs::path& out, int wait_ms) {
    std::error_code ec;
    fs::remove(out / L"dialogs.txt", ec); // an earlier capture's
    const auto it = g_plan.find(skin_src.stem().wstring());
    if (it == g_plan.end()) return;
    std::ofstream log(out / L"modes.txt", std::ios::binary | std::ios::trunc);
    // the entries whose clicks open a dialog of Winamp's (MERV_skin_v2's player.pictures: "Open file(s)"), not
    // captured: it would show over the window. dialogs.txt "id<TAB>layout<TAB>the dialog's title and texts".
    std::ofstream dialogs(out / L"dialogs.txt", std::ios::binary | std::ios::trunc);
    int n = 0;
    // --clock (modern skins): each entry from a start held at its settle time, as the start state's; every click
    // then sent while the time stands still and followed by its settle wait (and the margin) on the virtual clock,
    // so the capture comes at the same virtual time, and time of day, in every run (a skin's clock in its goldens)
    const bool clock = g_clock && !g_plugin.empty() && _wcsicmp(skin_src.extension().c_str(), L".wal") == 0;
    for (const auto& m : it->second) {
        if (!g_script_failed.empty()) return; // the skin's capture ended (run_skin: broken.txt)
        PROCESS_INFORMATION pi;
        g_state = m.id + L":" + m.layout;
        if (!launch(winamp, skin_src, wait_ms, pi, false, clock)) return;
        int t = clock ? g_clock_held : -1; // the virtual time the entry's clicks have reached (ms; -1: real time)
        // "<layout>@<name>": a panel the clicks show in a window that keeps its layout and size (modern_harness --modes)
        const size_t at_sign = m.layout.find(L'@');
        const bool panel = at_sign != std::wstring::npos;
        const std::wstring base_layout = m.layout.substr(0, at_sign);
        auto settle = [&](int ms) { settle_wait(skin_src, t, ms); };
        bool ok = play_steps(pi.dwProcessId, m, skin_src, t, panel);
        // the layout the clicks lead to, where Winamp ignores them (Official_Midnight_Club_2_skin's top panel
        // buttons): switched by gen_skintest as the skin's script would, then waited for as after a click
        if (HWND w = ok && !g_plugin.empty() && !base_layout.empty() ? find_window(pi.dwProcessId, m.id, m.name) : nullptr) {
            RECT rb{};
            GetWindowRect(w, &rb);
            const int sw = ensure_layout(w, base_layout);
            if (sw != 1 && sw != 2) fwprintf(stderr, L"%ls: %ls %ls: gen_skintest couldn't check the layout (%d)\n", skin_src.filename().c_str(), m.id.c_str(), m.layout.c_str(), sw);
            if (sw == 2) {
                fwprintf(stderr, L"%ls: %ls %ls: the clicks didn't switch the layout; gen_skintest switched it\n", skin_src.filename().c_str(), m.id.c_str(), m.layout.c_str());
                for (int i = 0; i < 60; ++i) { // the window rebuilt or resized, 3 s at most
                    const HWND now = find_window(pi.dwProcessId, m.id, m.name);
                    RECT rn{};
                    if (now) GetWindowRect(now, &rn);
                    if (now && (now != w || !EqualRect(&rn, &rb))) break;
                    Sleep(50);
                }
                settle(m.steps.empty() ? 100 : m.steps.back().settle_ms);
            }
        }
        if (ok) tickers_off();
        if (ok) dismiss_prompts(pi.dwProcessId);
        if (ok) {
            std::wstring d = crashed(pi.hProcess); // the clicks crashed Winamp: logged as its dialog
            if (d.empty()) d = error_dialog(pi.dwProcessId);
            if (!d.empty()) {
                if (d.size() > 160) d.resize(160);
                dialogs << utf8(m.id) << '\t' << utf8(m.layout) << '\t' << utf8(d) << "\r\n";
                fwprintf(stderr, L"%ls: %ls %ls: Winamp opened a dialog (%ls): not captured\n", skin_src.filename().c_str(), m.id.c_str(),
                         m.layout.c_str(), d.c_str());
                ok = false;
            }
        }
        if (HWND now = ok ? find_window(pi.dwProcessId, m.id, m.name) : nullptr) {
            bring_to_front(now);
            RECT r;
            GetWindowRect(now, &r);
            const std::wstring title = window_text(now);
            wchar_t name[200];
            swprintf(name, 200, L"M%d_%ls_%ls_%ldx%ld.png", n, sanitize(title).c_str(), sanitize(m.layout).c_str(), r.right - r.left, r.bottom - r.top);
            bool opaque = false;
            const std::string at = clock_time_of_day(); // gen_skintest's clock (from midnight) where it runs
            if (capture_transparent(now, r, (out / name).wstring(), opaque))
                log << utf8(m.id) << '\t' << utf8(m.layout) << '\t' << utf8(name) << "\tt=" << at << "\r\n";
            ++n;
            park_cursor(); // after a "hover" step's
        } else if (ok) {
            fwprintf(stderr, L"%ls: %ls didn't open\n", skin_src.filename().c_str(), m.name.c_str());
            list_windows(pi.dwProcessId);
        }
        quit(pi);
    }
    printf("%s: %d modes\n", utf8(skin_src.filename().wstring()).c_str(), n);
}

// --- the "tracks" state (--tracks <folder>): as foo_skintest gives foobar2000 -----------------------------

static std::wstring g_tracks; // folder of test tracks

// Winamp's main window (hidden or not; a portable build's class is WinampPortable).
static HWND winamp_main(DWORD pid) {
    std::pair<DWORD, HWND> m{pid, nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* mm = reinterpret_cast<std::pair<DWORD, HWND>*>(lp);
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        wchar_t c[64] = {};
        GetClassNameW(h, c, 64);
        if (p == mm->first && (wcscmp(c, L"Winamp v1.x") == 0 || wcscmp(c, L"WinampPortable") == 0)) { mm->second = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&m));
    return m.second;
}

// The classic playlist editor's row height: IPC_PE_GETIDXFROMPOINT (WM_USER, wParam 109, lParam a POINT in
// Winamp's memory) asked down the window until the row index changes.
static int pe_row_height(HWND pe, DWORD pid) {
    HANDLE proc = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, pid);
    if (!proc) return 0;
    void* mem = VirtualAllocEx(proc, nullptr, sizeof(POINT), MEM_COMMIT, PAGE_READWRITE);
    int h = 0;
    if (mem) {
        for (int dy = 1; dy < 60 && !h; ++dy) {
            const POINT p{20, 20 + dy};
            WriteProcessMemory(proc, mem, &p, sizeof p, nullptr);
            if (SendMessageW(pe, WM_USER, 109, reinterpret_cast<LPARAM>(mem)) >= 1) h = dy;
        }
        VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    }
    CloseHandle(proc);
    return h;
}

static void run_tracks(const fs::path& winamp, const fs::path& skin_src, const fs::path& out, int wait_ms) {
    if (g_tracks.empty()) return;
    std::vector<std::wstring> files;
    for (const auto& f : fs::directory_iterator(g_tracks))
        if (_wcsicmp(f.path().extension().c_str(), L".mp3") == 0) files.push_back(f.path().wstring());
    std::sort(files.begin(), files.end());
    if (files.size() < 4) { fwprintf(stderr, L"fewer than 4 .mp3 files in %ls\n", g_tracks.c_str()); return; }
    files.resize(4);
    // the visualizer off: by the plan's clicks where it has them (started on, as the start state: a skin's own
    // mode, mode="1" or a script's, gives way only to a change at run time), else started off, and for modern
    // skins each Vis then set off (gen_skintest): one whose own mode overrode the setting at the start and that
    // no click reaches (ghost="1": Vodafone_Zoozoo's)
    const auto vo = g_vis_off.find(skin_src.stem().wstring());
    const bool classic = _wcsicmp(skin_src.extension().c_str(), L".wal") != 0;
    // --clock (modern skins): the start held at its settle time as the start state's; the state set up while it's
    // held there, then on to a fixed time after it (the tracks settle wait) and held for the captures
    const bool clock = g_clock && !g_plugin.empty() && !classic;
    PROCESS_INFORMATION pi;
    g_state = L"tracks";
    if (!launch(winamp, skin_src, wait_ms, pi, vo == g_vis_off.end(), clock)) return;
    const int t_start = clock ? g_clock_held : -1;
    HWND main = winamp_main(pi.dwProcessId);
    if (!main) { quit(pi); return; }
    // a skin that hangs Winamp in this state (Type-A: no reply once tracks are loaded) would block the sent messages
    // below for good, and the whole run with them: Winamp ended after 3 minutes, so they return and the next skin runs
    std::atomic<bool> tracks_done{false};
    HANDLE wd_proc = nullptr;
    DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &wd_proc, 0, FALSE, DUPLICATE_SAME_ACCESS);
    std::thread watchdog([&tracks_done, wd_proc, name = skin_src.filename().wstring()] {
        for (int i = 0; i < 1800 && !tracks_done; ++i) Sleep(100);
        if (!tracks_done && wd_proc) {
            fwprintf(stderr, L"%ls: tracks: Winamp not responding, ended after 180 s (no tracks captures)\n", name.c_str());
            TerminateProcess(wd_proc, 0);
        }
        if (wd_proc) CloseHandle(wd_proc);
    });
    if (vo != g_vis_off.end()) Sleep(static_cast<DWORD>(vis_off_extra_ms(start_wait(skin_src, wait_ms))));
    if (vo == g_vis_off.end() && !classic && !g_plugin.empty()) {
        Sleep(static_cast<DWORD>(vis_off_extra_ms(start_wait(skin_src, wait_ms))));
        const int n = set_vis_mode(0);
        if (n < 0) fwprintf(stderr, L"%ls: gen_skintest isn't running (visualizer not turned off)\n", skin_src.filename().c_str());
        else printf("  tracks: %d visualizer(s) turned off\n", n);
        Sleep(200 + kRealTimeMargin);
    }
    if (vo != g_vis_off.end())
        for (const PlanStep& st : vo->second) {
            HWND w = find_window(pi.dwProcessId, st.id, st.name);
            if (!w) { fwprintf(stderr, L"%ls: no window for %ls (visualizer off)\n", skin_src.filename().c_str(), st.name.c_str()); break; }
            click_step(w, st, skin_src);
            Sleep(static_cast<DWORD>(st.settle_ms + kRealTimeMargin));
        }
    // four tracks, the third playing, paused (straight away: barely a sound) at 0:05
    SendMessageW(main, WM_USER, 0, 101); // IPC_DELETE
    for (const auto& f : files) {
        const std::string a = utf8(f);
        COPYDATASTRUCT cds{100, DWORD(a.size() + 1), const_cast<char*>(a.c_str())}; // IPC_PLAYFILE
        SendMessageW(main, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds));
    }
    for (int i = 0; i < 250 && SendMessageW(main, WM_USER, 0, 124) < 4; ++i) Sleep(20); // IPC_GETLISTLENGTH: added
    for (int i = 0; i < 50 && SendMessageW(main, WM_USER, 0, 125) != 2; ++i) { // IPC_GETLISTPOS
        SendMessageW(main, WM_USER, 2, 121);                                   // IPC_SETPLAYLISTPOS
        Sleep(20);
    }
    SendMessageW(main, WM_COMMAND, 40045, 0); // Play (IPC_STARTPLAY starts from the top of a new list)
    for (int i = 0; i < 250 && SendMessageW(main, WM_USER, 0, 104) != 1; ++i) Sleep(20); // IPC_ISPLAYING
    // the decoder's stream info in (IPC_GETINFO bitrate), and two of Winamp's 100 ms display ticks after it: its
    // first update draws the play icon and the unpaused title (main_timer.cpp g_need_infoupd), over a pause sent
    // before it (classic skins captured "playing" while paused)
    for (int i = 0; i < 150 && SendMessageW(main, WM_USER, 1, 126) == 0; ++i) Sleep(20);
    Sleep(250);
    SendMessageW(main, WM_COMMAND, 40046, 0); // pause
    const ULONGLONG t_pause = GetTickCount64();
    const auto tp = g_tracks_pos.find(skin_src.stem().wstring());
    const int pos_ms = tp != g_tracks_pos.end() ? tp->second : 5000;
    SendMessageW(main, WM_USER, pos_ms, 106);   // IPC_JUMPTOTIME
    for (int i = 0; i < 100 && std::abs(int(SendMessageW(main, WM_USER, 0, 105)) - pos_ms) > 300; ++i) Sleep(20); // IPC_GETOUTPUTTIME: there
    if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) { // crashed (gen_crasher may not catch it: keep_crash)
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        fwprintf(stderr, L"  tracks: Winamp ended (%08lx)\n", code);
    }
    printf("  tracks: playing entry %d, state %d (3: paused), at %d ms\n", int(SendMessageW(main, WM_USER, 0, 125)), int(SendMessageW(main, WM_USER, 0, 104)),
           int(SendMessageW(main, WM_USER, 0, 105)));
    // Winamp's playlist editor: the first track selected (click), the second focused but not (ctrl+click twice).
    // Its window from IPC_GETWND (IPC_GETWND_PE): with a modern skin it's a child of the skin's frame, not a
    // top-level window. It keeps its classic geometry there (the list from y 20: IPC_PE_GETIDXFROMPOINT).
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pi.dwProcessId, &wins};
    struct Pe { HWND hwnd; };
    std::vector<Pe> pes;
    if (HWND pe = reinterpret_cast<HWND>(SendMessageW(main, WM_USER, 1, 260)); pe && IsWindow(pe)) pes.push_back({pe});
    else fwprintf(stderr, L"  tracks: no playlist editor window\n");
    for (const auto& f : pes) {
        // scrolled to the top first: playing the third track scrolls a list too short for it (TAL_96's two rows),
        // and the clicks and the row height go by position (Pledit.cpp WM_MOUSEWHEEL: up a line per WHEEL_DELTA)
        SendMessageW(f.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA * 20), 0);
        Sleep(20);
        const int h = pe_row_height(f.hwnd, pi.dwProcessId);
        if (h <= 0) { fwprintf(stderr, L"  tracks: no playlist row height\n"); break; }
        auto click = [&](int row, WPARAM keys) {
            const LPARAM at = MAKELPARAM(40, 22 + row * h + h / 2);
            SendMessageW(f.hwnd, WM_MOUSEMOVE, keys, at); // sent: handled when it returns
            SendMessageW(f.hwnd, WM_LBUTTONDOWN, MK_LBUTTON | keys, at);
            SendMessageW(f.hwnd, WM_LBUTTONUP, keys, at);
            Sleep(20);
        };
        click(0, 0);
        click(1, MK_CONTROL);
        click(1, MK_CONTROL);
    }
    if (HWND m2 = find_window(pi.dwProcessId, L"main", L"")) bring_to_front(m2);
    dismiss_prompts(pi.dwProcessId);
    // modern skins: the skin's settle time for this state, plus one poll of Wasabi's SeekBar (sseeker.cpp: it shows
    // the thumb and moves it on a 500 ms timer, not on the change itself; foobar2000's is immediate). Classic skins:
    // the paused time display caught as it switches to shown (it blinks), watched straight away: its second
    // appearance after the pause (a settle wait first would let it pass)
    const auto st = g_settle_tracks.find(skin_src.stem().wstring());
    const int settle_tracks = st != g_settle_tracks.end() ? st->second : wait_ms;
    int t_tracks = -1;
    std::string tod_tracks;
    if (t_start >= 0) {
        // as long as the tracks settle wait and the margin after the start's (more than the SeekBar's 500 ms poll)
        if (advance_clock(skin_src, t_start + settle_tracks + kRealTimeMargin)) {
            t_tracks = t_start + settle_tracks + kRealTimeMargin;
            tod_tracks = clock_time_of_day();
        }
    } else if (!classic) {
        Sleep(static_cast<DWORD>(settle_tracks + 500));
    }
    if (HWND m3 = classic ? find_window(pi.dwProcessId, L"main", L"") : nullptr) {
        const ULONGLONG t_watch = GetTickCount64() - t_pause;
        std::string trace;
        if (!wait_time_shown(m3, 4000, &trace)) fwprintf(stderr, L"  tracks: the time display didn't blink\n");
        printf("  tracks: time display shown %llu ms after the pause (watched from %llu:%s)\n", GetTickCount64() - t_pause, t_watch, trace.c_str());
    }
    tickers_off();
    wins.clear();
    sync_main_title(ctx.first);
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    // a script failure during the settle wait (Official_The_Used_Skin's theused.maki once the tracks play): not
    // captured as one of the windows; the skin's capture ends there (run_skin: broken.txt)
    script_failure(wins);
    if (!g_script_failed.empty()) {
        tracks_done = true;
        watchdog.join();
        quit(pi);
        return;
    }
    // classic skins: the main window first, while its time display is shown (a second only; activating each other
    // window first can take longer), as fb2k_capture does
    // and each other one as the time display has just switched to shown again (the playlist editor's blinks too)
    HWND m4 = classic ? find_window(pi.dwProcessId, L"main", L"") : nullptr;
    if (m4) std::stable_partition(wins.begin(), wins.end(), [m4](const Found& f) { return f.hwnd == m4; });
    std::ofstream log(out / L"tracks.txt", std::ios::binary | std::ios::trunc);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    char wa_line[96];
    snprintf(wa_line, sizeof wa_line, "#workarea\t%ld,%ld,%ld,%ld\r\n", wa.left, wa.top, wa.right, wa.bottom);
    log << wa_line;
    // these windows: at that virtual time, reached at that time of day; the state set up at from= (the start's)
    if (t_tracks >= 0) log << "#virtual_time\t" << t_tracks << "\tt=" << tod_tracks << "\tfrom=" << t_start << "\r\n";
    int n = 0;
    std::vector<std::pair<std::wstring, std::vector<BYTE>>> seen; // unseen_window
    for (const auto& f : wins) {
        wchar_t cls[256] = {};
        GetClassNameW(f.hwnd, cls, 256);
        const std::wstring title = window_text(f.hwnd);
        const int w = f.rect.right - f.rect.left, h = f.rect.bottom - f.rect.top;
        wchar_t name[160];
        swprintf(name, 160, L"T%02d_%ls_%dx%d.png", n, sanitize(title.empty() ? cls : title).c_str(), w, h);
        bool opaque = false;
        std::wstring children; // the child windows' texts (child_text_proc): a blank title's window is told by them
        EnumChildWindows(f.hwnd, child_text_proc, reinterpret_cast<LPARAM>(&children));
        const bool skip = untested_window(title, children);
        const bool fresh = !skip && GetForegroundWindow() != f.hwnd; // activated just now: its alpha may still fade
        if (!skip) bring_to_front(f.hwnd); // each window captured active (its title bar), as in fb2k_capture
        if (!skip && m4 && f.hwnd != m4) wait_time_shown(m4, 4000, nullptr, false);
        const std::string at = clock_time_of_day(); // gen_skintest's clock (from midnight) where it runs
        std::vector<BYTE> px;
        const bool ok = !skip && (classic ? capture_transparent(f.hwnd, f.rect, (out / name).wstring(), opaque, &px) // the paused time display is shown for a second only
                                     : fresh ? capture_settled(f.hwnd, f.rect, (out / name).wstring(), opaque, &px)
                                             : capture_transparent(f.hwnd, f.rect, (out / name).wstring(), opaque, &px));
        const char* unseen = ok ? unseen_window(title, px, seen) : nullptr;
        std::error_code ec;
        if (unseen) fs::remove(out / name, ec);
        const std::string state = skip ? "skipped" : unseen ? std::string("skipped (") + unseen + ")" : ok ? "saved" : "failed";
        char line[1024];
        snprintf(line, sizeof line, "%02d\t%s\t%s\t%ld,%ld %dx%d\tex=%08lx\t%s%s\tt=%s\r\n", n, utf8(cls).c_str(), utf8(title).c_str(), f.rect.left,
                 f.rect.top, w, h, static_cast<unsigned long>(GetWindowLongW(f.hwnd, GWL_EXSTYLE)), state.c_str(),
                 opaque ? " (opaque)" : "", at.c_str());
        log << line;
        ++n;
    }
    printf("%s: tracks state, %d windows\n", utf8(skin_src.filename().wstring()).c_str(), n);
    // "#vu": the VU levels the skin's scripts read (gen_skintest), left, right (sa: from the SA data, as gen_ff falls
    // back to it). Read after the captures: without data, each SA read moves Winamp's idle spectrum (sa_get's sa_pos),
    // which the windows would show
    if (t_tracks >= 0) {
        const long long vu = clock_command(5);
        if (vu >= 0) log << "#vu\t" << (vu & 0xff) << '\t' << (vu >> 8 & 0xff) << "\tsa=" << (vu >> 16 & 1) << "\r\n";
    }
    // classic skins: the playlist editor windowshaded in this state too (its title and time), as modes.txt's
    // "tracks:pledit<TAB>shade"
    if (classic && !pes.empty() && shade_window(pes[0].hwnd)) {
        RECT r;
        GetWindowRect(pes[0].hwnd, &r);
        wchar_t name[200];
        swprintf(name, 200, L"TM0_%ls_shade_%ldx%ld.png", sanitize(window_text(pes[0].hwnd)).c_str(), r.right - r.left, r.bottom - r.top);
        bool opaque = false;
        bring_to_front(pes[0].hwnd);
        const std::string at = clock_time_of_day(); // gen_skintest's clock (from midnight) where it runs
        if (capture_transparent(pes[0].hwnd, r, (out / name).wstring(), opaque)) {
            std::ofstream ml(out / L"modes.txt", std::ios::binary | std::ios::app);
            ml << "tracks:pledit\tshade\t" << utf8(name) << "\tt=" << at << "\r\n";
        }
    } else if (classic) {
        fwprintf(stderr, L"  tracks: the playlist editor didn't windowshade\n");
    }
    // modern skins: the plan's windowshade entries in this state too, as modes.txt's "tracks:<id><TAB>shade"
    // (TM<n>_*.png): clicked in this Winamp one after another, each only where no earlier one changed a window it
    // clicks (fb2k_capture the same)
    if (const auto it = classic ? g_plan.end() : g_plan.find(skin_src.stem().wstring()); it != g_plan.end()) {
        std::set<std::wstring> dirty;
        int k = 0, t = t_tracks;
        for (const PlanEntry& m : it->second) {
            if (m.layout != L"shade") continue;
            bool clash = dirty.count(m.id) > 0;
            for (const PlanStep& st : m.steps) clash |= dirty.count(st.id) || (!st.target.empty() && dirty.count(st.target));
            if (clash) {
                fwprintf(stderr, L"  tracks: %ls shade not captured (an earlier shade changed its windows)\n", m.id.c_str());
                continue;
            }
            // its steps, then the clicks that turn its Vis off ("#vis_off_mode")
            const bool ok = play_steps(pi.dwProcessId, with_vis_off_mode(m, skin_src.stem().wstring(), g_vis_off_mode), skin_src, t, false);
            dirty.insert(m.id);
            for (const PlanStep& st : m.steps) {
                dirty.insert(st.id);
                if (!st.target.empty()) dirty.insert(st.target);
            }
            HWND now = ok ? find_window(pi.dwProcessId, m.id, m.name) : nullptr;
            if (!now) {
                fwprintf(stderr, L"  tracks: %ls shade didn't open\n", m.id.c_str());
                list_windows(pi.dwProcessId);
                continue;
            }
            // the shade layout's Vis made only now: off as the start's were (gen_skintest; skins with "#vis_off" clicks:
            // by "#vis_off_mode" ones, above; one without steps: no click reaches it, so directly too). The wait on the
            // virtual clock: held, the Vis's repaint timer wouldn't run and its last frame would stay (Vista's shade)
            if ((vo == g_vis_off.end() || vis_forced_off(skin_src.stem().wstring(), m.id, m.layout, g_vis_off_mode)) && !g_plugin.empty() &&
                set_vis_mode(0) > 0)
                settle_wait(skin_src, t, 200);
            tickers_off();
            dismiss_prompts(pi.dwProcessId);
            bring_to_front(now);
            RECT r;
            GetWindowRect(now, &r);
            wchar_t name[200];
            swprintf(name, 200, L"TM%d_%ls_shade_%ldx%ld.png", k, sanitize(window_text(now)).c_str(), r.right - r.left, r.bottom - r.top);
            bool opaque = false;
            const std::string at = clock_time_of_day(); // gen_skintest's clock (from midnight) where it runs
            if (capture_transparent(now, r, (out / name).wstring(), opaque)) {
                std::ofstream ml(out / L"modes.txt", std::ios::binary | std::ios::app);
                ml << "tracks:" << utf8(m.id) << "\tshade\t" << utf8(name) << "\tt=" << at << "\r\n";
            }
            ++k;
            park_cursor();
        }
        if (k) printf("  tracks: %d shade window(s)\n", k);
    }
    tracks_done = true;
    watchdog.join();
    quit(pi);
}

// Descendants of a window, depth first.
static void descendants(HWND parent, std::vector<HWND>& out) {
    for (HWND c = GetWindow(parent, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        out.push_back(c);
        descendants(c, out);
    }
}

static std::wstring class_of(HWND h) {
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    return cls;
}

// The skin's About page (gen_ff's "Current skin" tab, which hosts skin.about.group when the skin declares
// it, else shows the skin info as text): Preferences opened, each tree item selected until gen_ff's page
// (its 5-tab control) shows, its last tab picked, and the Wasabi window in it saved as about_WxH.png.
static void capture_about(DWORD pid, const fs::path& out) {
    // Winamp's main window (hidden while a modern skin runs)
    std::pair<DWORD, HWND> m{pid, nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* mm = reinterpret_cast<std::pair<DWORD, HWND>*>(lp);
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        const std::wstring c = class_of(h); // a portable build's is WinampPortable
        if (p == mm->first && (c == L"Winamp v1.x" || c == L"WinampPortable")) { mm->second = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&m));
    HWND main = m.second;
    if (!main) { fwprintf(stderr, L"  about: no Winamp main window\n"); return; }
    PostMessageW(main, WM_COMMAND, 40012, 0); // WINAMP_OPTIONS_PREFS
    HWND prefs = nullptr, tree = nullptr;
    for (int i = 0; i < 50 && !tree; ++i) {
        Sleep(100);
        std::vector<Found> wins;
        std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
        sync_main_title(ctx.first);
        EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
        for (const auto& f : wins) {
            if (class_of(f.hwnd) != L"#32770") continue; // the Preferences dialog, not the library's tree
            std::vector<HWND> kids;
            descendants(f.hwnd, kids);
            for (HWND k : kids)
                if (class_of(k) == L"SysTreeView32") { prefs = f.hwnd; tree = k; break; }
            if (tree) break;
        }
    }
    if (!tree) { fwprintf(stderr, L"  no Preferences window\n"); return; }
    // every item, depth first (handles only: nothing to read from Winamp's memory)
    std::vector<HTREEITEM> items;
    std::vector<HTREEITEM> stack{reinterpret_cast<HTREEITEM>(SendMessageW(tree, TVM_GETNEXTITEM, TVGN_ROOT, 0))};
    while (!stack.empty() && items.size() < 300) {
        HTREEITEM it = stack.back();
        stack.pop_back();
        for (; it; it = reinterpret_cast<HTREEITEM>(SendMessageW(tree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(it)))) {
            items.push_back(it);
            SendMessageW(tree, TVM_EXPAND, TVE_EXPAND, reinterpret_cast<LPARAM>(it));
            if (auto child = reinterpret_cast<HTREEITEM>(SendMessageW(tree, TVM_GETNEXTITEM, TVGN_CHILD, reinterpret_cast<LPARAM>(it))))
                stack.push_back(child);
        }
    }
    bool page = false, shown = false;
    for (HTREEITEM it : items) {
        SendMessageW(tree, TVM_SELECTITEM, TVGN_CARET, reinterpret_cast<LPARAM>(it));
        Sleep(150);
        std::vector<HWND> kids;
        descendants(prefs, kids);
        HWND tab = nullptr;
        for (HWND k : kids)
            if (IsWindowVisible(k) && class_of(k) == L"SysTabControl32" && SendMessageW(k, TCM_GETITEMCOUNT, 0, 0) == 5) tab = k;
        if (!tab) continue;
        page = true;
        SendMessageW(tab, TCM_SETCURFOCUS, 4, 0); // "Current skin" (selects and notifies)
        Sleep(1000);
        kids.clear();
        descendants(prefs, kids);
        for (HWND k : kids)
            if (IsWindowVisible(k) && class_of(k) == L"BaseWindow_RootWnd") {
                RECT r;
                GetWindowRect(k, &r);
                wchar_t name[64];
                swprintf(name, 64, L"about_%ldx%ld.png", r.right - r.left, r.bottom - r.top);
                bool from_screen = false;
                if (capture(k, r, (out / name).wstring(), from_screen)) printf("  about page %ldx%ld\n", r.right - r.left, r.bottom - r.top);
                shown = true;
                break;
            }
        break;
    }
    if (!page) fwprintf(stderr, L"  about: Modern Skins page not found among %zu Preferences pages\n", items.size());
    else if (!shown) printf("  about: the skin has no about group\n");
    PostMessageW(prefs, WM_CLOSE, 0, 0);
}

// A script failure ended the skin's capture: broken.txt (skintest reports the skin; its earlier capture is kept).
static bool end_on_script_failure(const fs::path& skin_src, const fs::path& out) {
    if (g_script_failed.empty()) return false;
    printf("%s: broken in Winamp: %s\n", utf8(skin_src.filename().wstring()).c_str(), utf8(g_script_failed).c_str());
    std::ofstream(out / L"broken.txt", std::ios::binary | std::ios::trunc) << utf8(g_script_failed) << "\r\n";
    return true;
}

static bool run_skin(const fs::path& winamp, const fs::path& skin_src, const fs::path& out_root, int wait_ms) {
    if (!wait_for_no_winamp()) return false;
    const fs::path settings = winamp / L"Settings", clean = winamp / L"Settings.clean";
    std::error_code ec;
    fs::remove_all(settings, ec);
    fs::copy(clean, settings, fs::copy_options::recursive, ec);
    if (ec) { fwprintf(stderr, L"%ls: can't restore Settings\n", skin_src.filename().c_str()); return true; }
    prepare_settings(settings, skin_src);

    const fs::path skin_dst = winamp / L"Skins" / skin_src.filename();
    if (!fs::equivalent(skin_src, skin_dst, ec)) fs::copy_file(skin_src, skin_dst, fs::copy_options::overwrite_existing, ec);
    if (!set_skin(settings / L"Winamp.ini", skin_src.filename().wstring())) {
        fwprintf(stderr, L"%ls: can't edit Winamp.ini\n", skin_src.filename().c_str());
        return true;
    }

    const fs::path out = out_root / skin_src.stem();
    fs::create_directories(out, ec);
    fs::remove(out / L"crash.log", ec);
    fs::remove(out / L"crash.dmp", ec);
    fs::remove(out / L"script_failures.txt", ec); // an earlier capture's
    fs::remove(out / L"offscreen.txt", ec);
    fs::remove(out / L"script_failure.png", ec);
    g_crash_out = out;
    g_skin_out = out;
    g_state = L"start";
    g_script_failed.clear();

    std::wstring cmd = L"\"" + (winamp / L"winamp.exe").wstring() + L"\"";
    park_cursor();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const bool clock = g_clock && !g_plugin.empty() && _wcsicmp(skin_src.extension().c_str(), L".wal") == 0; // Wasabi's: modern skins
    if (clock) SetEnvironmentVariableW(L"SKINTEST_CLOCK", L"1"); // gen_skintest's virtual clock, for this start only
    const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, winamp.c_str(), &si, &pi);
    if (clock) SetEnvironmentVariableW(L"SKINTEST_CLOCK", nullptr);
    if (!started) {
        fwprintf(stderr, L"%ls: can't start Winamp\n", skin_src.filename().c_str());
        return true;
    }
    // a skin Winamp can't show: broken.txt says why (skintest reports it), its earlier capture is kept; no modes
    // or tracks (each would start it again)
    if (const std::wstring why = wait_started(pi, skin_src, wait_ms, clock); !why.empty()) {
        printf("%s: broken in Winamp: %s\n", utf8(skin_src.filename().wstring()).c_str(), utf8(why).c_str());
        std::ofstream(out / L"broken.txt", std::ios::binary | std::ios::trunc) << utf8(why) << "\r\n";
        kill(pi);
        keep_crash(winamp);
        return true;
    }
    fs::remove(out / L"broken.txt", ec);
    dismiss_prompts(pi.dwProcessId);
    if (end_on_script_failure(skin_src, out)) {
        kill(pi);
        return true;
    }
    if (HWND main = find_window(pi.dwProcessId, L"main", L"")) bring_to_front(main); // drawn active, as in fb2k_capture

    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pi.dwProcessId, &wins};
    sync_main_title(ctx.first);
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));

    if (wins.empty()) { // another Winamp took the start-up (single instance): keep the earlier capture
        fwprintf(stderr, L"%ls: no windows (is another Winamp running?); earlier capture kept\n", skin_src.filename().c_str());
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }
    // a new capture replaces the old one: its PNGs (numbered by window order, which may differ) and modes.txt
    for (const auto& f : fs::directory_iterator(out, ec))
        if (f.path().extension() == L".png" || f.path().filename() == L"modes.txt" || f.path().filename() == L"tracks.txt") fs::remove(f.path(), ec);
    std::ofstream log(out / L"windows.txt", std::ios::binary | std::ios::trunc);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    char wa_line[96];
    snprintf(wa_line, sizeof wa_line, "#workarea\t%ld,%ld,%ld,%ld\r\n", wa.left, wa.top, wa.right, wa.bottom);
    log << wa_line;
    // these windows: at that virtual time, reached at that time of day (foobar2000's test clock is set to it)
    if (g_clock_held >= 0) log << "#virtual_time\t" << g_clock_held << "\tt=" << g_clock_tod << "\r\n";
    // how often gen_ff's rand was called by then (Maki's random, Wasabi's window placement, after gen_skintest loaded):
    // a skin that calls it may pick something at random
    if (const long long rc = clock_command(6); rc > 0) log << "#rand\t" << rc << "\r\n";
    // timers a script set with a negative delay, started at 0 ms by gen_skintest (Winamp's timer.w5s crashes on them)
    if (const long long g = clock_command(7); g > 0 && (g >> 4) > 0) log << "#negative_timers\t" << (g >> 4) << "\r\n";
    int n = 0;
    std::vector<std::pair<std::wstring, std::vector<BYTE>>> seen; // unseen_window
    for (const auto& f : wins) {
        wchar_t cls[256] = {};
        GetClassNameW(f.hwnd, cls, 256);
        const std::wstring title = window_text(f.hwnd);
        const int w = f.rect.right - f.rect.left, h = f.rect.bottom - f.rect.top;
        wchar_t name[160];
        swprintf(name, 160, L"%02d_%ls_%dx%d.png", n, sanitize(title.empty() ? cls : title).c_str(), w, h);
        bool opaque = false;
        std::wstring children; // the child windows' texts (child_text_proc): a blank title's window is told by them
        EnumChildWindows(f.hwnd, child_text_proc, reinterpret_cast<LPARAM>(&children));
        const bool skip = untested_window(title, children);
        const bool fresh = !skip && GetForegroundWindow() != f.hwnd; // activated just now: its alpha may still fade
        if (!skip) bring_to_front(f.hwnd); // each window captured active (its title bar), as in fb2k_capture
        const std::string at = clock_time_of_day(); // gen_skintest's clock (from midnight) where it runs
        std::vector<BYTE> px;
        const bool ok = !skip && (fresh ? capture_settled(f.hwnd, f.rect, (out / name).wstring(), opaque, &px)
                                         : capture_transparent(f.hwnd, f.rect, (out / name).wstring(), opaque, &px));
        const char* unseen = ok ? unseen_window(title, px, seen) : nullptr;
        std::error_code ec;
        if (unseen) fs::remove(out / name, ec);
        const std::string state = skip ? "skipped" : unseen ? std::string("skipped (") + unseen + ")" : ok ? "saved" : "failed";
        char line[1024];
        snprintf(line, sizeof line, "%02d\t%s\t%s\t%ld,%ld %dx%d\tex=%08lx\t%s%s\tt=%s\t%s\r\n", n, utf8(cls).c_str(), utf8(title).c_str(),
                 f.rect.left, f.rect.top, w, h, static_cast<unsigned long>(GetWindowLongW(f.hwnd, GWL_EXSTYLE)),
                 state.c_str(), opaque ? " (opaque)" : "", at.c_str(), utf8(children).c_str());
        log << line;
        ++n;
    }
    printf("%s: %d windows\n", utf8(skin_src.filename().wstring()).c_str(), n);
    mark("captured");
    // the start's windows taken: on real time from here (the about page fades in, as in foobar2000)
    if (g_clock_held >= 0) clock_command(2);
    // the start's windows taken: Wasabi's time runs on from here (a frozen one hangs Nitrous_Audio_CTI's about page
    // in Preferences, and nothing else of this start is captured)
    if (g_clock_held >= 0) clock_command(2);
    if (g_about.count(skin_src.stem().wstring())) capture_about(pi.dwProcessId, out); // only where the skin has one

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 10000);
    kill_reporter();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    mark("closed");
    if (end_on_script_failure(skin_src, out)) return true;
    run_modes(winamp, skin_src, out, wait_ms);
    mark("modes done");
    if (end_on_script_failure(skin_src, out)) return true;
    run_tracks(winamp, skin_src, out, wait_ms);
    if (end_on_script_failure(skin_src, out)) return true;
    keep_crash(winamp); // a crash in the tracks state: its log, before the next start resets Settings
    mark("tracks done");
    keep_crash(winamp);
    return true;
}

// Settings (to) replaced with a copy of from, then compared file by file; retried for up to 10 s.
static bool same_tree(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    size_t n = 0;
    for (auto it = fs::recursive_directory_iterator(a, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const fs::path rel = fs::relative(it->path(), a, ec), other = b / rel;
        std::ifstream x(it->path(), std::ios::binary), y(other, std::ios::binary);
        if (!y) return false;
        if (!std::equal(std::istreambuf_iterator<char>(x), {}, std::istreambuf_iterator<char>(y), {})) return false;
        ++n;
    }
    for (auto it = fs::recursive_directory_iterator(b, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file()) --n;
    return !ec && n == 0;
}

static bool restore_settings(const fs::path& from, const fs::path& to) {
    for (int attempt = 0; attempt < 40; ++attempt) {
        if (attempt) Sleep(250);
        std::error_code ec;
        fs::remove_all(to, ec);
        if (fs::exists(to)) continue;
        fs::copy(from, to, fs::copy_options::recursive, ec);
        if (!ec && same_tree(from, to)) return true;
    }
    return false;
}

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0); // a job killed in the sandbox still leaves what it printed
    if (argc < 3) {
        fwprintf(stderr, L"usage: winamp_capture <winamp_dir> <out_dir> [--wait secs] [--list file] [--modes plan.txt] [--tracks folder] [--plugin gen_skintest.dll] [--close-running] [skin.wal ...]\n");
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const fs::path winamp = argv[1], out = argv[2];
    int wait_ms = 1000; // without a plan's measure
    std::vector<fs::path> skins;
    for (int i = 3; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--wait" && i + 1 < argc) {
            wait_ms = static_cast<int>(_wtof(argv[++i]) * 1000);
        } else if (a == L"--modes" && i + 1 < argc) {
            g_plan = read_plan(argv[++i]);
            g_settle = read_settle(argv[i]);
            g_settle_tracks = read_settle(argv[i], "#settle_tracks");
            g_tracks_pos = read_settle(argv[i], "#tracks_pos");
            g_color_theme = read_plan_texts(argv[i], "#colortheme");
            g_configs = read_plan_configs(argv[i]);
            g_vis_off = read_vis_off(argv[i]);
            g_vis_off_mode = read_vis_off_mode(argv[i]);
            std::ifstream pl{fs::path(argv[i])};
            for (std::string ln; std::getline(pl, ln);) {
                if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                if (ln.rfind("#about\t", 0) == 0) g_about.insert(widen(ln.substr(7)));
                if (ln.rfind("#container\t", 0) != 0) continue;
                const std::vector<std::wstring> f = split_w(widen(ln), L'\t');
                if (f.size() >= 4 && !f[3].empty()) g_windows[f[1]].push_back(utf8(f[3])); // unnamed: not keyable
            }
        } else if (a == L"--tracks" && i + 1 < argc) {
            g_tracks = fs::absolute(argv[++i]).wstring();
        } else if (a == L"--plugin" && i + 1 < argc) {
            g_plugin = fs::absolute(argv[++i]);
        } else if (a == L"--clock") {
            g_clock = true;
        } else if (a == L"--close-running") {
            g_close_running = true;
        } else if (a == L"--list" && i + 1 < argc) {
            for (const std::wstring& s : read_list(argv[++i])) skins.emplace_back(s);
        } else {
            skins.emplace_back(a);
        }
    }
    if (!fs::exists(winamp / L"paths.ini")) {
        fwprintf(stderr, L"%ls has no paths.ini; refusing to touch a non-portable Winamp\n", winamp.c_str());
        return 2;
    }
    std::error_code ec;
    // The Settings as they are now (after a running Winamp has saved them), put back at the end.
    if (!wait_for_no_winamp()) return 1;
    const fs::path kept = winamp / L"Settings.before-capture";
    if (fs::exists(kept)) { // an interrupted capture: kept holds the user's Settings, Settings a test's: restore them
        if (!restore_settings(kept, winamp / L"Settings")) { fwprintf(stderr, L"can't restore Settings from Settings.before-capture (left from an interrupted capture)\n"); return 1; }
        printf("restored Settings from Settings.before-capture (left from an interrupted capture)\n");
    }
    fs::remove_all(kept, ec);
    fs::copy(winamp / L"Settings", kept, fs::copy_options::recursive, ec);
    if (ec) { fwprintf(stderr, L"can't save Settings.before-capture\n"); return 1; }
    if (!fs::exists(winamp / L"Settings.clean")) {
        fs::copy(winamp / L"Settings", winamp / L"Settings.clean", fs::copy_options::recursive, ec);
        if (ec) { fwprintf(stderr, L"can't save Settings.clean\n"); return 1; }
        printf("saved current Settings as Settings.clean\n");
    }
    fs::create_directories(out, ec);
    const fs::path plugin_dst = winamp / L"Plugins" / L"gen_skintest.dll";
    // and in_skintest.dll from beside it (unix/harness/in_skintest.cpp): it loads gen_skintest before Winamp loads
    // gen_ff and the skin, so the virtual clock covers the skin's load
    const fs::path loader_dst = winamp / L"Plugins" / L"in_skintest.dll";
    if (!g_plugin.empty()) {
        fs::copy_file(g_plugin, plugin_dst, fs::copy_options::overwrite_existing, ec);
        if (ec) { fwprintf(stderr, L"can't install %ls\n", g_plugin.c_str()); return 1; }
        const fs::path loader = g_plugin.parent_path() / L"in_skintest.dll";
        fs::copy_file(loader, loader_dst, fs::copy_options::overwrite_existing, ec);
        if (ec) { fwprintf(stderr, L"can't install %ls\n", loader.c_str()); return 1; }
    }
    for (const auto& s : skins)
        if (!run_skin(winamp, fs::absolute(s), out, wait_ms)) break;
    // the helper out again once Winamp has ended (its file stays locked a moment)
    if (!g_plugin.empty())
        for (int i = 0; i < 50 && (fs::remove(plugin_dst, ec), fs::remove(loader_dst, ec), fs::exists(plugin_dst) || fs::exists(loader_dst)); ++i)
            Sleep(200);
    // Leave the last skin's state out of the user's next normal run: the Settings found at the start. Retried for
    // up to 10 s and checked file by file: a just-ended Winamp's files can stay locked a moment (in Windows Sandbox
    // the mapped folder keeps deleted files pending), and a half restore must not pass for a whole one.
    if (!restore_settings(kept, winamp / L"Settings")) {
        fwprintf(stderr, L"can't restore Settings: the user's are in Settings.before-capture\n");
        return 1;
    }
    fs::remove_all(kept, ec);
    return 0;
}
