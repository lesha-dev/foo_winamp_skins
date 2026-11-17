#include "common/stdafx.h"
#include "common/guids.h"
#include "common/prefs_simple.h"
#include "common/resource.h"
#include "modern/surface.h"
#include "modern/ui/modern_ui.h"

#include <foobar2000/SDK/coreDarkMode.h>

#include <commctrl.h>

// Display > Winamp Skins > Modern > Options (nothing yet); > Current Skin: About (the skin's own about page,
// as Winamp's), Themes (its color themes, as Winamp's Color Themes tab), Options (not supported yet).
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
    static constexpr int tab_count = 3;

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
            if (self->m_bold) {
                DeleteObject(self->m_bold);
                self->m_bold = nullptr;
            }
            for (HWND& t : self->m_tabs) t = nullptr;
        }
        return ret;
    }

    // Tab pages: child dialogs; the About page draws the skin, the Themes page switches color themes.
    static INT_PTR CALLBACK s_tabproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
            return FALSE;
        }
        auto* self = reinterpret_cast<ModernPrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        if (msg == WM_DRAWITEM) {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (dis->CtlID == IDC_SKIN_ABOUT) self->draw_about(wnd, dis->hDC, dis->rcItem);
            else if (dis->CtlID == IDC_THEME_LIST) self->draw_theme(wnd, *dis);
            else return FALSE;
            return TRUE;
        }
        if (msg == WM_COMMAND) {
            const UINT id = LOWORD(wp), code = HIWORD(wp);
            if ((id == IDC_THEME_LIST && code == LBN_DBLCLK) || (id == IDC_SET_THEME && code == BN_CLICKED)) {
                self->set_theme(wnd);
                return TRUE;
            }
        }
        return FALSE;
    }

    // Winamp's Color Themes tab: the skin's themes, sorted; the active one selected. Applied at once.
    void fill_themes(HWND page) {
        HWND list = GetDlgItem(page, IDC_THEME_LIST);
        HFONT font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
        if (!m_bold && font) {
            LOGFONTW lf{};
            GetObjectW(font, sizeof(lf), &lf);
            lf.lfWeight = FW_BOLD;
            m_bold = CreateFontIndirectW(&lf);
        }
        { // owner-drawn rows: as tall as the font's
            HDC dc = GetDC(list);
            HGDIOBJ old = SelectObject(dc, m_bold ? m_bold : font);
            TEXTMETRICW tm{};
            GetTextMetricsW(dc, &tm);
            SelectObject(dc, old);
            ReleaseDC(list, dc);
            SendMessageW(list, LB_SETITEMHEIGHT, 0, tm.tmHeight + 2);
        }
        std::wstring& current = m_current_theme;
        const auto themes = modern_ui::color_themes(current);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (const auto& t : themes) SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
        const LRESULT cur = SendMessageW(list, LB_FINDSTRINGEXACT, WPARAM(-1), reinterpret_cast<LPARAM>(current.c_str()));
        SendMessageW(list, LB_SETCURSEL, cur == LB_ERR ? WPARAM(-1) : WPARAM(cur), 0);
        EnableWindow(list, !themes.empty());
        EnableWindow(GetDlgItem(page, IDC_SET_THEME), !themes.empty());
    }

    void set_theme(HWND page) {
        HWND list = GetDlgItem(page, IDC_THEME_LIST);
        const LRESULT sel = SendMessageW(list, LB_GETCURSEL, 0, 0);
        if (sel == LB_ERR) return;
        const LRESULT len = SendMessageW(list, LB_GETTEXTLEN, WPARAM(sel), 0);
        if (len <= 0) return;
        std::wstring id(size_t(len), L'\0');
        SendMessageW(list, LB_GETTEXT, WPARAM(sel), reinterpret_cast<LPARAM>(id.data()));
        modern_ui::set_color_theme(id);
        m_current_theme = id;
        InvalidateRect(list, nullptr, FALSE);
        if (m_tabs[0]) InvalidateRect(GetDlgItem(m_tabs[0], IDC_SKIN_ABOUT), nullptr, FALSE); // drawn in the new colors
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
        const wchar_t* names[tab_count] = { L"About", L"Themes", L"Options" };
        const int ids[tab_count] = { IDD_PREFS_MODERN_ABOUT, IDD_PREFS_MODERN_THEMES, IDD_PREFS_MODERN_SKIN_OPTIONS };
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
            if (GetDlgItem(t, IDC_THEME_LIST)) fill_themes(t);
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
    // A theme row: the active theme in bold. Colors as the page's lists (dark mode aware).
    void draw_theme(HWND page, const DRAWITEMSTRUCT& dis) {
        if (dis.itemID == UINT(-1)) return;
        HWND list = dis.hwndItem;
        const LRESULT len = SendMessageW(list, LB_GETTEXTLEN, dis.itemID, 0);
        std::wstring text(size_t(std::max<LRESULT>(len, 0)), L'\0');
        if (len > 0) SendMessageW(list, LB_GETTEXT, dis.itemID, reinterpret_cast<LPARAM>(text.data()));
        HDC dc = dis.hDC;
        const int saved = SaveDC(dc);
        HBRUSH bg = reinterpret_cast<HBRUSH>(SendMessageW(page, WM_CTLCOLORLISTBOX, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(list)));
        const COLORREF fg = GetTextColor(dc); // set by the WM_CTLCOLORLISTBOX answer
        const bool sel = (dis.itemState & ODS_SELECTED) != 0;
        FillRect(dc, &dis.rcItem, sel ? GetSysColorBrush(COLOR_HIGHLIGHT) : bg ? bg : GetSysColorBrush(COLOR_WINDOW));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, sel ? GetSysColor(COLOR_HIGHLIGHTTEXT) : fg);
        const bool active = _wcsicmp(text.c_str(), m_current_theme.c_str()) == 0;
        SelectObject(dc, active && m_bold ? m_bold : reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0)));
        RECT r = dis.rcItem;
        r.left += 2;
        DrawTextW(dc, text.c_str(), -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        RestoreDC(dc, saved);
        if (dis.itemState & ODS_FOCUS) DrawFocusRect(dc, &dis.rcItem);
    }

    HWND m_tabs[tab_count] = {};
    std::wstring m_current_theme;
    HFONT m_bold = nullptr;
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
