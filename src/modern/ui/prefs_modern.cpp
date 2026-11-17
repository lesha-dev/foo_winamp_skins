#include "common/stdafx.h"
#include "common/guids.h"
#include "common/prefs_simple.h"
#include "common/resource.h"
#include "modern/surface.h"
#include "modern/ui/modern_ui.h"

#include <foobar2000/SDK/coreDarkMode.h>

#include <commctrl.h>

// Display > Winamp Skins > Modern > Options (nothing yet); > Current Skin: About (the skin's own about page,
// as Winamp's), Options (not supported yet).
namespace wsz {
namespace {

class ModernPrefsInstance : public preferences_page_instance {
public:
    void create(HWND parent) {
        CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(IDD_PREFS_MODERN), parent, &s_dlgproc, reinterpret_cast<LPARAM>(this));
    }
    t_uint32 get_state() override { return preferences_state::dark_mode_supported; }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }
    void apply() override {}
    void reset() override {}

private:
    static constexpr int tab_count = 2;

    static INT_PTR CALLBACK s_dlgproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            auto* self = reinterpret_cast<ModernPrefsInstance*>(lp);
            self->m_wnd = wnd;
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
        }
        auto* self = reinterpret_cast<ModernPrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        service_ptr_t<ModernPrefsInstance> keep(self);
        const INT_PTR ret = self->dlgproc(msg, wp, lp);
        if (msg == WM_DESTROY) {
            SetWindowLongPtrW(wnd, DWLP_USER, 0);
            self->m_wnd = nullptr;
            for (HWND& t : self->m_tabs) t = nullptr;
        }
        return ret;
    }

    // Tab pages: child dialogs; the About page draws the skin.
    static INT_PTR CALLBACK s_tabproc(HWND wnd, UINT msg, WPARAM, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
            return FALSE;
        }
        auto* self = reinterpret_cast<ModernPrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self || msg != WM_DRAWITEM) return FALSE;
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (dis->CtlID != IDC_SKIN_ABOUT) return FALSE;
        self->draw_about(wnd, dis->hDC, dis->rcItem);
        return TRUE;
    }

    INT_PTR dlgproc(UINT msg, WPARAM, LPARAM lp) {
        switch (msg) {
        case WM_INITDIALOG:
            on_init();
            return TRUE;
        case WM_NOTIFY: {
            const auto* nm = reinterpret_cast<const NMHDR*>(lp);
            if (nm->idFrom == IDC_SKIN_TABS && nm->code == TCN_SELCHANGE)
                show_tab(static_cast<int>(SendDlgItemMessageW(m_wnd, IDC_SKIN_TABS, TCM_GETCURSEL, 0, 0)));
            return FALSE;
        }
        }
        return FALSE;
    }

    void on_init() {
        m_dark.AddDialogWithControls(m_wnd);
        HWND tabs = GetDlgItem(m_wnd, IDC_SKIN_TABS);
        const wchar_t* names[tab_count] = { L"About", L"Options" };
        const int ids[tab_count] = { IDD_PREFS_MODERN_ABOUT, IDD_PREFS_MODERN_SKIN_OPTIONS };
        for (int i = 0; i < tab_count; ++i) {
            TCITEMW item = {};
            item.mask = TCIF_TEXT;
            item.pszText = const_cast<wchar_t*>(names[i]);
            SendMessageW(tabs, TCM_INSERTITEMW, i, reinterpret_cast<LPARAM>(&item));
        }
        RECT area;
        GetWindowRect(tabs, &area);
        MapWindowPoints(nullptr, m_wnd, reinterpret_cast<POINT*>(&area), 2);
        SendMessageW(tabs, TCM_ADJUSTRECT, FALSE, reinterpret_cast<LPARAM>(&area));
        for (int i = 0; i < tab_count; ++i) {
            HWND t = CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(ids[i]), m_wnd, &s_tabproc, reinterpret_cast<LPARAM>(this));
            m_tabs[i] = t;
            if (!t) continue;
            SetWindowLongPtrW(t, GWL_EXSTYLE, GetWindowLongPtrW(t, GWL_EXSTYLE) | WS_EX_CONTROLPARENT);
            SetWindowPos(t, HWND_TOP, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOACTIVATE);
            m_dark.AddDialogWithControls(t);
            if (HWND about = GetDlgItem(t, IDC_SKIN_ABOUT)) { // Winamp's frame size, centered on the page
                RECT page, fr;
                GetClientRect(t, &page);
                GetWindowRect(about, &fr);
                const int fw = fr.right - fr.left, fh = fr.bottom - fr.top;
                SetWindowPos(about, nullptr, (page.right - fw) / 2, (page.bottom - fh) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        SendMessageW(tabs, TCM_SETCURSEL, s_last_tab, 0);
        show_tab(s_last_tab);
    }

    void show_tab(int index) {
        if (index < 0 || index >= tab_count) return;
        s_last_tab = index;
        for (int i = 0; i < tab_count; ++i)
            if (m_tabs[i]) ShowWindow(m_tabs[i], i == index ? SW_SHOWNA : SW_HIDE);
    }

    // The skin's skin.about.group (drawn as it is, over the page background where it's transparent), else
    // its <skininfo> text, as Winamp.
    void draw_about(HWND page, HDC dc, const RECT& rc) {
        HBRUSH bg = reinterpret_cast<HBRUSH>(SendMessageW(page, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(page)));
        if (!bg) bg = GetSysColorBrush(COLOR_BTNFACE);
        FillRect(dc, &rc, bg);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        modern::Surface s;
        if (modern_ui::render_about(w, h, s)) {
            LOGBRUSH lb = {};
            GetObjectW(bg, sizeof(lb), &lb);
            const COLORREF c = lb.lbColor;
            std::vector<uint32_t> px(size_t(s.width()) * s.height());
            for (size_t i = 0; i < px.size(); ++i) {
                const uint32_t p = s.data()[i]; // premultiplied
                const uint32_t ia = 255 - (p >> 24);
                const uint32_t r = std::min(255u, ((p >> 16) & 0xFF) + GetRValue(c) * ia / 255);
                const uint32_t g = std::min(255u, ((p >> 8) & 0xFF) + GetGValue(c) * ia / 255);
                const uint32_t b = std::min(255u, (p & 0xFF) + GetBValue(c) * ia / 255);
                px[i] = r << 16 | g << 8 | b;
            }
            BITMAPINFO bi = {};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = s.width();
            bi.bmiHeader.biHeight = -s.height();
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            SetDIBitsToDevice(dc, rc.left, rc.top, s.width(), s.height(), 0, 0, 0, s.height(), px.data(), &bi, DIB_RGB_COLORS);
            return;
        }
        std::wstring text = modern_ui::active() ? modern_ui::skin_info_text() : L"The modern interface isn't running.";
        if (text.empty()) return;
        for (size_t i = 0; (i = text.find(L'\n', i)) != std::wstring::npos; i += 2) text.insert(i, 1, L'\r');
        RECT r = rc;
        const int saved = SaveDC(dc);
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(page, WM_GETFONT, 0, 0)));
        SetBkMode(dc, TRANSPARENT);
        LOGBRUSH lb = {};
        GetObjectW(bg, sizeof(lb), &lb);
        const bool dark = GetRValue(lb.lbColor) * 3 + GetGValue(lb.lbColor) * 6 + GetBValue(lb.lbColor) < 128 * 10;
        SetTextColor(dc, dark ? RGB(222, 222, 222) : GetSysColor(COLOR_WINDOWTEXT));
        DrawTextW(dc, text.c_str(), -1, &r, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    static inline int s_last_tab = 0; // for this session

    HWND m_wnd = nullptr;
    HWND m_tabs[tab_count] = {};
    fb2k::CCoreDarkModeHooks m_dark;
};

class ModernOptionsPage : public preferences_page_v3 {
public:
    const char* get_name() override { return "Options"; }
    GUID get_guid() override { return guids::prefs_modern_page; }
    GUID get_parent_guid() override { return guids::prefs_modern_skins_page; }
    double get_sort_priority() override { return 0.0; }
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent, preferences_page_callback::ptr) override {
        return make_simple_prefs(IDD_PREFS_MODERN_GENERAL, parent);
    }
};

class CurrentSkinPage : public preferences_page_v3 {
public:
    const char* get_name() override { return "Current Skin"; }
    GUID get_guid() override { return guids::prefs_modern_skin_page; }
    GUID get_parent_guid() override { return guids::prefs_modern_skins_page; }
    double get_sort_priority() override { return 1.0; }
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent, preferences_page_callback::ptr) override {
        auto obj = fb2k::service_new<ModernPrefsInstance>();
        obj->create(parent);
        if (!obj->get_wnd()) throw exception_win32(GetLastError());
        return obj;
    }
};

preferences_page_factory_t<ModernOptionsPage> g_modern_options_page;
preferences_page_factory_t<CurrentSkinPage> g_current_skin_page;

} // namespace
} // namespace wsz
