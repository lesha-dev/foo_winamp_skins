// Development tool (not shipped): runs a portable Winamp once per skin and saves every visible
// top-level window of its process as a PNG, for side-by-side comparison with modern_harness.
//
//   winamp_capture.exe <winamp_dir> <out_dir> [--wait secs] [--list file] [--modes plan.txt] [--close-running] [skin.wal ...]
//
// <winamp_dir> must be a portable copy (paths.ini with inidir=<winamp_dir>\Settings). On first use
// the current Settings folder is saved as Settings.clean; before each skin Settings is restored
// from it, so every skin starts with its defaults; the Settings found at the start are put back at the
// end. A running Winamp is waited for (single instance), or closed with --close-running. Output: <out_dir>\<skin>\NN_<title>_WxH.png and
// windows.txt (first line "#workarea<TAB>l,t,r,b": the primary work area, which skin scripts read as the
// viewport; then one line per window: index, class, title, rect, ex-style, child texts). A skin that
// declares skin.about.group also gets about_WxH.png: that group as Preferences > Skins > Modern Skins >
// Current skin shows it.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

static bool write_png(const std::vector<BYTE>& bgra, int w, int h, const std::wstring& path) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(f->CreateStream(&st)) || FAILED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    if (FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache))) return false;
    if (FAILED(enc->CreateNewFrame(&fr, nullptr)) || FAILED(fr->Initialize(nullptr))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    fr->SetSize(static_cast<UINT>(w), static_cast<UINT>(h));
    if (FAILED(fr->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) return false;
    if (FAILED(fr->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 4), static_cast<UINT>(bgra.size()), const_cast<BYTE*>(bgra.data())))) return false;
    return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

// Captures a window: PrintWindow first (sees the window alone, even when overlapped); if that comes
// back blank, the screen pixels under the window rect.
static bool capture(HWND hwnd, const RECT& r, const std::wstring& path, bool& from_screen) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return false;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    std::vector<BYTE> px(static_cast<size_t>(w) * h * 4);
    from_screen = false;
    bool blank = true;
    if (PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)) {
        GdiFlush();
        memcpy(px.data(), bits, px.size());
        for (size_t i = 0; i < px.size() && blank; i += 4) blank = !(px[i] | px[i + 1] | px[i + 2]);
    }
    if (blank) {
        BitBlt(dc, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
        GdiFlush();
        memcpy(px.data(), bits, px.size());
        from_screen = true;
    }
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255; // GDI leaves alpha undefined
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return write_png(px, w, h, path);
}

static std::wstring sanitize(std::wstring s) {
    for (auto& c : s)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    if (s.size() > 60) s.resize(60);
    return s;
}

static std::string utf8(const std::wstring& s) {
    std::string r(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, r.data(), static_cast<int>(r.size()), nullptr, nullptr);
    if (!r.empty()) r.pop_back();
    return r;
}

static std::wstring window_text(HWND h) {
    wchar_t buf[512] = {};
    GetWindowTextW(h, buf, 512);
    return buf;
}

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

struct Found { HWND hwnd; RECT rect; };

// Any winamp.exe running (the user's, or ours still shutting down). Winamp is single-instance: a second
// one hands its start-up to the running one and quits, which would leave nothing to capture.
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
            return true;
        }
    }
    fwprintf(stderr, L"Winamp still running: stopped\n");
    return false;
}

static std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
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

// --modes: modern_harness --modes' plan, "skin<TAB>container id<TAB>container name<TAB>from<TAB>to<TAB>
// click|dblclick<TAB>x<TAB>y". Each entry: a fresh Winamp, the click posted to that window, then that window
// captured in its new layout as M<n>_<title>_<layout>_WxH.png, listed in modes.txt ("id<TAB>layout<TAB>png").
struct ModeClick {
    std::wstring id, name, to;
    bool dbl = false;
    int x = 0, y = 0;
};
static std::map<std::wstring, std::vector<ModeClick>> g_plan; // by skin file stem

// Winamp's start-up prompts that would block it (e.g. ml_pmp asking whether a removable drive is a portable
// player): answered No.
static void dismiss_prompts(DWORD pid) {
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    for (const auto& f : wins) {
        wchar_t cls[64] = {};
        GetClassNameW(f.hwnd, cls, 64);
        if (wcscmp(cls, L"#32770") != 0 || window_text(f.hwnd) != L"Winamp Portable Music Player Support") continue;
        if (HWND no = GetDlgItem(f.hwnd, IDNO)) SendMessageW(no, BM_CLICK, 0, 0);
        else PostMessageW(f.hwnd, WM_CLOSE, 0, 0);
    }
    if (!wins.empty()) Sleep(300);
}

// Settings restored, the skin selected, Winamp started and given wait_ms to show its windows.
static bool launch(const fs::path& winamp, const fs::path& skin_src, int wait_ms, PROCESS_INFORMATION& pi) {
    if (!wait_for_no_winamp()) return false;
    const fs::path settings = winamp / L"Settings", clean = winamp / L"Settings.clean";
    std::error_code ec;
    fs::remove_all(settings, ec);
    fs::copy(clean, settings, fs::copy_options::recursive, ec);
    if (ec) { fwprintf(stderr, L"%ls: can't restore Settings\n", skin_src.filename().c_str()); return false; }
    const fs::path skin_dst = winamp / L"Skins" / skin_src.filename();
    if (!fs::equivalent(skin_src, skin_dst, ec)) fs::copy_file(skin_src, skin_dst, fs::copy_options::overwrite_existing, ec);
    if (!set_skin(settings / L"Winamp.ini", skin_src.filename().wstring())) {
        fwprintf(stderr, L"%ls: can't edit Winamp.ini\n", skin_src.filename().c_str());
        return false;
    }
    std::wstring cmd = L"\"" + (winamp / L"winamp.exe").wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    pi = {};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, winamp.c_str(), &si, &pi)) {
        fwprintf(stderr, L"%ls: can't start Winamp\n", skin_src.filename().c_str());
        return false;
    }
    WaitForInputIdle(pi.hProcess, 10000);
    Sleep(static_cast<DWORD>(wait_ms));
    dismiss_prompts(pi.dwProcessId);
    return true;
}

static void quit(PROCESS_INFORMATION& pi) {
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

// The skin window of a container: the main one is titled with Winamp's version, the others with their name.
static HWND find_window(DWORD pid, const ModeClick& m) {
    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pid, &wins};
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
    for (const auto& f : wins) {
        wchar_t cls[64] = {};
        GetClassNameW(f.hwnd, cls, 64);
        if (wcscmp(cls, L"BaseWindow_RootWnd") != 0) continue;
        const std::wstring title = window_text(f.hwnd);
        if (_wcsicmp(m.id.c_str(), L"main") == 0 ? title.rfind(L"Winamp", 0) == 0 : title == m.name) return f.hwnd;
    }
    return nullptr;
}

static void run_modes(const fs::path& winamp, const fs::path& skin_src, const fs::path& out, int wait_ms) {
    const auto it = g_plan.find(skin_src.stem().wstring());
    if (it == g_plan.end()) return;
    std::ofstream log(out / L"modes.txt", std::ios::binary | std::ios::trunc);
    int n = 0;
    for (const auto& m : it->second) {
        PROCESS_INFORMATION pi;
        if (!launch(winamp, skin_src, wait_ms, pi)) return;
        if (HWND w = find_window(pi.dwProcessId, m)) {
            const LPARAM at = MAKELPARAM(m.x, m.y);
            PostMessageW(w, WM_MOUSEMOVE, 0, at);
            PostMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, at);
            PostMessageW(w, WM_LBUTTONUP, 0, at);
            if (m.dbl) {
                PostMessageW(w, WM_LBUTTONDBLCLK, MK_LBUTTON, at);
                PostMessageW(w, WM_LBUTTONUP, 0, at);
            }
            Sleep(1500);
            if (HWND now = find_window(pi.dwProcessId, m)) {
                RECT r;
                GetWindowRect(now, &r);
                const std::wstring title = window_text(now);
                wchar_t name[200];
                swprintf(name, 200, L"M%d_%ls_%ls_%ldx%ld.png", n, sanitize(title).c_str(), sanitize(m.to).c_str(), r.right - r.left, r.bottom - r.top);
                bool from_screen = false;
                if (capture(now, r, (out / name).wstring(), from_screen))
                    log << utf8(m.id) << '\t' << utf8(m.to) << '\t' << utf8(name) << "\r\n";
                ++n;
            }
        } else {
            fwprintf(stderr, L"%ls: no window for %ls\n", skin_src.filename().c_str(), m.name.c_str());
        }
        quit(pi);
    }
    printf("%s: %d modes\n", utf8(skin_src.filename().wstring()).c_str(), n);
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

static bool run_skin(const fs::path& winamp, const fs::path& skin_src, const fs::path& out_root, int wait_ms) {
    if (!wait_for_no_winamp()) return false;
    const fs::path settings = winamp / L"Settings", clean = winamp / L"Settings.clean";
    std::error_code ec;
    fs::remove_all(settings, ec);
    fs::copy(clean, settings, fs::copy_options::recursive, ec);
    if (ec) { fwprintf(stderr, L"%ls: can't restore Settings\n", skin_src.filename().c_str()); return true; }

    const fs::path skin_dst = winamp / L"Skins" / skin_src.filename();
    if (!fs::equivalent(skin_src, skin_dst, ec)) fs::copy_file(skin_src, skin_dst, fs::copy_options::overwrite_existing, ec);
    if (!set_skin(settings / L"Winamp.ini", skin_src.filename().wstring())) {
        fwprintf(stderr, L"%ls: can't edit Winamp.ini\n", skin_src.filename().c_str());
        return true;
    }

    const fs::path out = out_root / skin_src.stem();
    fs::create_directories(out, ec);

    std::wstring cmd = L"\"" + (winamp / L"winamp.exe").wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, winamp.c_str(), &si, &pi)) {
        fwprintf(stderr, L"%ls: can't start Winamp\n", skin_src.filename().c_str());
        return true;
    }
    WaitForInputIdle(pi.hProcess, 10000);
    Sleep(static_cast<DWORD>(wait_ms));
    dismiss_prompts(pi.dwProcessId);

    std::vector<Found> wins;
    std::pair<DWORD, std::vector<Found>*> ctx{pi.dwProcessId, &wins};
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
        if (f.path().extension() == L".png" || f.path().filename() == L"modes.txt") fs::remove(f.path(), ec);
    std::ofstream log(out / L"windows.txt", std::ios::binary | std::ios::trunc);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    char wa_line[96];
    snprintf(wa_line, sizeof wa_line, "#workarea\t%ld,%ld,%ld,%ld\r\n", wa.left, wa.top, wa.right, wa.bottom);
    log << wa_line;
    int n = 0;
    for (const auto& f : wins) {
        wchar_t cls[256] = {};
        GetClassNameW(f.hwnd, cls, 256);
        const std::wstring title = window_text(f.hwnd);
        const int w = f.rect.right - f.rect.left, h = f.rect.bottom - f.rect.top;
        wchar_t name[160];
        swprintf(name, 160, L"%02d_%ls_%dx%d.png", n, sanitize(title.empty() ? cls : title).c_str(), w, h);
        bool from_screen = false;
        const bool ok = capture(f.hwnd, f.rect, (out / name).wstring(), from_screen);
        std::wstring children;
        EnumChildWindows(f.hwnd, child_text_proc, reinterpret_cast<LPARAM>(&children));
        char line[1024];
        snprintf(line, sizeof line, "%02d\t%s\t%s\t%ld,%ld %dx%d\tex=%08lx\t%s%s\t%s\r\n", n, utf8(cls).c_str(), utf8(title).c_str(),
                 f.rect.left, f.rect.top, w, h, static_cast<unsigned long>(GetWindowLongW(f.hwnd, GWL_EXSTYLE)),
                 ok ? "saved" : "failed", from_screen ? " (screen)" : "", utf8(children).c_str());
        log << line;
        ++n;
    }
    printf("%s: %d windows\n", utf8(skin_src.filename().wstring()).c_str(), n);
    capture_about(pi.dwProcessId, out);

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    run_modes(winamp, skin_src, out, wait_ms);
    return true;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        fwprintf(stderr, L"usage: winamp_capture <winamp_dir> <out_dir> [--wait secs] [--list file] [--modes plan.txt] [--close-running] [skin.wal ...]\n");
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const fs::path winamp = argv[1], out = argv[2];
    int wait_ms = 4000;
    std::vector<fs::path> skins;
    for (int i = 3; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--wait" && i + 1 < argc) {
            wait_ms = static_cast<int>(_wtof(argv[++i]) * 1000);
        } else if (a == L"--modes" && i + 1 < argc) {
            std::ifstream l{fs::path(argv[++i])};
            for (std::string s; std::getline(l, s);) {
                if (!s.empty() && s.back() == '\r') s.pop_back();
                std::vector<std::wstring> f;
                size_t from = 0;
                for (size_t tab; (tab = s.find('\t', from)) != std::string::npos; from = tab + 1) f.push_back(widen(s.substr(from, tab - from)));
                f.push_back(widen(s.substr(from)));
                if (f.size() < 8) continue;
                g_plan[f[0]].push_back({f[1], f[2], f[4], f[5] == L"dblclick", _wtoi(f[6].c_str()), _wtoi(f[7].c_str())});
            }
        } else if (a == L"--close-running") {
            g_close_running = true;
        } else if (a == L"--list" && i + 1 < argc) {
            std::wifstream l{fs::path(argv[++i])};
            for (std::wstring s; std::getline(l, s);) {
                while (!s.empty() && (s.back() == L'\r' || s.back() == L' ')) s.pop_back();
                if (!s.empty()) skins.emplace_back(s);
            }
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
    fs::remove_all(kept, ec);
    fs::copy(winamp / L"Settings", kept, fs::copy_options::recursive, ec);
    if (ec) { fwprintf(stderr, L"can't save Settings.before-capture\n"); return 1; }
    if (!fs::exists(winamp / L"Settings.clean")) {
        fs::copy(winamp / L"Settings", winamp / L"Settings.clean", fs::copy_options::recursive, ec);
        if (ec) { fwprintf(stderr, L"can't save Settings.clean\n"); return 1; }
        printf("saved current Settings as Settings.clean\n");
    }
    fs::create_directories(out, ec);
    for (const auto& s : skins)
        if (!run_skin(winamp, fs::absolute(s), out, wait_ms)) break;
    // Leave the last skin's state out of the user's next normal run: the Settings found at the start.
    fs::remove_all(winamp / L"Settings", ec);
    fs::copy(kept, winamp / L"Settings", fs::copy_options::recursive, ec);
    if (!ec) fs::remove_all(kept, ec);
    return 0;
}
