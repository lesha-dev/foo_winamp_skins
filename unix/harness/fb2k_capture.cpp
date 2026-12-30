// Development tool (not shipped): runs a portable foobar2000 once per skin and saves the windows of
// foo_winamp_skins as PNGs, for comparison with Winamp's (winamp_capture) and with earlier runs.
//
//   fb2k_capture.exe <fb2k_dir> <profile_template> <out_dir> [--wait secs] [--modes plan.txt] [--tracks folder]
//                    [--tracks-profile template] [--list file] skin ...
// --list: the skins from a UTF-8 file, one path a line (read_list in capture_util.h)
//
// <fb2k_dir> must be a portable install (portable_mode_enabled) used only for tests: before each skin its
// profile folder is replaced by a copy of <profile_template> (which selects the UI, Winamp Skins, with its classic
// or modern engine, and holds the component under test), then foobar2000 is started with "/winamp_skin:<skin>"
// (and "/winamp_skin_clock:<time>": the time of Winamp's screenshot of the state that start is for, from the
// plan's "#clock" lines, so clocks show Winamp's time with nothing left to animate; 12:00:00 without one)
// and given --wait seconds (default 4). Output per skin: <out_dir>\<skin stem>\NN_<title>_WxH.png for every
// visible window of the component (with the UI elements it hosts drawn in), and windows.txt in winamp_capture's format ("#workarea<TAB>l,t,r,b", then
// "NN<TAB>class<TAB>title<TAB>x,y WxH<TAB>ex=<ex-style><TAB>saved|failed|other"); other visible windows
// of the process (an error popup, foobar2000's own dialogs) are listed as "other" without a PNG. The main window
// is brought to the front first (drawn active); "#foreground<TAB>failed" says that didn't work. Windows are
// captured with PrintWindow only, so other windows on the desktop never show in them. --modes: the click plan
// (capture_util.h), each entry from a fresh start: M<n>_<title>_<layout>_WxH.png and modes.txt ("id<TAB>layout
// <TAB>png"), as winamp_capture. For skins the plan marks "#about" (declaring skin.about.group): Preferences opened on
// the modern UI's Current skin page ("/winamp_skin_prefs:about") and its about area saved as about_WxH.png.
// --tracks: the tracks state, "/skintest_tracks:<folder>" (the foo_skintest component in the profile: four tracks,
// the third paused at 0:05 or the plan's "#tracks_pos", the first selected, the second focused), every window
// saved as T<NN>_*.png and listed in tracks.txt. In the running foobar2000 when no mode capture changed a window
// there (the visualizer turned off and the tracks forwarded to it), else in one more start: from the profile, the
// visualizer turned off by the plan's "#vis_off" clicks (as winamp_capture), or from --tracks-profile (the
// visualizer saved off) for skins without them. The visualizer off in the running foobar2000: those clicks too, else
// "/winamp_skin_vis:off".
// A skin with a "#virtual_time<TAB>skin<TAB>ms" plan line (its Winamp start was captured on the virtual clock,
// winamp_capture --clock): the start state at that virtual time, "/winamp_skin_time:<ms>" before the skin
// (animations, timers and tickers stand at 0 while it loads, then advance to ms and stand still); after the start's
// captures "/winamp_skin_time:real" (the about page and tracks on real time, as in Winamp). Its modes on the virtual
// clock too, as winamp_capture --clock: each entry from a fresh start held there, every click sent while the time
// stands still, then its settle wait (and winamp_capture's margin) on the virtual clock, so the capture comes at
// Winamp's virtual time (and time of day: the start's clock stands still with it).
// A running foobar2000 from <fb2k_dir> is closed first; others are left alone.

#include "capture_util.h"

#include <tlhelp32.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Found {
    HWND hwnd;
    RECT rect;
};

std::wstring class_of(HWND h) {
    wchar_t cls[128] = {};
    GetClassNameW(h, cls, 128);
    return cls;
}

std::vector<DWORD> processes_of(const fs::path& exe) {
    std::vector<DWORD> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"foobar2000.exe") != 0) continue;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
            wchar_t path[MAX_PATH * 2] = {};
            DWORD n = DWORD(std::size(path));
            if (QueryFullProcessImageNameW(h, 0, path, &n)) {
                std::error_code ec;
                if (fs::equivalent(fs::path(path), exe, ec)) out.push_back(pe.th32ProcessID);
            }
            CloseHandle(h);
        }
    }
    CloseHandle(snap);
    return out;
}

// Closes foobar2000 processes of this install: WM_CLOSE to their windows, terminated after 10 s.
bool close_running(const fs::path& exe) {
    const std::vector<DWORD> pids = processes_of(exe);
    for (DWORD pid : pids) {
        fprintf(stderr, "closing the running test foobar2000 (PID %lu)\n", pid);
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            if (p == DWORD(lp) && IsWindowVisible(h)) PostMessageW(h, WM_CLOSE, 0, 0);
            return TRUE;
        }, LPARAM(pid));
        if (HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid)) {
            if (WaitForSingleObject(h, 10000) != WAIT_OBJECT_0) {
                TerminateProcess(h, 1);
                WaitForSingleObject(h, 5000);
            }
            CloseHandle(h);
        }
    }
    return processes_of(exe).empty();
}

BOOL CALLBACK enum_proc(HWND h, LPARAM lp) {
    auto* p = reinterpret_cast<std::pair<DWORD, std::vector<Found>*>*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != p->first || !IsWindowVisible(h)) return TRUE;
    RECT r;
    GetWindowRect(h, &r);
    if (r.right - r.left < 2 || r.bottom - r.top < 2) return TRUE;
    BYTE alpha = 255;
    DWORD flags = 0;
    if ((GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_LAYERED) && GetLayeredWindowAttributes(h, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0)
        return TRUE;
    p->second->push_back({h, r});
    return TRUE;
}

// The component's skin windows (classic main/child windows, modern layout windows).
bool is_skin_window(const std::wstring& cls) {
    return cls == L"foo_winamp_skins_main" || cls == L"foo_winamp_skins_child" || cls == L"foo_winamp_skins_modern_layout";
}

// The modern UI's hosts of embedded UI elements (the playlist, a library viewer...) and of the skin's Edit boxes:
// popups owned by their layout window, captured as part of it.
bool is_host_window(const std::wstring& cls) {
    return cls == L"foo_winamp_skins_modern_host" || cls == L"foo_winamp_skins_modern_edit";
}

// A skin window with the host popups it owns drawn in, as on screen, with its transparency (grab_transparent:
// the hosts are above it, so they're in). Off-screen: opaque (opaque = true), PrintWindow only (the screen can
// show anything on top, and a black playlist reads as "blank"), the hosts pasted in.
bool capture_with_hosts(HWND hwnd, const RECT& r, const std::vector<Found>& all, const std::wstring& path, bool& opaque) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    std::vector<BYTE> px = grab_transparent(hwnd, r, [hwnd](HWND h) { return is_host_window(class_of(h)) && GetWindow(h, GW_OWNER) == hwnd; });
    opaque = px.empty();
    if (!opaque) return write_png(px, w, h, path);
    bool from_screen = false;
    px = grab(hwnd, r, from_screen, false);
    if (px.empty()) return false;
    // hosts in z-order bottom to top (EnumWindows lists top first)
    for (auto it = all.rbegin(); it != all.rend(); ++it) {
        if (!is_host_window(class_of(it->hwnd)) || GetWindow(it->hwnd, GW_OWNER) != hwnd) continue;
        bool scr = false;
        const std::vector<BYTE> sub = grab(it->hwnd, it->rect, scr, false);
        paste(px, w, h, sub, it->rect.right - it->rect.left, it->rect.bottom - it->rect.top, it->rect.left - r.left, it->rect.top - r.top);
    }
    return write_png(px, w, h, path);
}

// The parts of an embedded playlist in a capture, from the host popups the window owns: "bar" (the command bar: it
// answers the UI's "foo_winamp_skins.bar_button" message), "list" (the host of the playlist element: it has child
// windows) and "scrollbar" (the other host with user data), as "<part> x,y,w,h" lines in <png stem>.playlist.txt
// next to the PNG, for skintest's default playlist masks; no file without them. Plus "texture" lines: where our
// stand-in for Winamp's own frame texture shows in the window (the UI's "foo_winamp_skins.fallback_area" message).
void save_playlist_parts(HWND hwnd, const RECT& r, const std::vector<Found>& all, const std::wstring& png) {
    static const UINT msg = RegisterWindowMessageW(L"foo_winamp_skins.bar_button");
    std::string lines;
    for (const auto& f : all) {
        if (class_of(f.hwnd) != L"foo_winamp_skins_modern_host" || GetWindow(f.hwnd, GW_OWNER) != hwnd || !IsWindowVisible(f.hwnd)) continue;
        DWORD_PTR a = 0;
        const char* part = nullptr;
        if (SendMessageTimeoutW(f.hwnd, msg, 0, 0, SMTO_ABORTIFHUNG, 2000, &a) && a) part = "bar";
        else if (GetWindow(f.hwnd, GW_CHILD)) part = "list";
        else if (GetWindowLongPtrW(f.hwnd, GWLP_USERDATA)) part = "scrollbar";
        if (!part) continue;
        char line[96];
        snprintf(line, sizeof line, "%s %ld,%ld,%ld,%ld\r\n", part, f.rect.left - r.left, f.rect.top - r.top, f.rect.right - f.rect.left,
                 f.rect.bottom - f.rect.top);
        lines += line;
    }
    if (lines.empty()) return;
    static const UINT area_msg = RegisterWindowMessageW(L"foo_winamp_skins.fallback_area");
    for (WPARAM i = 0; i < 4096; ++i) {
        DWORD_PTR a = 0, b = 0;
        if (!SendMessageTimeoutW(hwnd, area_msg, i, 0, SMTO_ABORTIFHUNG, 5000, &a) || !a) break;
        if (!SendMessageTimeoutW(hwnd, area_msg, i, 1, SMTO_ABORTIFHUNG, 5000, &b) || !b) break;
        const int x0 = int(a & 0xFFFF) - 1, y0 = int((a >> 16) & 0xFFFF) - 1, x1 = int(b & 0xFFFF) - 1, y1 = int((b >> 16) & 0xFFFF) - 1;
        char line[96];
        snprintf(line, sizeof line, "texture %d,%d,%d,%d\r\n", x0, y0, x1 - x0, y1 - y0);
        lines += line;
    }
    std::ofstream(fs::path(png).replace_extension(L".playlist.txt"), std::ios::binary | std::ios::trunc) << lines;
}

// Retried for up to 15 s: a just-closed foobar2000's files can stay locked a moment (in Windows Sandbox the mapped
// folder keeps a deleted file pending until its last handle closes). After 2 s a foobar2000 of the install still
// running (one that outlived its termination wait: Nitrous_Audio_CTI's run, its DLLs "Access is denied") is ended.
bool copy_profile(const fs::path& from, const fs::path& to) {
    std::string why; // the last attempt's failure, printed when all of them failed
    const fs::path exe = to.parent_path() / L"foobar2000.exe";
    for (int attempt = 0; attempt < 60; ++attempt) {
        if (attempt) Sleep(250);
        if (attempt == 8)
            for (DWORD pid : processes_of(exe))
                if (HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid)) {
                    fprintf(stderr, "the profile is held: ending a test foobar2000 still running (PID %lu)\n", pid);
                    TerminateProcess(h, 1);
                    WaitForSingleObject(h, 10000);
                    CloseHandle(h);
                }
        std::error_code ec;
        fs::remove_all(to, ec);
        if (fs::exists(to)) {
            why = "can't delete the old profile: " + ec.message();
            std::error_code ec2; // what is left: the files something still holds
            for (auto it = fs::recursive_directory_iterator(to, ec2); !ec2 && it != fs::recursive_directory_iterator(); it.increment(ec2))
                if (it->is_regular_file(ec2)) why += "\n  left: " + utf8(it->path().wstring());
            continue;
        }
        fs::copy(from, to, fs::copy_options::recursive, ec);
        if (!ec) return true;
        why = "can't copy the template: " + ec.message();
    }
    fprintf(stderr, "%s\n", why.c_str());
    return false;
}

// foobar2000 crashed: its crash reports (profile\crash reports\, wiped by the next start's copy_profile) copied to
// out\crash\, crash.txt ("<state><TAB><call path>") beside the captures, the test foobar2000 terminated. state: what the
// capture was doing ("start", "tracks", "<id>:<layout>"). The skin's capture then stops; the others go on.
bool crashed(const fs::path& fb2k, const fs::path& out, const fs::path& skin, const std::wstring& state) {
    const fs::path dir = fb2k / L"profile" / L"crash reports";
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || fs::is_empty(dir, ec)) return false;
    Sleep(1500); // the report and its dump written to the end
    fs::create_directories(out / L"crash", ec);
    std::string call;
    for (const auto& f : fs::directory_iterator(dir, ec)) {
        fs::copy_file(f.path(), out / L"crash" / f.path().filename(), fs::copy_options::overwrite_existing, ec);
        if (f.path().extension() != L".txt" || !call.empty()) continue;
        std::ifstream in(f.path(), std::ios::binary);
        bool next = false;
        for (std::string ln; std::getline(in, ln);) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            if (next) { call = ln; break; }
            next = ln == "Call path:";
        }
    }
    std::ofstream(out / L"crash.txt", std::ios::binary | std::ios::trunc) << utf8(state) << '\t' << call << "\r\n";
    fprintf(stderr, "%s: foobar2000 crashed (%s; call path %s): capture stopped\n", utf8(skin.filename().wstring()).c_str(), utf8(state).c_str(),
            call.empty() ? "unknown" : call.c_str());
    for (DWORD pid : processes_of(fb2k / L"foobar2000.exe"))
        if (HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid)) {
            TerminateProcess(h, 1);
            WaitForSingleObject(h, 5000);
            CloseHandle(h);
        }
    return true;
}

struct Launched {
    PROCESS_INFORMATION pi{};
    ~Launched() {
        if (!pi.hProcess) return;
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
};

std::map<std::wstring, int> g_settle; // the plan's "#settle" lines: the wait after the start, by skin stem
// The plan's "#clock<TAB>skin<TAB>state<TAB>HH:MM:SS.mmm" lines: when Winamp's screenshot of that state was taken
// (state "start", "tracks" or "<id>:<layout>"), ms since midnight, by "stem|state".
std::map<std::wstring, int> g_clock;
constexpr int kRealTimeMargin = 700; // winamp_capture's: added to each click's settle wait on the virtual clock
int g_forward_ms = 150; // how long the last forwarded /winamp_skin_clock took
std::map<std::wstring, int> g_virtual_ms; // the plan's "#virtual_time" lines: the virtual time Winamp's start was held at, by skin stem
// the plan's "#virtual_time_tracks<TAB>skin<TAB>ms<TAB>from" lines: Winamp's tracks state on the virtual clock, held
// at ms for its captures, set up while held at from (its start's settle time), by skin stem
std::map<std::wstring, std::pair<int, int>> g_virtual_tracks;

int clock_of(const fs::path& skin, const std::wstring& state) {
    const auto it = g_clock.find(skin.stem().wstring() + L"|" + state);
    return it == g_clock.end() ? -1 : it->second;
}

// Hands command-line tokens to the running foobar2000: a second foobar2000.exe forwards them to it and exits.
void forward(const fs::path& fb2k, const std::wstring& args) {
    std::wstring cmd = L"\"" + (fb2k / L"foobar2000.exe").wstring() + L"\"" + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, fb2k.c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// Waits wait_ms before a capture, with foobar2000's test clock set (forwarded to the running one) so that it shows
// at (ms since midnight; -1: left alone) when the wait is over: the time Winamp's screenshot shows.
void clock_then_wait(const fs::path& fb2k, int at, int wait_ms) {
    if (at < 0) {
        Sleep(static_cast<DWORD>(wait_ms));
        return;
    }
    const int day = 24 * 3600 * 1000, v = ((at - wait_ms + g_forward_ms) % day + day) % day;
    wchar_t arg[64];
    swprintf(arg, 64, L" \"/winamp_skin_clock:%02d:%02d:%02d.%03d\"", v / 3600000, v / 60000 % 60, v / 1000 % 60, v % 1000);
    const fs::path exe = fb2k / L"foobar2000.exe";
    std::wstring cmd = L"\"" + exe.wstring() + L"\"" + arg;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const ULONGLONG t0 = GetTickCount64();
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, fb2k.c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    g_forward_ms = static_cast<int>(GetTickCount64() - t0);
    if (wait_ms > g_forward_ms) Sleep(static_cast<DWORD>(wait_ms - g_forward_ms));
}

std::map<std::wstring, int> g_settle_tracks; // "#settle_tracks": the wait after the tracks state is set up
std::map<std::wstring, std::vector<PlanStep>> g_vis_off; // "#vis_off": the clicks that turn the visualizer off
std::map<std::wstring, std::map<std::wstring, std::vector<PlanStep>>> g_vis_off_mode; // "#vis_off_mode": a tracks shade's
std::map<std::wstring, int> g_tracks_pos;    // "#tracks_pos": where the tracks state is paused (ms; else 0:05)

// A fresh profile from the template, foobar2000 started with the skin; after the component says the skin is
// loaded, the skin's settle time (the plan's measure, else --wait).

// state: the capture this start is for ("start", "tracks", "<id>:<layout>"): its clock is the one set.
bool launch(const fs::path& fb2k, const fs::path& tmpl, const fs::path& skin, int wait_ms, Launched& l, const std::wstring& extra = L"",
            const std::wstring& state = L"start") {
    const fs::path exe = fb2k / L"foobar2000.exe";
    if (!close_running(exe)) {
        fprintf(stderr, "the test foobar2000 doesn't close: stopped\n");
        return false;
    }
    if (!copy_profile(tmpl, fb2k / L"profile")) {
        fprintf(stderr, "can't restore the profile from %s\n", utf8(tmpl.wstring()).c_str());
        return false;
    }
    // the clock first: the skin then loads with it. Winamp's time of the capture this start is for, less the start's
    // settle time and a second for loading, so that a clock that animates its changes (FlipClock) has no change left
    // to animate when it's set exactly after the load (clock_then_wait); 12:00 without one
    const auto st = g_settle.find(skin.stem().wstring());
    const int settle_ms = st != g_settle.end() ? st->second : wait_ms;
    // On the virtual clock (--clock, the start): Winamp's time is when its virtual time reached the settle time and
    // stood still, so the clock starts that much before it, at virtual time 0, and stands still there with it.
    // there: the virtual time Winamp's was held at (its settle wait, more than the plan's settle measure)
    // The tracks state on it: held at Winamp's from= first (the state is set up there), its time of day that of
    // its capture time ms.
    const auto vt = g_virtual_ms.find(skin.stem().wstring());
    const auto vtt = g_virtual_tracks.find(skin.stem().wstring());
    const bool virt = state == L"start" ? vt != g_virtual_ms.end() : state == L"tracks" && vtt != g_virtual_tracks.end();
    const int virt_ms = !virt ? settle_ms : state == L"start" ? vt->second : vtt->second.second;
    const int virt_clock_ms = virt && state == L"tracks" ? vtt->second.first : virt_ms;
    std::wstring clock_arg = L" /winamp_skin_clock:12:00:00";
    if (const int at = clock_of(skin, state); at >= 0) {
        const int day = 24 * 3600 * 1000, v = ((at - (virt ? virt_clock_ms : settle_ms + 1000)) % day + day) % day;
        wchar_t arg[64];
        swprintf(arg, 64, L" \"/winamp_skin_clock:%02d:%02d:%02d.%03d\"", v / 3600000, v / 60000 % 60, v / 1000 % 60, v % 1000);
        clock_arg = arg;
    }
    if (virt) clock_arg += L" /winamp_skin_time:" + std::to_wstring(virt_ms);
    // tickers off, as the test Winamp's gen_skintest has them (captures show the texts unscrolled); every window at
    // scale 1 after the skin's start (and after each mode's clicks), as gen_skintest sets them in the test Winamp;
    // skins' message boxes to the console (no modal popup in front of the capture)
    std::wstring cmd = L"\"" + exe.wstring() + L"\"" + clock_arg + L" /winamp_skin_tickers:off /winamp_skin_scale:1 /winamp_skin_msgbox:off \"/winamp_skin:" + skin.wstring() + L"\"" + extra;
    park_cursor();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, fb2k.c_str(), &si, &l.pi)) {
        fprintf(stderr, "can't start %s\n", utf8(exe.wstring()).c_str());
        return false;
    }
    const ULONGLONG t0 = GetTickCount64();
    WaitForInputIdle(l.pi.hProcess, 15000);
    // the component says when the skin is loaded; then until its windows stop changing (wait_ms at most)
    const std::wstring ev_name = L"Local\\foo_winamp_skins_loaded_" + std::to_wstring(l.pi.dwProcessId);
    HANDLE ev = nullptr;
    for (int i = 0; i < 150 && !ev; ++i) {
        ev = OpenEventW(SYNCHRONIZE, FALSE, ev_name.c_str());
        if (!ev) {
            if (WaitForSingleObject(l.pi.hProcess, 0) == WAIT_OBJECT_0) break; // it quit
            Sleep(100);
        }
    }
    if (ev) {
        WaitForSingleObject(ev, 15000);
        CloseHandle(ev);
    } else {
        fprintf(stderr, "no skin-loaded signal (an older foo_winamp_skins?): waiting %d ms\n", wait_ms);
    }
    const ULONGLONG t1 = GetTickCount64();
    // the skin's settle time (the plan's measure, else --wait) after it's loaded
    if (virt) Sleep(static_cast<DWORD>(virt_ms + 300)); // there and standing still: its clock set already
    else clock_then_wait(fb2k, clock_of(skin, state), settle_ms);
    if (getenv("FB2K_CAPTURE_TIMES")) printf("  start: loaded after %llu ms, settled after %llu more\n", t1 - t0, GetTickCount64() - t1);
    return true;
}

std::vector<Found> windows_of(DWORD pid) {
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    return wins;
}

// foobar2000's "Processing Files" progress (System.playFile of a URL, read before it's added: The Official Ford
// Sync's promo video, on a host long gone): cancelled, so the URL isn't added later in the run. Winamp adds the
// URL at once instead ("[Locating]"); the skin masks that.
void cancel_progress(DWORD pid) {
    for (int i = 0; i < 50; ++i) {
        bool any = false;
        for (const auto& f : windows_of(pid))
            if (class_of(f.hwnd) == L"#32770" && IsWindowVisible(f.hwnd) && window_text(f.hwnd) == L"Processing Files") {
                PostMessageW(f.hwnd, WM_COMMAND, IDCANCEL, 0);
                any = true;
            }
        if (!any) return;
        Sleep(100);
    }
}

bool is_main(HWND h) {
    const std::wstring cls = class_of(h);
    // modern: the main container's windows are the skin windows that aren't tool windows (the taskbar button is
    // the app window's, which owns them all)
    return cls == L"foo_winamp_skins_main" || (cls == L"foo_winamp_skins_modern_layout" && !(GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW));
}

// The window of a container: "main" is the main window, the others are titled with their name.
HWND find_window(DWORD pid, const std::wstring& id, const std::wstring& name) {
    for (const auto& f : windows_of(pid)) {
        if (!is_skin_window(class_of(f.hwnd))) continue;
        if (_wcsicmp(id.c_str(), L"main") == 0 ? is_main(f.hwnd) : window_text(f.hwnd) == name) return f.hwnd;
    }
    return nullptr;
}

// Brings the main window to the front; false (and a "#foreground" line) if another program kept the focus.
bool front(DWORD pid, std::ofstream& log, PROCESS_INFORMATION& pi) {
    for (const auto& f : windows_of(pid))
        if (is_main(f.hwnd)) {
            if (bring_to_front(f.hwnd)) return true;
            break;
        }
    HWND fg = GetForegroundWindow();
    DWORD fpid = 0;
    GetWindowThreadProcessId(fg, &fpid);
    log << "#foreground\tfailed\t" << utf8(class_of(fg)) << "\t" << utf8(window_text(fg)) << "\t"
        << (fpid == pi.dwProcessId ? "same process" : "other process") << "\r\n";
    return false;
}

// The modern UI's Preferences page "Current skin": its about control (IDC_SKIN_ABOUT) saved as about_WxH.png.
void capture_about(const fs::path& exe, DWORD pid, const fs::path& out) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\" /winamp_skin_prefs:about"; // forwarded to the running one
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, exe.parent_path().c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    for (int i = 0; i < 100; ++i) {
        Sleep(100);
        for (const auto& f : windows_of(pid)) {
            if (class_of(f.hwnd) != L"#32770") continue;
            std::vector<HWND> kids;
            EnumChildWindows(f.hwnd, [](HWND h, LPARAM lp) -> BOOL { reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h); return TRUE; },
                             reinterpret_cast<LPARAM>(&kids));
            for (HWND k : kids) {
                if (GetDlgCtrlID(k) != 1128 || !IsWindowVisible(k)) continue; // IDC_SKIN_ABOUT
                Sleep(1000); // as winamp_capture: 1 s after the page shows (the about group runs live: fades, timers)
                // the client area only: the control's border isn't the skin's (Winamp's about group has none)
                RECT r, c;
                GetWindowRect(k, &r);
                GetClientRect(k, &c);
                POINT o{0, 0};
                ClientToScreen(k, &o);
                const int ww = r.right - r.left, cw = c.right, ch = c.bottom, dx = o.x - r.left, dy = o.y - r.top;
                wchar_t name[64];
                swprintf(name, 64, L"about_%dx%d.png", cw, ch);
                bool from_screen = false;
                const std::vector<BYTE> px = grab(k, r, from_screen, false);
                if (!px.empty() && cw > 0 && ch > 0) {
                    std::vector<BYTE> client(static_cast<size_t>(cw) * ch * 4);
                    for (int y = 0; y < ch; ++y)
                        memcpy(&client[static_cast<size_t>(y) * cw * 4], &px[(static_cast<size_t>(y + dy) * ww + dx) * 4], static_cast<size_t>(cw) * 4);
                    write_png(client, cw, ch, (out / name).wstring());
                }
                PostMessageW(f.hwnd, WM_CLOSE, 0, 0);
                for (int j = 0; j < 30 && IsWindow(f.hwnd); ++j) Sleep(100); // gone before the next clicks
                return;
            }
        }
    }
    fprintf(stderr, "  about: no Preferences page\n");
}

// Every visible window of the process: the component's saved as <prefix>NN_<title>_WxH.png (with the hosts of
// embedded elements drawn in), all listed in <log_name> (winamp_capture's windows.txt format); the main window is
// brought to the front first.
// first: captured before the others, and each window activated, then captured as first's time display has just
// switched to shown (classic skins paused: the main window's and the playlist editor's time displays blink, shown a
// second at a time, and activating the windows one by one can take longer than that).
void capture_windows(PROCESS_INFORMATION& pi, const fs::path& out, const std::wstring& prefix, const std::wstring& log_name, int& n, int& saved,
                     HWND first = nullptr) {
    std::ofstream log(out / log_name, std::ios::binary | std::ios::trunc);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    char wa_line[96];
    snprintf(wa_line, sizeof wa_line, "#workarea\t%ld,%ld,%ld,%ld\r\n", wa.left, wa.top, wa.right, wa.bottom);
    log << wa_line;
    cancel_progress(pi.dwProcessId);
    front(pi.dwProcessId, log, pi);
    std::vector<Found> wins = windows_of(pi.dwProcessId);
    if (first) std::stable_partition(wins.begin(), wins.end(), [first](const Found& f) { return f.hwnd == first; });
    for (const auto& f : wins) {
        const std::wstring cls = class_of(f.hwnd), title = window_text(f.hwnd);
        if (is_host_window(cls)) continue; // in its owner's capture
        const int w = f.rect.right - f.rect.left, h = f.rect.bottom - f.rect.top;
        const char* state = "other";
        bool opaque = false;
        if (is_skin_window(cls) && untested_window(title)) {
            state = "skipped";
        } else if (is_skin_window(cls)) {
            wchar_t name[160];
            swprintf(name, 160, L"%ls%02d_%ls_%dx%d.png", prefix.c_str(), n, sanitize(title.empty() ? cls : title).c_str(), w, h);
            if (!bring_to_front(f.hwnd)) { // each window captured active (its title bar), as in winamp_capture
                HWND fg = GetForegroundWindow();
                fprintf(stderr, "  %s: not activated (foreground: %s \"%s\")\n", utf8(title).c_str(), utf8(class_of(fg)).c_str(), utf8(window_text(fg)).c_str());
            }
            if (first && f.hwnd != first) wait_time_shown(first, 4000, nullptr, false); // first: caught shown already
            state = capture_with_hosts(f.hwnd, f.rect, wins, (out / name).wstring(), opaque) ? "saved" : "failed";
            if (state[0] == 's') save_playlist_parts(f.hwnd, f.rect, wins, (out / name).wstring());
            saved += state[0] == 's';
        }
        char line[1024];
        snprintf(line, sizeof line, "%02d\t%s\t%s\t%ld,%ld %dx%d\tex=%08lx\t%s%s\r\n", n, utf8(cls).c_str(), utf8(title).c_str(), f.rect.left,
                 f.rect.top, w, h, static_cast<unsigned long>(GetWindowLongW(f.hwnd, GWL_EXSTYLE)), state, opaque ? " (opaque)" : "");
        log << line;
        ++n;
    }
}

std::map<std::wstring, std::vector<PlanEntry>> g_plan; // --modes, by skin file stem
std::wstring g_tracks;                                 // --tracks: folder of test tracks (foo_skintest)
fs::path g_tracks_profile; // --tracks-profile: the profile template for the tracks state (else the main one)
std::set<std::wstring> g_about; // the plan's "#about<TAB>skin" lines: skins declaring skin.about.group

// A plan entry's clicks in foobar2000 (pid), each followed by the window it leads to changing and its settle wait
// (t: the virtual time the clicks have reached, ms, else -1; clock_key: the state whose Winamp capture time the
// clock is set to before the capture). The windows clicked go into dirty. false: a window to click wasn't there.
bool play_steps(const fs::path& fb2k, const fs::path& skin, DWORD pid, const PlanEntry& m, int& t, bool panel, const std::wstring& clock_key,
                std::set<std::wstring>& dirty) {
    for (const PlanStep& st : m.steps) {
        if (st.kind == L"open" && find_window(pid, st.target, st.target_name)) continue;
        HWND w = find_window(pid, st.id, st.name);
        if (!w) {
            fprintf(stderr, "%s: no window %s\n", utf8(skin.filename().wstring()).c_str(), utf8(st.name).c_str());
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
        if (st.kind == L"config") forward(fb2k, L" \"/winamp_skin_config:" + st.target + L"\""); // a skin setting (winamp_capture's)
        else post_click(w, st);
        if (t >= 0) { // the time for the click's effects first: it stands still otherwise
            t += st.settle_ms + kRealTimeMargin;
            forward(fb2k, L" /winamp_skin_time:" + std::to_wstring(t));
            Sleep(static_cast<DWORD>(st.settle_ms + kRealTimeMargin + 300));
        }
        // the window the click leads to changed first, then the step's settle time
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
        // the window's capture: the clock as Winamp's screenshot of this layout shows it
        if (t < 0) clock_then_wait(fb2k, &st == &m.steps.back() ? clock_of(skin, clock_key) : -1, st.settle_ms);
        dirty.insert(st.id);
        if (!st.target.empty()) dirty.insert(st.target);
    }
    return true;
}

bool run_skin(const fs::path& fb2k, const fs::path& tmpl, const fs::path& skin, const fs::path& out_root, int wait_ms) {
    const fs::path out = out_root / skin.stem();
    std::error_code ec;
    fs::create_directories(out, ec);
    for (const auto& f : fs::directory_iterator(out, ec))
        if (f.path().extension() == L".png" || f.path().wstring().ends_with(L".playlist.txt") || f.path().filename() == L"modes.txt" || f.path().filename() == L"dialogs.txt" || f.path().filename() == L"tracks.txt" || f.path().filename() == L"offscreen.txt" || f.path().filename() == L"crash.txt") fs::remove(f.path(), ec);
    fs::remove_all(out / L"crash", ec);
    int n = 0, saved = 0, modes = 0, launches = 1;
    const ULONGLONG t0 = GetTickCount64();
    ULONGLONG t_launch = 0, t_about = 0;
    // foobar2000 crashed (crashed()): the skin's capture stopped there, the run goes on with the next skin
    auto crash = [&](const std::wstring& state) { return crashed(fb2k, out, skin, state); };
    auto l = std::make_unique<Launched>();
    if (!launch(fb2k, tmpl, skin, wait_ms, *l)) return false;
    t_launch = GetTickCount64() - t0;
    if (crash(L"start")) return true;
    {
        capture_windows(l->pi, out, L"", L"windows.txt", n, saved);
        // on real time from here: the about page, modes and tracks (as in Winamp)
        if (g_virtual_ms.count(skin.stem().wstring())) forward(fb2k, L" /winamp_skin_time:real");
        const ULONGLONG ta = GetTickCount64();
        if (g_about.count(skin.stem().wstring())) capture_about(fb2k / L"foobar2000.exe", l->pi.dwProcessId, out);
        t_about = GetTickCount64() - ta;
    }
    if (crash(L"start")) return true;
    // The plan: each entry's clicks, then the window captured in its new layout. Entries run on in the same
    // foobar2000 while they click only windows no earlier entry changed (Winamp's captures start fresh each
    // time; this gives the same state, faster); otherwise a fresh start.
    std::set<std::wstring> dirty; // container ids changed in the running foobar2000
    if (const auto it = g_plan.find(skin.stem().wstring()); it != g_plan.end()) {
        std::ofstream mlog(out / L"modes.txt", std::ios::binary | std::ios::trunc);
        // entries whose clicks open a dialog (a file dialog, a message box), not captured: it would show over the
        // window (as winamp_capture's dialogs.txt). The next entry then starts fresh.
        std::ofstream dlog(out / L"dialogs.txt", std::ios::binary | std::ios::trunc);
        bool after_dialog = false;
        for (const PlanEntry& m : it->second) {
            // on the virtual clock: every entry from a fresh start (the first one's switched to real time)
            const auto vt = g_virtual_ms.find(skin.stem().wstring());
            int t = vt != g_virtual_ms.end() ? vt->second : -1; // the virtual time the entry's clicks have reached (ms)
            bool fresh = t >= 0 || dirty.count(m.id) > 0 || after_dialog;
            after_dialog = false;
            for (const PlanStep& st : m.steps) fresh |= dirty.count(st.id) || (!st.target.empty() && dirty.count(st.target));
            if (fresh) {
                l = std::make_unique<Launched>();
                if (!launch(fb2k, tmpl, skin, wait_ms, *l, L"", t >= 0 ? std::wstring(L"start") : m.id + L":" + m.layout)) return false;
                dirty.clear();
                ++launches;
                if (crash(L"start")) return true;
            }
            const DWORD pid = l->pi.dwProcessId;
            bool ok = true;
            // "<layout>@<name>": a panel the clicks show in a window that keeps its layout and size (modern_harness --modes)
            const bool panel = m.layout.find(L'@') != std::wstring::npos;
            if (!play_steps(fb2k, skin, pid, m, t, panel, m.id + L":" + m.layout, dirty)) ok = false;
            dirty.insert(m.id);
            if (crash(m.id + L":" + m.layout)) return true; // before anything is forwarded to it
            if (ok) { // every window back at scale 1 (a click's setScale: LeopardxTNV's shade button), as winamp_capture
                forward(fb2k, L" /winamp_skin_scale:1");
                Sleep(150);
            }
            HWND now = ok ? find_window(pid, m.id, m.name) : nullptr;
            if (!now) {
                if (ok) fprintf(stderr, "%s: %s didn't open\n", utf8(skin.filename().wstring()).c_str(), utf8(m.name).c_str());
                continue;
            }
            cancel_progress(pid);
            HWND dialog = nullptr;
            for (const auto& f : windows_of(pid))
                if (class_of(f.hwnd) == L"#32770" && IsWindowVisible(f.hwnd)) dialog = f.hwnd;
            if (dialog) {
                const std::wstring title = window_text(dialog);
                dlog << utf8(m.id) << '\t' << utf8(m.layout) << '\t' << utf8(title) << "\r\n";
                fprintf(stderr, "%s: %s %s: foobar2000 opened a dialog (%s): not captured\n", utf8(skin.filename().wstring()).c_str(),
                        utf8(m.id).c_str(), utf8(m.layout).c_str(), utf8(title).c_str());
                PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
                after_dialog = true;
                continue;
            }
            bring_to_front(now);
            RECT r;
            GetWindowRect(now, &r);
            wchar_t name[200];
            swprintf(name, 200, L"M%d_%ls_%ls_%ldx%ld.png", modes, sanitize(window_text(now)).c_str(), sanitize(m.layout).c_str(), r.right - r.left,
                     r.bottom - r.top);
            bool opaque = false;
            if (capture_with_hosts(now, r, windows_of(pid), (out / name).wstring(), opaque))
                mlog << utf8(m.id) << '\t' << utf8(m.layout) << '\t' << utf8(name) << "\r\n";
            ++modes;
            park_cursor(); // after a "hover" step's
        }
    }
    // With tracks (--tracks): foo_skintest's state, every window again as T<NN>_*.png and tracks.txt.
    int tn = 0, tsaved = 0;
    if (!g_tracks.empty()) {
        const auto tp = g_tracks_pos.find(skin.stem().wstring());
        const std::wstring pos_arg = tp != g_tracks_pos.end() ? L" \"/skintest_pos:" + std::to_wstring(tp->second) + L"\"" : L"";
        const std::wstring tracks_arg = pos_arg + L" \"/skintest_tracks:" + g_tracks + L"\"";
        // the visualizer off by the plan's clicks, as winamp_capture (a skin's own mode gives way only to a change at
        // run time), from the start state
        const auto vo = g_vis_off.find(skin.stem().wstring());
        auto vis_off_clicks = [&] {
            const auto st0 = g_settle.find(skin.stem().wstring());
            Sleep(static_cast<DWORD>(vis_off_extra_ms(st0 != g_settle.end() ? st0->second : wait_ms)));
            for (const PlanStep& st : vo->second) {
                HWND w = find_window(l->pi.dwProcessId, st.id, st.name);
                if (!w) {
                    fprintf(stderr, "%s: no window %s (visualizer off)\n", utf8(skin.filename().wstring()).c_str(), utf8(st.name).c_str());
                    break;
                }
                post_click(w, st);
                clock_then_wait(fb2k, -1, st.settle_ms);
            }
        };
        const auto vtt = g_virtual_tracks.find(skin.stem().wstring());
        if (vtt != g_virtual_tracks.end()) {
            // on the virtual clock, as winamp_capture: a fresh start held at the start's settle time, the visualizer
            // turned off and the tracks set up while held there (Winamp's order), then on to its capture time
            l = std::make_unique<Launched>();
            if (!launch(fb2k, vo != g_vis_off.end() || g_tracks_profile.empty() ? tmpl : g_tracks_profile, skin, wait_ms, *l, L"", L"tracks"))
                return false;
            ++launches;
            if (vo != g_vis_off.end()) vis_off_clicks();
            else forward(fb2k, L" /winamp_skin_vis:off");
            forward(fb2k, tracks_arg);
        } else if (dirty.empty() && l && l->pi.hProcess && WaitForSingleObject(l->pi.hProcess, 0) == WAIT_TIMEOUT) {
            // the running foobar2000 still shows the start (no mode changed a window): the visualizer off, as the
            // tracks profile has it, and the tracks added to it; no second start
            if (vo != g_vis_off.end()) vis_off_clicks();
            else forward(fb2k, L" /winamp_skin_vis:off");
            forward(fb2k, tracks_arg);
        } else if (vo != g_vis_off.end()) {
            l = std::make_unique<Launched>();
            if (!launch(fb2k, tmpl, skin, wait_ms, *l, L"", L"tracks")) return false;
            ++launches;
            vis_off_clicks();
            forward(fb2k, tracks_arg);
        } else {
            l = std::make_unique<Launched>();
            if (!launch(fb2k, g_tracks_profile.empty() ? tmpl : g_tracks_profile, skin, wait_ms, *l, tracks_arg, L"tracks")) return false;
            ++launches;
        }
        if (crash(L"tracks")) return true;
        const std::wstring ev_name = L"Local\\skintest_tracks_" + std::to_wstring(l->pi.dwProcessId);
        HANDLE ev = nullptr;
        for (int i = 0; i < 100 && !ev; ++i)
            if (!(ev = OpenEventW(SYNCHRONIZE, FALSE, ev_name.c_str()))) Sleep(100);
        if (ev) {
            WaitForSingleObject(ev, 10000); // set once paused and moved
            CloseHandle(ev);
            const ULONGLONG t_pause = GetTickCount64();
            const bool classic = _wcsicmp(skin.extension().c_str(), L".wal") != 0;
            // modern skins: the skin's settle time for this state. Classic skins: the paused time display caught as it
            // switches to shown (it blinks), watched straight away, as winamp_capture does
            const auto st = g_settle_tracks.find(skin.stem().wstring());
            if (vtt != g_virtual_tracks.end()) { // on to Winamp's capture time and held there (its clock set at the start)
                forward(fb2k, L" /winamp_skin_time:" + std::to_wstring(vtt->second.first));
                Sleep(static_cast<DWORD>((std::max)(0, vtt->second.first - vtt->second.second) + 300));
            } else if (!classic) clock_then_wait(fb2k, clock_of(skin, L"tracks"), st != g_settle_tracks.end() ? st->second : wait_ms);
            HWND classic_main = nullptr;
            if (classic)
                for (const auto& f : windows_of(l->pi.dwProcessId))
                    if (class_of(f.hwnd) == L"foo_winamp_skins_main") {
                        classic_main = f.hwnd;
                        const ULONGLONG t_watch = GetTickCount64() - t_pause;
        std::string trace;
        if (!wait_time_shown(f.hwnd, 4000, &trace)) fwprintf(stderr, L"  tracks: the time display didn't blink\n");
                        printf("  tracks: time display shown %llu ms after the pause (watched from %llu:%s)\n", GetTickCount64() - t_pause, t_watch, trace.c_str());
                        break;
                    }
            if (crash(L"tracks")) return true;
            capture_windows(l->pi, out, L"T", L"tracks.txt", tn, tsaved, classic_main);
            // classic skins: the playlist editor windowshaded in this state too, as winamp_capture does
            if (HWND pe = classic ? find_window(l->pi.dwProcessId, L"pledit", L"Winamp Playlist Editor") : nullptr; pe && shade_window(pe)) {
                RECT r;
                GetWindowRect(pe, &r);
                wchar_t name[200];
                swprintf(name, 200, L"TM0_%ls_shade_%ldx%ld.png", sanitize(window_text(pe)).c_str(), r.right - r.left, r.bottom - r.top);
                bool opaque = false;
                if (capture_with_hosts(pe, r, windows_of(l->pi.dwProcessId), (out / name).wstring(), opaque)) {
                    std::ofstream ml(out / L"modes.txt", std::ios::binary | std::ios::app);
                    ml << "tracks:pledit\tshade\t" << utf8(name) << "\r\n";
                }
            } else if (classic) {
                fwprintf(stderr, L"  tracks: the playlist editor didn't windowshade\n");
            }
            // modern skins: the plan's windowshade entries in this state too, as winamp_capture does
            // ("tracks:<id><TAB>shade", TM<n>_*.png): one after another, each only where no earlier one changed a
            // window it clicks
            if (const auto it = classic ? g_plan.end() : g_plan.find(skin.stem().wstring()); it != g_plan.end()) {
                std::set<std::wstring> shaded;
                int k = 0, t = vtt != g_virtual_tracks.end() ? vtt->second.first : -1;
                const DWORD pid = l->pi.dwProcessId;
                for (const PlanEntry& m : it->second) {
                    if (m.layout != L"shade") continue;
                    bool clash = shaded.count(m.id) > 0;
                    for (const PlanStep& st : m.steps) clash |= shaded.count(st.id) || (!st.target.empty() && shaded.count(st.target));
                    if (clash) {
                        fprintf(stderr, "  tracks: %s shade not captured (an earlier shade changed its windows)\n", utf8(m.id).c_str());
                        continue;
                    }
                    // its steps, then the clicks that turn its Vis off ("#vis_off_mode")
                    const bool ok = play_steps(fb2k, skin, pid, with_vis_off_mode(m, skin.stem().wstring(), g_vis_off_mode), t, false,
                                               L"tracks:" + m.id + L":shade", shaded);
                    shaded.insert(m.id);
                    if (crash(L"tracks:" + m.id + L":shade")) return true;
                    if (ok && _wcsicmp(skin.extension().c_str(), L".wal") == 0) { // back at scale 1, as the modes above
                        forward(fb2k, L" /winamp_skin_scale:1");
                        Sleep(150);
                    }
                    HWND now = ok ? find_window(pid, m.id, m.name) : nullptr;
                    if (!now) {
                        fprintf(stderr, "  tracks: %s shade didn't open\n", utf8(m.id).c_str());
                        continue;
                    }
                    // a "#vis_off_mode" line without steps: no click reaches its Vis, turned off directly (as winamp_capture)
                    if (vis_forced_off(skin.stem().wstring(), m.id, m.layout, g_vis_off_mode)) {
                        forward(fb2k, L" /winamp_skin_vis:off");
                        Sleep(300);
                    }
                    cancel_progress(pid);
                    bring_to_front(now);
                    RECT r;
                    GetWindowRect(now, &r);
                    wchar_t name[200];
                    swprintf(name, 200, L"TM%d_%ls_shade_%ldx%ld.png", k, sanitize(window_text(now)).c_str(), r.right - r.left, r.bottom - r.top);
                    bool opaque = false;
                    if (capture_with_hosts(now, r, windows_of(pid), (out / name).wstring(), opaque)) {
                        std::ofstream ml(out / L"modes.txt", std::ios::binary | std::ios::app);
                        ml << "tracks:" << utf8(m.id) << "\tshade\t" << utf8(name) << "\r\n";
                    }
                    ++k;
                    park_cursor();
                }
                if (k) printf("  tracks: %d shade window(s)\n", k);
            }
        } else {
            std::ifstream lg(fb2k / L"profile" / L"skintest.log");
            std::string steps, ln;
            while (std::getline(lg, ln)) steps += (steps.empty() ? "" : ", ") + ln;
            fprintf(stderr, "%s: no tracks state (foo_skintest steps: %s)\n", utf8(skin.filename().wstring()).c_str(),
                    steps.empty() ? "none: is it in the profile?" : steps.c_str());
        }
    }
    if (crash(L"end")) return true;
    printf("%s: %d windows, %d saved, %d modes; %llu ms (first start %llu, about %llu, %d starts)\n", utf8(skin.filename().wstring()).c_str(), n,
           saved, modes, GetTickCount64() - t0, t_launch, t_about, launches);
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 5) {
        fwprintf(stderr, L"usage: fb2k_capture <fb2k_dir> <profile_template> <out_dir> [--wait secs] [--modes plan.txt] [--tracks folder] [--tracks-profile template] skin ...\n");
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const fs::path fb2k = fs::absolute(argv[1]), tmpl = fs::absolute(argv[2]), out = fs::absolute(argv[3]);
    int wait_ms = 1000; // without a plan's measure
    std::vector<fs::path> skins;
    for (int i = 4; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--wait" && i + 1 < argc) wait_ms = int(_wtof(argv[++i]) * 1000);
        else if (a == L"--tracks" && i + 1 < argc) g_tracks = fs::absolute(argv[++i]).wstring();
        else if (a == L"--tracks-profile" && i + 1 < argc) g_tracks_profile = fs::absolute(argv[++i]);
        else if (a == L"--modes" && i + 1 < argc) {
            g_plan = read_plan(argv[++i]);
            g_settle = read_settle(argv[i]);
            g_settle_tracks = read_settle(argv[i], "#settle_tracks");
            g_tracks_pos = read_settle(argv[i], "#tracks_pos");
            g_vis_off = read_vis_off(argv[i]);
            g_vis_off_mode = read_vis_off_mode(argv[i]);
            std::ifstream pl{fs::path(argv[i])};
            for (std::string ln; std::getline(pl, ln);) {
                if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                if (ln.rfind("#about\t", 0) == 0) g_about.insert(widen(ln.substr(7)));
                if (ln.rfind("#virtual_time\t", 0) == 0) {
                    const std::vector<std::wstring> f = split_w(widen(ln), L'\t');
                    if (f.size() >= 3) g_virtual_ms[f[1]] = _wtoi(f[2].c_str());
                }
                if (ln.rfind("#virtual_time_tracks\t", 0) == 0) {
                    const std::vector<std::wstring> f = split_w(widen(ln), L'\t');
                    if (f.size() >= 4) g_virtual_tracks[f[1]] = {_wtoi(f[2].c_str()), _wtoi(f[3].c_str())};
                }
                if (ln.rfind("#clock\t", 0) == 0) {
                    const std::vector<std::wstring> f = split_w(widen(ln), L'\t');
                    int h = 0, mi = 0, s = 0, ms = 0;
                    if (f.size() >= 4 && swscanf_s(f[3].c_str(), L"%d:%d:%d.%d", &h, &mi, &s, &ms) == 4)
                        g_clock[f[1] + L"|" + f[2]] = ((h * 60 + mi) * 60 + s) * 1000 + ms;
                }
            }
        }
        else if (a == L"--list" && i + 1 < argc) {
            for (const std::wstring& s : read_list(argv[++i])) skins.push_back(fs::absolute(s));
        }
        else skins.push_back(fs::absolute(a));
    }
    if (!fs::exists(fb2k / L"portable_mode_enabled") || !fs::exists(fb2k / L"foobar2000.exe")) {
        fwprintf(stderr, L"%ls is not a portable foobar2000; refusing to touch it\n", fb2k.c_str());
        return 2;
    }
    if (!fs::is_directory(tmpl)) {
        fwprintf(stderr, L"no profile template %ls\n", tmpl.c_str());
        return 2;
    }
    std::error_code ec;
    fs::create_directories(out, ec);
    for (const auto& s : skins)
        if (!run_skin(fb2k, tmpl, s, out, wait_ms)) return 1;
    return 0;
}
