#include "common/stdafx.h"
#include "common/config.h"
#include "common/cui_panels.h"
#include "common/guids.h"
#include "common/hosted_element.h"
#include "common/prefs_simple.h"
#include "common/resource.h"
#include "modern/surface.h"
#include "modern/ui/modern_ui.h"

#include <foobar2000/SDK/coreDarkMode.h>

#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <functional>

// Display > Winamp Skins > Modern (Default windows, Scale, Opacity); > Current Skin: the skin's own about page (as
// Winamp's), > Themes: its color themes (as Winamp's Color Themes tab), > Options: the skin's own options (Winamp's
// skin options menu) as a tree, as foobar2000's Advanced page.
namespace wsz {
namespace {

// Current Skin (IDD_PREFS_MODERN_ABOUT) and Themes (IDD_PREFS_MODERN_THEMES): nothing to apply; a theme is
// set at once, as in Winamp.
class ModernPrefsInstance : public preferences_page_instance {
public:
    explicit ModernPrefsInstance(int dialog) : m_dialog(dialog) {}
    void create(HWND parent) {
        CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(m_dialog), parent, &s_dlgproc, reinterpret_cast<LPARAM>(this));
    }
    t_uint32 get_state() override { return preferences_state::dark_mode_supported; }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }
    void apply() override {}
    void reset() override {}

private:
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
            if (GetDlgItem(wnd, IDC_SKIN_ABOUT)) {
                KillTimer(wnd, kAboutTimer);
                modern_ui::close_about();
            }
            SetWindowLongPtrW(wnd, DWLP_USER, 0);
            self->m_wnd = nullptr;
            if (self->m_bold) {
                DeleteObject(self->m_bold);
                self->m_bold = nullptr;
            }
        }
        return ret;
    }

    INT_PTR dlgproc(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_INITDIALOG:
            on_init();
            return TRUE;
        case WM_TIMER:
            if (wp != kAboutTimer) return FALSE;
            if (HWND about = GetDlgItem(m_wnd, IDC_SKIN_ABOUT)) InvalidateRect(about, nullptr, FALSE);
            return TRUE;
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (dis->CtlID == IDC_SKIN_ABOUT) draw_about(m_wnd, dis->hDC, dis->rcItem);
            else if (dis->CtlID == IDC_THEME_LIST) draw_theme(m_wnd, *dis);
            else return FALSE;
            return TRUE;
        }
        case WM_NOTIFY: {
            const auto* nm = reinterpret_cast<const NMHDR*>(lp);
            if (nm->idFrom == IDC_SKIN_OPTIONS_TREE && nm->code == NM_DBLCLK) { // a command option, double-clicked
                HWND tree = nm->hwndFrom;
                TVHITTESTINFO hit{};
                GetCursorPos(&hit.pt);
                ScreenToClient(tree, &hit.pt);
                HTREEITEM h = TreeView_HitTest(tree, &hit);
                if (!h || !(hit.flags & TVHT_ONITEMLABEL)) return FALSE;
                TVITEMW it{};
                it.mask = TVIF_PARAM | TVIF_STATE | TVIF_HANDLE;
                it.hItem = h;
                it.stateMask = TVIS_STATEIMAGEMASK;
                TreeView_GetItem(tree, &it);
                if (int(it.lParam) < 0 || (it.state & TVIS_STATEIMAGEMASK)) return FALSE; // a page, or a check box
                modern_ui::toggle_skin_option(int(it.lParam));
                PostMessageW(m_wnd, kRefreshOptions, 0, 0);
                SetWindowLongPtrW(m_wnd, DWLP_MSGRESULT, TRUE);
                return TRUE;
            }
            if (nm->idFrom != IDC_SKIN_OPTIONS_TREE || nm->code != TVN_ITEMCHANGEDW || m_filling) return FALSE;
            const auto* ch = reinterpret_cast<const NMTVITEMCHANGE*>(lp);
            if (!((ch->uStateNew ^ ch->uStateOld) & TVIS_STATEIMAGEMASK) || int(ch->lParam) < 0) return FALSE;
            modern_ui::toggle_skin_option(int(ch->lParam));
            PostMessageW(m_wnd, kRefreshOptions, 0, 0); // the skin may have changed others (its radio groups)
            return TRUE;
        }
        case kRefreshOptions:
            refresh_options();
            return TRUE;
        case WM_COMMAND: {
            const UINT id = LOWORD(wp), code = HIWORD(wp);
            if ((id == IDC_THEME_LIST && code == LBN_DBLCLK) || (id == IDC_SET_THEME && code == BN_CLICKED)) {
                set_theme();
                return TRUE;
            }
            return FALSE;
        }
        }
        return FALSE;
    }

    void on_init() {
        m_dark.AddDialogWithControls(m_wnd);
        if (HWND about = GetDlgItem(m_wnd, IDC_SKIN_ABOUT)) { // Winamp's frame size, centered on the page
            RECT page, fr;
            GetClientRect(m_wnd, &page);
            GetWindowRect(about, &fr);
            const int fw = fr.right - fr.left, fh = fr.bottom - fr.top;
            SetWindowPos(about, nullptr, (page.right - fw) / 2, (page.bottom - fh) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            // live, as Winamp's page: its scripts, fades and vis run while it shows (Simple_Skin_V5's texts)
            SetTimer(m_wnd, kAboutTimer, 30, nullptr);
        }
        if (GetDlgItem(m_wnd, IDC_THEME_LIST)) fill_themes();
        if (GetDlgItem(m_wnd, IDC_SKIN_OPTIONS_TEXT)) fill_options();
    }

    // Options: the skin's option pages and options, all expanded; a label instead when there are none.
    void fill_options() {
        HWND tree = GetDlgItem(m_wnd, IDC_SKIN_OPTIONS_TREE);
        const auto options = modern_ui::active() ? modern_ui::skin_options() : std::vector<modern_ui::SkinOption>();
        if (options.empty()) {
            SetDlgItemTextW(m_wnd, IDC_SKIN_OPTIONS_TEXT, modern_ui::active() ? L"Skin has no options." : L"No modern skin is running.");
            ShowWindow(tree, SW_HIDE);
            return;
        }
        ShowWindow(GetDlgItem(m_wnd, IDC_SKIN_OPTIONS_TEXT), SW_HIDE);
        m_filling = true;
        // check boxes set after creation, before any item (as the tree view's docs ask: from the template they can
        // come up unchecked)
        if (const LONG_PTR style = GetWindowLongPtrW(tree, GWL_STYLE); !(style & TVS_CHECKBOXES))
            SetWindowLongPtrW(tree, GWL_STYLE, style | TVS_CHECKBOXES);
        SendMessageW(tree, WM_SETREDRAW, FALSE, 0);
        TreeView_DeleteAllItems(tree);
        std::function<void(const std::vector<modern_ui::SkinOption>&, HTREEITEM)> add = [&](const auto& list, HTREEITEM parent) {
            for (const auto& o : list) {
                TVINSERTSTRUCTW ins{};
                ins.hParent = parent;
                ins.hInsertAfter = TVI_LAST;
                ins.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_STATE;
                ins.item.pszText = const_cast<wchar_t*>(o.name.c_str());
                ins.item.lParam = o.id;
                ins.item.stateMask = TVIS_STATEIMAGEMASK;
                // a page and a command option: no check box
                ins.item.state = INDEXTOSTATEIMAGEMASK(o.folder || o.command ? 0 : o.checked ? 2 : 1);
                HTREEITEM h = reinterpret_cast<HTREEITEM>(SendMessageW(tree, TVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&ins)));
                if (!h) continue;
                // with TVS_CHECKBOXES an inserted item gets an unticked box whatever state it asked for: set after
                TreeView_SetItemState(tree, h, ins.item.state, TVIS_STATEIMAGEMASK);
                if (o.folder) {
                    add(o.children, h);
                    TreeView_Expand(tree, h, TVE_EXPAND);
                }
            }
        };
        add(options, TVI_ROOT);
        TreeView_SelectSetFirstVisible(tree, TreeView_GetRoot(tree));
        SendMessageW(tree, WM_SETREDRAW, TRUE, 0);
        ShowWindow(tree, SW_SHOW);
        m_filling = false;
    }

    // The check boxes as the skin has them now (after a toggle its scripts may have changed others)
    void refresh_options() {
        HWND tree = GetDlgItem(m_wnd, IDC_SKIN_OPTIONS_TREE);
        if (!tree || !IsWindowVisible(tree)) return;
        std::vector<int> state; // by id
        std::function<void(const std::vector<modern_ui::SkinOption>&)> collect = [&](const auto& list) {
            for (const auto& o : list) {
                if (o.folder) collect(o.children);
                else if (o.id >= 0) {
                    if (int(state.size()) <= o.id) state.resize(o.id + 1, 0);
                    state[o.id] = o.checked ? 2 : 1;
                }
            }
        };
        collect(modern_ui::skin_options());
        m_filling = true;
        std::function<void(HTREEITEM)> walk = [&](HTREEITEM h) {
            for (; h; h = TreeView_GetNextSibling(tree, h)) {
                TVITEMW it{};
                it.mask = TVIF_PARAM | TVIF_HANDLE;
                it.hItem = h;
                TreeView_GetItem(tree, &it);
                const int id = int(it.lParam);
                const bool box = (TreeView_GetItemState(tree, h, TVIS_STATEIMAGEMASK) & TVIS_STATEIMAGEMASK) != 0;
                if (box && id >= 0 && id < int(state.size()) && state[id])
                    TreeView_SetItemState(tree, h, INDEXTOSTATEIMAGEMASK(state[id]), TVIS_STATEIMAGEMASK);
                walk(TreeView_GetChild(tree, h));
            }
        };
        walk(TreeView_GetRoot(tree));
        m_filling = false;
    }

    // Winamp's Color Themes tab: the skin's themes, sorted; the active one selected and in bold.
    void fill_themes() {
        HWND list = GetDlgItem(m_wnd, IDC_THEME_LIST);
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
        const auto themes = modern_ui::color_themes(m_current_theme);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (const auto& t : themes) SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
        const LRESULT cur = SendMessageW(list, LB_FINDSTRINGEXACT, WPARAM(-1), reinterpret_cast<LPARAM>(m_current_theme.c_str()));
        SendMessageW(list, LB_SETCURSEL, cur == LB_ERR ? WPARAM(-1) : WPARAM(cur), 0);
        EnableWindow(list, !themes.empty());
        EnableWindow(GetDlgItem(m_wnd, IDC_SET_THEME), !themes.empty());
    }

    void set_theme() {
        HWND list = GetDlgItem(m_wnd, IDC_THEME_LIST);
        const LRESULT sel = SendMessageW(list, LB_GETCURSEL, 0, 0);
        if (sel == LB_ERR) return;
        const LRESULT len = SendMessageW(list, LB_GETTEXTLEN, WPARAM(sel), 0);
        if (len <= 0) return;
        std::wstring id(size_t(len), L'\0');
        SendMessageW(list, LB_GETTEXT, WPARAM(sel), reinterpret_cast<LPARAM>(id.data()));
        modern_ui::set_color_theme(id);
        m_current_theme = id;
        InvalidateRect(list, nullptr, FALSE);
    }

    // The skin's skin.about.group (opaque: black where it's transparent, as Winamp's window hosting it), else
    // its <skininfo> text, as Winamp.
    void draw_about(HWND page, HDC dc, const RECT& rc) {
        HBRUSH bg = reinterpret_cast<HBRUSH>(SendMessageW(page, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(page)));
        if (!bg) bg = GetSysColorBrush(COLOR_BTNFACE);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        modern::Surface s;
        const bool group = modern_ui::render_about(w, h, s);
        if (!group) FillRect(dc, &rc, bg); // the group covers it all (opaque): no flicker each repaint
        if (group) {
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
        std::wstring text = modern_ui::active() ? modern_ui::skin_info_text() : L"No modern skin is running.";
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

    int m_dialog;
    HWND m_wnd = nullptr;
    std::wstring m_current_theme;
    HFONT m_bold = nullptr;
    static constexpr UINT_PTR kAboutTimer = 1; // repaints the live about page
    static constexpr UINT kRefreshOptions = WM_APP + 1;
    bool m_filling = false; // Options: our own check box changes
    fb2k::CCoreDarkModeHooks m_dark;
};

// Modern's Scale: whether the skin's windows share one scale (config::modern_scale_link, Winamp's "Link all windows
// in all skins") and that scale, 50% to 300% (Winamp's slider goes from 10%), snapping to the window menu's steps.
// Applied at once, as Winamp's.
class ScaleControls {
public:
    void init(HWND wnd) {
        m_wnd = wnd;
        HWND s = GetDlgItem(m_wnd, IDC_SCALE_SLIDER);
        SendMessageW(s, TBM_SETRANGE, FALSE, MAKELPARAM(min_pct, max_pct));
        SendMessageW(s, TBM_SETLINESIZE, 0, 5);
        SendMessageW(s, TBM_SETPAGESIZE, 0, 25);
        for (int st : steps) SendMessageW(s, TBM_SETTIC, 0, st);
        refresh();
    }
    void reset() {
        modern_ui::set_scale_link(true);
        modern_ui::set_linked_scale(1.0);
        refresh();
    }
    // The dialog's messages for the controls; true when handled.
    bool handle(UINT msg, WPARAM wp, LPARAM lp) {
        if (!m_wnd) return false;
        if (msg == WM_COMMAND && LOWORD(wp) == IDC_SCALE_LINK && HIWORD(wp) == BN_CLICKED) {
            modern_ui::set_scale_link(IsDlgButtonChecked(m_wnd, IDC_SCALE_LINK) == BST_CHECKED);
            refresh();
            return true;
        }
        if (msg == WM_HSCROLL && reinterpret_cast<HWND>(lp) == GetDlgItem(m_wnd, IDC_SCALE_SLIDER)) {
            on_slide(LOWORD(wp));
            return true;
        }
        return false;
    }

private:
    static constexpr int min_pct = 50, max_pct = 300, snap = 4;
    static constexpr int steps[] = {50, 75, 100, 125, 150, 200, 250, 300}; // the window menu's Scaling

    void refresh() {
        const bool linked = config::modern_scale_link.get();
        CheckDlgButton(m_wnd, IDC_SCALE_LINK, linked ? BST_CHECKED : BST_UNCHECKED);
        const int pct = int(std::lround(config::modern_scale.get() / 10.0));
        SendDlgItemMessageW(m_wnd, IDC_SCALE_SLIDER, TBM_SETPOS, TRUE, std::clamp(pct, min_pct, max_pct));
        show_value(pct);
        for (int id : {IDC_SCALE_SLIDER, IDC_SCALE_MIN, IDC_SCALE_MAX, IDC_SCALE_VALUE}) EnableWindow(GetDlgItem(m_wnd, id), linked);
    }

    void show_value(int pct) { SetDlgItemTextW(m_wnd, IDC_SCALE_VALUE, (std::to_wstring(pct) + L"%").c_str()); }

    // Dragged near a step, the thumb lands on it; the keys and clicks on the track move by 5% / 25% as they are.
    void on_slide(WORD code) {
        HWND s = GetDlgItem(m_wnd, IDC_SCALE_SLIDER);
        int pct = int(SendMessageW(s, TBM_GETPOS, 0, 0));
        if (code == TB_THUMBTRACK || code == TB_THUMBPOSITION) {
            for (int st : steps)
                if (std::abs(pct - st) <= snap) pct = st;
            SendMessageW(s, TBM_SETPOS, TRUE, pct);
        }
        show_value(pct);
        if (pct * 10 != config::modern_scale.get()) modern_ui::set_linked_scale(pct / 100.0);
    }

    HWND m_wnd = nullptr;
};

// Modern's Opacity: as Scale, whether the skin's windows share one opacity (config::modern_opacity_link, Winamp's
// "Link all windows in all skins") and that opacity, 10% to 100% (the window menu's steps, which a drag snaps to).
class OpacityControls {
public:
    void init(HWND wnd) {
        m_wnd = wnd;
        HWND s = GetDlgItem(m_wnd, IDC_OPACITY_SLIDER);
        SendMessageW(s, TBM_SETRANGE, FALSE, MAKELPARAM(min_pct, max_pct));
        SendMessageW(s, TBM_SETLINESIZE, 0, 1);
        SendMessageW(s, TBM_SETPAGESIZE, 0, 10);
        for (int st = min_pct; st <= max_pct; st += 10) SendMessageW(s, TBM_SETTIC, 0, st);
        refresh();
    }
    void reset() {
        modern_ui::set_opacity_link(true);
        modern_ui::set_linked_opacity(100);
        refresh();
    }
    bool handle(UINT msg, WPARAM wp, LPARAM lp) {
        if (!m_wnd) return false;
        if (msg == WM_COMMAND && LOWORD(wp) == IDC_OPACITY_LINK && HIWORD(wp) == BN_CLICKED) {
            modern_ui::set_opacity_link(IsDlgButtonChecked(m_wnd, IDC_OPACITY_LINK) == BST_CHECKED);
            refresh();
            return true;
        }
        if (msg == WM_HSCROLL && reinterpret_cast<HWND>(lp) == GetDlgItem(m_wnd, IDC_OPACITY_SLIDER)) {
            on_slide(LOWORD(wp));
            return true;
        }
        return false;
    }

private:
    static constexpr int min_pct = 10, max_pct = 100, snap = 2;

    void refresh() {
        const bool linked = config::modern_opacity_link.get();
        CheckDlgButton(m_wnd, IDC_OPACITY_LINK, linked ? BST_CHECKED : BST_UNCHECKED);
        const int pct = std::clamp(int(config::modern_opacity.get()), min_pct, max_pct);
        SendDlgItemMessageW(m_wnd, IDC_OPACITY_SLIDER, TBM_SETPOS, TRUE, pct);
        show_value(pct);
        for (int id : {IDC_OPACITY_SLIDER, IDC_OPACITY_MIN, IDC_OPACITY_MAX, IDC_OPACITY_VALUE}) EnableWindow(GetDlgItem(m_wnd, id), linked);
    }

    void show_value(int pct) { SetDlgItemTextW(m_wnd, IDC_OPACITY_VALUE, (std::to_wstring(pct) + L"%").c_str()); }

    void on_slide(WORD code) {
        HWND s = GetDlgItem(m_wnd, IDC_OPACITY_SLIDER);
        int pct = int(SendMessageW(s, TBM_GETPOS, 0, 0));
        if (code == TB_THUMBTRACK || code == TB_THUMBPOSITION) {
            const int st = (pct + 5) / 10 * 10;
            if (std::abs(pct - st) <= snap) pct = st;
            SendMessageW(s, TBM_SETPOS, TRUE, pct);
        }
        show_value(pct);
        if (pct != config::modern_opacity.get()) modern_ui::set_linked_opacity(pct);
    }

    HWND m_wnd = nullptr;
};

// Modern (IDD_PREFS_MODERN_GENERAL): Default windows, what opens for Winamp's own Media Library, Video
// and AVS windows and what the skin's album art shows (config::modern_window_*): any Default UI element or
// Columns UI panel, or nothing; Scale
// (ScaleControls), Opacity (OpacityControls).
class OptionsInstance : public preferences_page_instance {
public:
    explicit OptionsInstance(preferences_page_callback::ptr cb) : m_cb(std::move(cb)) {}
    void create(HWND parent) {
        CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(IDD_PREFS_MODERN_GENERAL), parent, &s_dlgproc, reinterpret_cast<LPARAM>(this));
    }
    t_uint32 get_state() override {
        t_uint32 s = preferences_state::dark_mode_supported | preferences_state::resettable;
        for (const auto& slot : slots())
            if (chosen(slot) != slot.cfg->get().c_str()) s |= preferences_state::changed;
        return s;
    }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }
    void apply() override {
        bool art = false, windows = false;
        for (const auto& slot : slots()) {
            const pfc::string8 v = chosen(slot);
            if (v != slot.cfg->get().c_str()) (slot.cfg == &config::modern_window_albumart ? art : windows) = true;
            *slot.cfg = v.c_str();
        }
        if (art) modern_ui::album_art_changed();
        if (windows) modern_ui::window_elements_changed();
        m_cb->on_state_changed();
    }
    void reset() override {
        for (const auto& slot : slots()) select(slot, slot.def);
        m_scale.reset();
        m_opacity.reset();
        modern_ui::set_alt_fonts(false, true);
        show_alt_fonts();
        config::modern_tooltip_style = 0;
        show_tooltip_style();
        m_cb->on_state_changed();
    }

private:
    struct Slot {
        int id;
        const char* which; // modern_ui::window_element's name
        cfg_string* cfg;
        const char* def;   // the setting's default
    };
    static const std::vector<Slot>& slots() {
        static const std::vector<Slot> s = {{IDC_WINDOW_LIBRARY, "library", &config::modern_window_library, "default"},
                                            {IDC_WINDOW_VIDEO, "video", &config::modern_window_video, ""},
                                            {IDC_WINDOW_VIS, "vis", &config::modern_window_vis, "default"},
                                            {IDC_WINDOW_ALBUMART, "albumart", &config::modern_window_albumart, "default"},
                                            {IDC_WINDOW_PLAYLISTS, "playlists", &config::modern_window_playlists, "default"}};
        return s;
    }
    struct Item {
        GUID guid;
        std::wstring label;
    };

    static INT_PTR CALLBACK s_dlgproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            auto* self = reinterpret_cast<OptionsInstance*>(lp);
            self->m_wnd = wnd;
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
            self->on_init();
            return TRUE;
        }
        auto* self = reinterpret_cast<OptionsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        if (self->m_scale.handle(msg, wp, lp)) return TRUE;
        if (self->m_opacity.handle(msg, wp, lp)) return TRUE;
        if (msg == WM_COMMAND && HIWORD(wp) == BN_CLICKED && (LOWORD(wp) == IDC_ALT_FONTS || LOWORD(wp) == IDC_ALT_FONTS_7BIT)) {
            self->apply_alt_fonts();
            return TRUE;
        }
        if (msg == WM_COMMAND && HIWORD(wp) == CBN_SELCHANGE && LOWORD(wp) == IDC_TOOLTIP_STYLE) {
            config::modern_tooltip_style = int(SendDlgItemMessageW(wnd, IDC_TOOLTIP_STYLE, CB_GETCURSEL, 0, 0)) == 1 ? 1 : 0;
            return TRUE;
        }
        if (msg == WM_COMMAND && HIWORD(wp) == CBN_SELCHANGE) {
            self->m_cb->on_state_changed();
            return TRUE;
        }
        if (msg == WM_DESTROY) {
            SetWindowLongPtrW(wnd, DWLP_USER, 0);
            self->m_wnd = nullptr;
        }
        return FALSE;
    }

    void on_init() {
        // "(none)", then every element and panel as "<UI> - <name>", whatever its kind
        m_items.push_back({pfc::guid_null, L"(none)"});
        std::vector<Item> found;
        for (const auto& e : list_elements()) found.push_back({e.guid, L"Default UI - " + wide(e.name)});
        for (const auto& p : cui::list_panels()) found.push_back({p.guid, L"Columns UI - " + wide(p.name)});
        std::stable_sort(found.begin(), found.end(), [](const Item& a, const Item& b) { return _wcsicmp(a.label.c_str(), b.label.c_str()) < 0; });
        m_items.insert(m_items.end(), found.begin(), found.end());
        for (const auto& slot : slots()) {
            HWND combo = GetDlgItem(m_wnd, slot.id);
            for (size_t i = 0; i < m_items.size(); ++i) {
                const LRESULT at = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(m_items[i].label.c_str()));
                if (at >= 0) SendMessageW(combo, CB_SETITEMDATA, WPARAM(at), LPARAM(i));
            }
            select(slot, slot.cfg->get().c_str());
        }
        m_scale.init(m_wnd);
        m_opacity.init(m_wnd);
        show_alt_fonts();
        // Tooltips style: applied at once, as the alternate fonts (Preferences > Display > Winamp Skins' "Show
        // tooltips" still turns them all off)
        for (const wchar_t* s : {L"Skin", L"System"}) SendDlgItemMessageW(m_wnd, IDC_TOOLTIP_STYLE, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        show_tooltip_style();
        m_dark.AddDialogWithControls(m_wnd);
    }

    void show_tooltip_style() { SendDlgItemMessageW(m_wnd, IDC_TOOLTIP_STYLE, CB_SETCURSEL, config::modern_tooltip_style.get() == 1 ? 1 : 0, 0); }

    // Alternate fonts: applied at once, as Winamp's Fonts tab.
    void show_alt_fonts() {
        CheckDlgButton(m_wnd, IDC_ALT_FONTS, config::modern_alt_fonts.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_ALT_FONTS_7BIT, config::modern_alt_fonts_keep_7bit.get() ? BST_CHECKED : BST_UNCHECKED);
        EnableWindow(GetDlgItem(m_wnd, IDC_ALT_FONTS_7BIT), config::modern_alt_fonts.get());
    }
    void apply_alt_fonts() {
        modern_ui::set_alt_fonts(IsDlgButtonChecked(m_wnd, IDC_ALT_FONTS) == BST_CHECKED, IsDlgButtonChecked(m_wnd, IDC_ALT_FONTS_7BIT) == BST_CHECKED);
        show_alt_fonts();
    }

    static std::wstring wide(const char* s) { return pfc::stringcvt::string_wide_from_utf8(s).get_ptr(); }

    // A setting's value shown: "default" as the element it stands for; a missing component as none.
    void select(const Slot& slot, const pfc::string8& value) {
        GUID g = pfc::guid_null;
        if (value == "default") g = modern_ui::window_default(slot.which);
        else if (!value.is_empty()) g = pfc::GUID_from_text(value.c_str());
        HWND combo = GetDlgItem(m_wnd, slot.id);
        const LRESULT n = SendMessageW(combo, CB_GETCOUNT, 0, 0);
        WPARAM pick = 0;
        for (LRESULT i = 0; i < n; ++i)
            if (m_items[size_t(SendMessageW(combo, CB_GETITEMDATA, WPARAM(i), 0))].guid == g) {
                pick = WPARAM(i);
                break;
            }
        SendMessageW(combo, CB_SETCURSEL, pick, 0);
    }

    // The value for the selection: "" for none, "default" for the default's element, else its GUID.
    pfc::string8 chosen(const Slot& slot) const {
        if (!m_wnd) return slot.cfg->get();
        HWND combo = GetDlgItem(m_wnd, slot.id);
        const LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        if (sel < 0) return slot.cfg->get();
        const GUID g = m_items[size_t(SendMessageW(combo, CB_GETITEMDATA, WPARAM(sel), 0))].guid;
        if (g == pfc::guid_null) return "";
        if (g == modern_ui::window_default(slot.which)) return "default";
        return pfc::print_guid(g).get_ptr();
    }

    preferences_page_callback::ptr m_cb;
    HWND m_wnd = nullptr;
    std::vector<Item> m_items;
    ScaleControls m_scale;
    OpacityControls m_opacity;
    fb2k::CCoreDarkModeHooks m_dark;
};

template <const GUID& Guid, const GUID& Parent, int Dialog>
class ModernPage : public preferences_page_v3 {
public:
    ModernPage(const char* name, double priority, bool simple) : m_name(name), m_priority(priority), m_simple(simple) {}
    const char* get_name() override { return m_name; }
    GUID get_guid() override { return Guid; }
    GUID get_parent_guid() override { return Parent; }
    double get_sort_priority() override { return m_priority; }
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent, preferences_page_callback::ptr) override {
        if (m_simple) return make_simple_prefs(Dialog, parent);
        auto obj = fb2k::service_new<ModernPrefsInstance>(Dialog);
        obj->create(parent);
        if (!obj->get_wnd()) throw exception_win32(GetLastError());
        return obj;
    }

private:
    const char* m_name;
    double m_priority;
    bool m_simple;
};

class OptionsPage : public ModernPage<guids::prefs_modern_skins_page, guids::prefs_page, IDD_PREFS_MODERN_GENERAL> {
public:
    OptionsPage() : ModernPage("Modern", 2.0, true) {}
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent, preferences_page_callback::ptr cb) override {
        auto obj = fb2k::service_new<OptionsInstance>(cb);
        obj->create(parent);
        if (!obj->get_wnd()) throw exception_win32(GetLastError());
        return obj;
    }
};
class CurrentSkinPage : public ModernPage<guids::prefs_modern_skin_page, guids::prefs_modern_skins_page, IDD_PREFS_MODERN_ABOUT> {
public:
    CurrentSkinPage() : ModernPage("Current Skin", 1.0, false) {}
};
class ThemesPage : public ModernPage<guids::prefs_modern_themes_page, guids::prefs_modern_skin_page, IDD_PREFS_MODERN_THEMES> {
public:
    ThemesPage() : ModernPage("Themes", 0.0, false) {}
};
class SkinOptionsPage : public ModernPage<guids::prefs_modern_skin_options_page, guids::prefs_modern_skin_page, IDD_PREFS_MODERN_SKIN_OPTIONS> {
public:
    SkinOptionsPage() : ModernPage("Options", 1.0, false) {}
};

preferences_page_factory_t<OptionsPage> g_options_page;
preferences_page_factory_t<CurrentSkinPage> g_current_skin_page;
preferences_page_factory_t<ThemesPage> g_themes_page;
preferences_page_factory_t<SkinOptionsPage> g_skin_options_page;

} // namespace
} // namespace wsz
