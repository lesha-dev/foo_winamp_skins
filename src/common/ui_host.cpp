#include "common/stdafx.h"
#include "common/ui_host.h"
#include "common/config.h"
#include "common/guids.h"
#include "common/skins_folder.h"
#include "common/version.h"
#include "classic/main_window.h"
#include "modern/ui/modern_ui.h"

namespace wsz {
namespace {

constexpr wchar_t host_class[] = L"foo_winamp_skins_app";

class WinampSkinsUI;
WinampSkinsUI* g_host = nullptr;

class WinampSkinsUI : public user_interface_v2 {
public:
    const char* get_name() override { return COMPONENT_NAME; }
    GUID get_guid() override { return guids::ui_module; }

    fb2k::hwnd_t init(HookProc_t hook) override {
        g_host = this;
        m_hook = hook;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &s_wndproc;
        wc.hInstance = core_api::get_my_instance();
        wc.lpszClassName = host_class;
        wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc);
        // Never shown: the engines' windows are the ones on screen.
        m_wnd = CreateWindowExW(0, host_class, L"foobar2000", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, core_api::get_my_instance(), this);
        if (!m_wnd) throw exception_win32(GetLastError());
        start(config::modern_engine.get());
        return m_wnd;
    }

    void shutdown() override {
        stop();
        if (m_wnd) DestroyWindow(m_wnd);
        m_wnd = nullptr;
        g_host = nullptr;
    }

    void activate() override {
        if (m_classic) {
            HWND wnd = m_classic->hwnd();
            if (!wnd) return;
            ShowWindow(wnd, IsIconic(wnd) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(wnd);
        } else {
            modern_ui::activate();
        }
    }

    void hide() override {
        if (m_classic) {
            if (HWND wnd = m_classic->hwnd()) ShowWindow(wnd, SW_MINIMIZE);
        } else {
            modern_ui::hide();
        }
    }

    bool is_visible() override {
        if (!m_classic) return modern_ui::is_visible();
        HWND wnd = m_classic->hwnd();
        return wnd && IsWindowVisible(wnd) && !IsIconic(wnd);
    }

    void override_statusbar_text(const char*) override {}
    void revert_statusbar_text() override {}
    void show_now_playing() override {}
    bool query_capability(const GUID&) override { return false; }

    bool modern() const { return !m_classic; }

    // The other engine in place of the running one; its skin is the one saved for it.
    void switch_engine(bool modern) {
        if (modern == this->modern()) return;
        stop();
        config::modern_engine = modern;
        start(modern);
    }

private:
    void start(bool modern) {
        if (modern) {
            modern_ui::start(m_hook);
            return;
        }
        m_classic = std::make_unique<MainWindow>();
        HWND wnd = m_classic->create(m_hook);
        ShowWindow(wnd, SW_SHOWNORMAL);
        UpdateWindow(wnd);
    }

    void stop() {
        if (m_classic) {
            m_classic->destroy();
            m_classic.reset();
        } else {
            modern_ui::stop();
        }
    }

    static LRESULT CALLBACK s_wndproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) SetWindowLongPtrW(wnd, GWLP_USERDATA, LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self = reinterpret_cast<WinampSkinsUI*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (self) {
            LRESULT r = 0;
            if (self->m_hook && self->m_hook(wnd, msg, wp, lp, &r)) return r;
        }
        if (msg == WM_CLOSE) {
            standard_commands::main_exit();
            return 0;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    HookProc_t m_hook = nullptr;
    HWND m_wnd = nullptr;
    std::unique_ptr<MainWindow> m_classic; // the classic engine, while it runs; else the modern one
};

user_interface_factory<WinampSkinsUI> g_ui_factory;

pfc::string8 utf8(const std::wstring& s) { return pfc::stringcvt::string_utf8_from_wide(s.c_str()).get_ptr(); }

} // namespace

namespace ui_host {

bool active() { return g_host != nullptr; }

std::wstring skin_path() {
    const bool modern = g_host ? g_host->modern() : config::modern_engine.get();
    return modern ? modern_ui::skin_path() : std::wstring(pfc::stringcvt::string_wide_from_utf8(config::skin_path.get()).get_ptr());
}

void select_skin(const std::wstring& path, bool interactive) {
    const bool running_modern = g_host ? g_host->modern() : config::modern_engine.get();
    const bool modern = path.empty() ? running_modern : skins_folder::kind_of(path) == skins_folder::Kind::modern;
    if (!g_host) { // remembered for our user interface's start
        if (modern) modern_ui::set_skin(path);
        else config::skin_path = utf8(path);
        config::modern_engine = modern;
        return;
    }
    if (modern != running_modern) {
        // saved for the engine, which loads it as it starts
        if (modern) modern_ui::set_skin(path);
        else config::skin_path = utf8(path);
        g_host->switch_engine(modern);
        return;
    }
    if (modern) {
        modern_ui::set_skin(path);
    } else if (MainWindow* w = MainWindow::instance()) {
        if (path.empty()) w->unload_skin();
        else w->load_skin(utf8(path), interactive);
    }
}

} // namespace ui_host
} // namespace wsz
