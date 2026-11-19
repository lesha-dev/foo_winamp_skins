// Shared by the capture tools (winamp_capture, fb2k_capture): window capture to PNG and string helpers.
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

using Microsoft::WRL::ComPtr;

inline bool write_png(const std::vector<BYTE>& bgra, int w, int h, const std::wstring& path) {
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

// The pixels of a window (BGRA, alpha 255): PrintWindow (sees the window alone, even when overlapped); if that
// comes back blank (all black, not a layered window) and allow_screen, the screen pixels under the window rect,
// with the window raised first.
inline std::vector<BYTE> grab(HWND hwnd, const RECT& r, bool& from_screen, bool allow_screen = true) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    std::vector<BYTE> px(static_cast<size_t>(w > 0 ? w : 0) * (h > 0 ? h : 0) * 4);
    from_screen = false;
    if (px.empty()) return px;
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
    bool blank = true;
    if (PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)) {
        GdiFlush();
        memcpy(px.data(), bits, px.size());
        // a layered window's transparent pixels come back black, which is right (comparisons composite on black):
        // the screen there would show what's behind it
        blank = !(GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED);
        for (size_t i = 0; i < px.size() && blank; i += 4) blank = !(px[i] | px[i + 1] | px[i + 2]);
    }
    if (blank && allow_screen) {
        // on top first (not activated), so the screen shows this window and not one overlapping it
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        Sleep(300);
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
    return px;
}

// Copies src (sw x sh) into dst (dw x dh) at x, y, clipped.
inline void paste(std::vector<BYTE>& dst, int dw, int dh, const std::vector<BYTE>& src, int sw, int sh, int x, int y) {
    for (int row = 0; row < sh; ++row) {
        const int dy = y + row;
        if (dy < 0 || dy >= dh) continue;
        const int x0 = x < 0 ? -x : 0, x1 = x + sw > dw ? dw - x : sw;
        if (x1 > x0) memcpy(&dst[(static_cast<size_t>(dy) * dw + x + x0) * 4], &src[(static_cast<size_t>(row) * sw + x0) * 4], static_cast<size_t>(x1 - x0) * 4);
    }
}

// Captures a window to a PNG (see grab).
inline bool capture(HWND hwnd, const RECT& r, const std::wstring& path, bool& from_screen) {
    const std::vector<BYTE> px = grab(hwnd, r, from_screen);
    return !px.empty() && write_png(px, r.right - r.left, r.bottom - r.top, path);
}

// Media Library, Video and AVS (Winamp's own windows, or a skin's frame titled for them) are not tested: such a
// window is listed in windows.txt as "skipped", without a screenshot.
inline bool untested_window(const std::wstring& title) {
    for (const wchar_t* n : {L"Media Library", L"Winamp Library", L"Video", L"Winamp Video", L"AVS", L"Visualization"})
        if (_wcsicmp(title.c_str(), n) == 0) return true;
    return false;
}

inline std::wstring sanitize(std::wstring s) {
    for (auto& c : s)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    if (s.size() > 60) s.resize(60);
    return s;
}

inline std::string utf8(const std::wstring& s) {
    std::string r(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, r.data(), static_cast<int>(r.size()), nullptr, nullptr);
    if (!r.empty()) r.pop_back();
    return r;
}

inline std::wstring window_text(HWND h) {
    wchar_t buf[512] = {};
    GetWindowTextW(h, buf, 512);
    return buf;
}

inline std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// --- the click plan (modern_harness --modes; skintest adds classic skins' lines) ---------------------------
// "skin<TAB>container id<TAB>container name<TAB>layout<TAB>steps", steps "id|name|kind|x|y|target id|target
// name" joined by ";": from a fresh start, click (kind click), double-click (dblclick) or, unless the target
// window is open already, click to open it (open) in the window of that container, then capture the
// container's window in that layout. Lines starting with "#" are comments.
struct PlanStep {
    std::wstring id, name, kind, target, target_name;
    int x = 0, y = 0;
};
struct PlanEntry {
    std::wstring id, name, layout;
    std::vector<PlanStep> steps;
};

inline std::vector<std::wstring> split_w(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> f;
    size_t from = 0;
    for (size_t i; (i = s.find(sep, from)) != std::wstring::npos; from = i + 1) f.push_back(s.substr(from, i - from));
    f.push_back(s.substr(from));
    return f;
}

// by skin file stem
inline std::map<std::wstring, std::vector<PlanEntry>> read_plan(const std::wstring& path) {
    std::map<std::wstring, std::vector<PlanEntry>> plan;
    std::ifstream in(path, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::vector<std::wstring> f = split_w(widen(line), L'\t');
        if (f.size() < 5) continue;
        PlanEntry e{f[1], f[2], f[3], {}};
        for (const std::wstring& st : split_w(f[4], L';')) {
            const std::vector<std::wstring> p = split_w(st, L'|');
            if (p.size() < 5) continue;
            e.steps.push_back({p[0], p[1], p[2], p.size() > 5 ? p[5] : L"", p.size() > 6 ? p[6] : L"", _wtoi(p[3].c_str()), _wtoi(p[4].c_str())});
        }
        plan[f[0]].push_back(std::move(e));
    }
    return plan;
}

// A click (or double-click) posted to a window at window coordinates.
inline void post_click(HWND w, const PlanStep& s) {
    const LPARAM at = MAKELPARAM(s.x, s.y);
    PostMessageW(w, WM_MOUSEMOVE, 0, at);
    PostMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, at);
    PostMessageW(w, WM_LBUTTONUP, 0, at);
    if (s.kind == L"dblclick") {
        PostMessageW(w, WM_LBUTTONDBLCLK, MK_LBUTTON, at);
        PostMessageW(w, WM_LBUTTONUP, 0, at);
    }
}

// Makes the main window the foreground one, so it's drawn active (title bars) the same way on every run; a
// background process may not take the foreground, so this joins the current foreground thread's input first.
inline bool bring_to_front(HWND h) {
    for (int attempt = 0; attempt < 3 && GetForegroundWindow() != h; ++attempt) {
        const DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), me = GetCurrentThreadId();
        if (fg && fg != me) AttachThreadInput(me, fg, TRUE);
        if (attempt > 0) { // the foreground lock: a key event from this process lifts it
            keybd_event(VK_MENU, 0, 0, 0);
            keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        }
        SetForegroundWindow(h);
        BringWindowToTop(h);
        if (fg && fg != me) AttachThreadInput(me, fg, FALSE);
        for (int i = 0; i < 20 && GetForegroundWindow() != h; ++i) Sleep(50);
    }
    Sleep(100); // repaint
    return GetForegroundWindow() == h;
}

// Waits until the windows of process pid that pass is_ours look the same (rects and pixels) for quiet_ms, after
// at least min_ms; returns after max_ms anyway (an animation never settles). Real time; polls every 50 ms.
template <class F> void settle(DWORD pid, F is_ours, int min_ms, int quiet_ms, int max_ms) {
    struct Ctx {
        DWORD pid;
        F* is_ours;
        std::vector<HWND> out;
    } ctx{pid, &is_ours, {}};
    unsigned long long last = 0;
    ULONGLONG stable_since = 0;
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        const int t = int(now - start);
        if (t >= max_ms) return;
        ctx.out.clear();
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            if (p == c->pid && IsWindowVisible(h) && (*c->is_ours)(h)) c->out.push_back(h);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
        unsigned long long sig = 1469598103934665603ull;
        auto mix = [&](unsigned long long v) { sig = (sig ^ v) * 1099511628211ull; };
        for (HWND h : ctx.out) {
            RECT r;
            GetWindowRect(h, &r);
            mix(reinterpret_cast<uintptr_t>(h));
            mix((unsigned long long)(r.left & 0xffff) << 48 | (unsigned long long)(r.top & 0xffff) << 32 | (r.right & 0xffff) << 16 | (r.bottom & 0xffff));
            bool scr = false;
            const std::vector<BYTE> px = grab(h, r, scr, false);
            for (size_t i = 0; i < px.size(); i += 8) mix(*reinterpret_cast<const unsigned long long*>(&px[i]));
        }
        if (ctx.out.empty() || sig != last) stable_since = now;
        last = sig;
        if (t >= min_ms && int(now - stable_since) >= quiet_ms) return;
        Sleep(50);
    }
}
