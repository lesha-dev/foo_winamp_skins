#include "common/stdafx.h"
#include "common/config.h"
#include "common/guids.h"
#include "classic/main_renderer.h"
#include "classic/main_window.h"
#include "common/player.h"
#include "common/resource.h"
#include "common/skins_folder.h"
#include "common/version.h"
#include "modern/skin_data.h"
#include "modern/ui/modern_ui.h"

#include <foobar2000/SDK/coreDarkMode.h>

#include <commctrl.h>
#include <shellapi.h>

namespace wsz {
namespace {

std::wstring wide(const char* s) { return pfc::stringcvt::string_wide_from_utf8(s).get_ptr(); }
pfc::string8 utf8(const std::wstring& s) { return pfc::stringcvt::string_utf8_from_wide(s.c_str()).get_ptr(); }

// Edit controls need CRLF line breaks.
pfc::string8 to_crlf(const char* s) {
    pfc::string8 out;
    for (; *s; ++s) {
        if (*s == '\r') { if (s[1] == '\n') ++s; out << "\r\n"; }
        else if (*s == '\n') out << "\r\n";
        else out.add_char(*s);
    }
    return out;
}

std::wstring file_title(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.resize(dot);
    return name;
}

int CALLBACK font_found(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) {
    *reinterpret_cast<bool*>(lp) = true;
    return 0;
}

bool font_installed(const wchar_t* face) {
    LOGFONTW lf = {};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(dc, &lf, &font_found, reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}

// Windows' own icon font: Segoe Fluent Icons (Windows 11), Segoe MDL2 Assets (Windows 10).
const wchar_t* icon_font_face() {
    for (const wchar_t* face : { L"Segoe Fluent Icons", L"Segoe MDL2 Assets" })
        if (font_installed(face)) return face;
    return nullptr;
}

struct FolderButton {
    int id;
    const wchar_t* glyph;  // in the icon font
    const wchar_t* symbol; // in Segoe UI Symbol (Windows 7); null = shell folder icon
    const wchar_t* text;   // last resort
    const wchar_t* tip;
};

const FolderButton folder_buttons[] = {
    { IDC_BROWSE_FOLDER, L"\xE712", L"\x2026", L"...", L"Choose skins folder" },
    { IDC_OPEN_FOLDER, L"\xE8B7", nullptr, L"Open", L"Open skins folder in Explorer" },
    { IDC_REFRESH, L"\xE72C", L"\x21BB", L"R", L"Refresh skin list" },
};

// Skin selection is edited here and only takes effect on Apply. Two tabs, one per user interface:
// classic (.wsz) and modern (.wal) skins, each with its own folder.
class PrefsInstance : public preferences_page_instance {
    using Kind = skins_folder::Kind;

    struct Tab {
        explicit Tab(Kind k) : kind(k) {}
        Kind kind;
        HWND wnd = nullptr;
        std::vector<skins_folder::Entry> skins;
        std::wstring pending; // skin path applied on Apply; empty = no skin
        std::wstring folder;  // skins folder applied on Apply
        // classic preview: the main window drawn from the skin
        std::unique_ptr<Skin> classic;
        Canvas canvas;
        // modern preview: the skin's own screenshot (<skininfo><screenshot>)
        modern::BitmapRef shot;
    };

public:
    explicit PrefsInstance(preferences_page_callback::ptr callback) : m_callback(callback) {}

    // Separate from the constructor: the dialog proc takes references, which must not happen before
    // the object is owned by a service_ptr.
    void create(HWND parent) {
        CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(IDD_PREFS), parent, &s_dlgproc, reinterpret_cast<LPARAM>(this));
    }

    t_uint32 get_state() override {
        t_uint32 s = preferences_state::dark_mode_supported;
        if (has_changed()) s |= preferences_state::changed;
        return s;
    }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }

    void apply() override {
        Tab& c = m_tabs[0];
        config::random_skin = random_checked();
        config::random_skin_on_play = random_on_play();
        for (Tab& t : m_tabs)
            if (folder_changed(t)) skins_folder::set_path(t.kind, t.folder);
        if (_wcsicmp(c.pending.c_str(), wide(config::skin_path.get()).c_str()) != 0) {
            MainWindow* w = MainWindow::instance();
            if (c.pending.empty()) {
                if (w) w->unload_skin();
                else config::skin_path = "";
            } else {
                if (w) w->load_skin(utf8(c.pending), true);
                else config::skin_path = utf8(c.pending);
            }
        }
        const Tab& m = m_tabs[1];
        if (_wcsicmp(m.pending.c_str(), modern_ui::skin_path().c_str()) != 0) modern_ui::set_skin(m.pending);
        changed();
    }

    void reset() override {}

private:
    static INT_PTR CALLBACK s_dlgproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            auto* self = reinterpret_cast<PrefsInstance*>(lp);
            self->m_wnd = wnd;
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
        }
        auto* self = reinterpret_cast<PrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        // Modal dialogs spawned from handlers can destroy the page under us; stay alive until we return.
        service_ptr_t<PrefsInstance> keep(self);
        const INT_PTR ret = self->dlgproc(msg, wp, lp);
        if (msg == WM_DESTROY) {
            SetWindowLongPtrW(wnd, DWLP_USER, 0);
            self->m_wnd = nullptr;
            for (Tab& t : self->m_tabs) t.wnd = nullptr;
            if (self->m_icon_font) { DeleteObject(self->m_icon_font); self->m_icon_font = nullptr; }
            if (self->m_folder_icon) { DestroyIcon(self->m_folder_icon); self->m_folder_icon = nullptr; }
        }
        return ret;
    }

    // Tab pages: child dialogs of the page, their messages handled here too.
    static INT_PTR CALLBACK s_tabproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
            return FALSE;
        }
        auto* self = reinterpret_cast<PrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        for (Tab& t : self->m_tabs)
            if (t.wnd == wnd) {
                service_ptr_t<PrefsInstance> keep(self);
                return self->tabproc(t, msg, wp, lp);
            }
        return FALSE;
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

    INT_PTR tabproc(Tab& t, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_COMMAND:
            on_command(t, LOWORD(wp), HIWORD(wp));
            return TRUE;
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (dis->CtlID != IDC_PREVIEW) return FALSE;
            draw_preview(t, dis->hDC, dis->rcItem);
            return TRUE;
        }
        }
        return FALSE;
    }

    void on_init() {
        m_dark.AddDialogWithControls(m_wnd);
        HWND tabs = GetDlgItem(m_wnd, IDC_SKIN_TABS);
        const wchar_t* names[] = { L"Classic", L"Modern" };
        for (int i = 0; i < 2; ++i) {
            TCITEMW item = {};
            item.mask = TCIF_TEXT;
            item.pszText = const_cast<wchar_t*>(names[i]);
            SendMessageW(tabs, TCM_INSERTITEMW, i, reinterpret_cast<LPARAM>(&item));
        }
        RECT area;
        GetWindowRect(tabs, &area);
        MapWindowPoints(nullptr, m_wnd, reinterpret_cast<POINT*>(&area), 2);
        SendMessageW(tabs, TCM_ADJUSTRECT, FALSE, reinterpret_cast<LPARAM>(&area));
        init_icon_font();

        m_tabs[0].pending = wide(config::skin_path.get());
        m_tabs[1].pending = modern_ui::skin_path();
        const int ids[] = { IDD_PREFS_CLASSIC_SKINS, IDD_PREFS_MODERN_SKINS };
        for (int i = 0; i < 2; ++i) {
            Tab& t = m_tabs[i];
            t.folder = skins_folder::path(t.kind);
            t.wnd = CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(ids[i]), m_wnd, &s_tabproc, reinterpret_cast<LPARAM>(this));
            if (!t.wnd) continue;
            SetWindowLongPtrW(t.wnd, GWL_EXSTYLE, GetWindowLongPtrW(t.wnd, GWL_EXSTYLE) | WS_EX_CONTROLPARENT);
            SetWindowPos(t.wnd, HWND_TOP, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOACTIVATE);
            m_dark.AddDialogWithControls(t.wnd);
            uSetDlgItemText(t.wnd, IDC_FOLDER, utf8(t.folder));
            init_folder_buttons(t);
            refresh_list(t, true);
            load_preview(t);
        }
        HWND c = m_tabs[0].wnd;
        CheckDlgButton(c, IDC_RANDOM_SKIN, config::random_skin.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(c, IDC_RANDOM_STARTUP, IDC_RANDOM_PLAY, config::random_skin_on_play.get() ? IDC_RANDOM_PLAY : IDC_RANDOM_STARTUP);
        update_random_enabled();
        // The tab last looked at, else the running interface's.
        if (s_last_tab < 0) s_last_tab = modern_ui::active() ? 1 : 0;
        SendMessageW(tabs, TCM_SETCURSEL, s_last_tab, 0);
        show_tab(s_last_tab);
    }

    void show_tab(int index) {
        if (index < 0 || index > 1) return;
        s_last_tab = index;
        for (int i = 0; i < 2; ++i)
            if (m_tabs[i].wnd) ShowWindow(m_tabs[i].wnd, i == index ? SW_SHOWNA : SW_HIDE);
    }

    void on_command(Tab& t, UINT id, UINT code) {
        switch (id) {
        case IDC_SKIN_LIST:
            if (code == LBN_SELCHANGE) {
                const int sel = static_cast<int>(SendDlgItemMessageW(t.wnd, IDC_SKIN_LIST, LB_GETCURSEL, 0, 0));
                const size_t idx = static_cast<size_t>(sel);
                if (sel >= 0 && idx < t.skins.size()) select_pending(t, t.skins[idx].path);
            }
            break;
        case IDC_BROWSE_FOLDER:
            if (code == BN_CLICKED) {
                std::wstring dir;
                if (skins_folder::browse(m_wnd, t.folder, dir)) {
                    t.folder = dir;
                    uSetDlgItemText(t.wnd, IDC_FOLDER, utf8(t.folder));
                    refresh_list(t);
                    changed();
                }
            }
            break;
        case IDC_OPEN_FOLDER:
            if (code == BN_CLICKED) skins_folder::open_in_explorer(t.folder);
            break;
        case IDC_REFRESH:
            if (code == BN_CLICKED) refresh_list(t);
            break;
        case IDC_SET_FALLBACK:
            if (code == BN_CLICKED && !m_pending.empty()) {
                m_fallback = is_fallback(m_pending) ? std::wstring() : m_pending;
                refresh_list(true);
                load_preview();
                changed();
            }
            break;
        case IDC_RANDOM_SKIN:
            if (code == BN_CLICKED) { update_random_enabled(); changed(); }
            break;
        case IDC_RANDOM_STARTUP:
        case IDC_RANDOM_PLAY:
            if (code == BN_CLICKED) changed();
            break;
        }
    }

    void init_icon_font() {
        m_icon_face = icon_font_face();
        m_fluent = m_icon_face != nullptr;
        if (!m_icon_face && font_installed(L"Segoe UI Symbol")) m_icon_face = L"Segoe UI Symbol";
    }

    void init_folder_buttons(Tab& t) {
        if (m_icon_face && !m_icon_font) {
            RECT rc;
            GetClientRect(GetDlgItem(t.wnd, IDC_REFRESH), &rc);
            LOGFONTW lf = {};
            lf.lfHeight = -std::max(8L, (rc.bottom - rc.top) * (m_fluent ? 9 : 11) / 16);
            lf.lfCharSet = DEFAULT_CHARSET;
            lf.lfQuality = CLEARTYPE_QUALITY;
            wcsncpy_s(lf.lfFaceName, m_icon_face, _TRUNCATE);
            m_icon_font = CreateFontIndirectW(&lf);
        }
        HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, t.wnd, nullptr, core_api::get_my_instance(), nullptr);
        if (tip) m_dark.AddCtrlAuto(tip);
        if (tip) {
            SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, 360);
            SendMessageW(tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = m_wnd;
            ti.uId = reinterpret_cast<UINT_PTR>(GetDlgItem(m_wnd, IDC_FALLBACK_HELP));
            ti.lpszText = const_cast<wchar_t*>(
                L"The fallback skin stands in for the parts other skins don't provide, as Winamp's own built-in "
                L"skin does in Winamp.\n\n"
                L"When the selected skin lacks a bitmap (an equalizer, a playlist editor, a titlebar, buttons...), "
                L"that part is drawn from the fallback skin instead.");
            SendMessageW(tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        }
        for (const auto& b : folder_buttons) {
            HWND btn = GetDlgItem(t.wnd, b.id);
            const wchar_t* text = m_icon_font ? (m_fluent ? b.glyph : b.symbol) : b.text;
            if (!text) {
                // Windows 7: the shell's own small folder icon.
                SHSTOCKICONINFO sii = {};
                sii.cbSize = sizeof(sii);
                if (!m_folder_icon && SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON | SHGSI_SMALLICON, &sii))) m_folder_icon = sii.hIcon;
                if (m_folder_icon) {
                    SetWindowLongPtrW(btn, GWL_STYLE, GetWindowLongPtrW(btn, GWL_STYLE) | BS_ICON);
                    SendMessageW(btn, BM_SETIMAGE, IMAGE_ICON, reinterpret_cast<LPARAM>(m_folder_icon));
                    SetWindowTextW(btn, L"");
                } else {
                    SetWindowTextW(btn, b.text);
                }
            } else {
                if (m_icon_font) SendMessageW(btn, WM_SETFONT, reinterpret_cast<WPARAM>(m_icon_font), FALSE);
                SetWindowTextW(btn, text);
            }
            if (!tip) continue;
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = t.wnd;
            ti.uId = reinterpret_cast<UINT_PTR>(btn);
            ti.lpszText = const_cast<wchar_t*>(b.tip);
            SendMessageW(tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        }
    }

    // `keep`: leave a selected skin that isn't in the folder selected (page opening).
    void refresh_list(Tab& t, bool keep = false) {
        t.skins = skins_folder::list(t.kind, t.folder);
        HWND list = GetDlgItem(t.wnd, IDC_SKIN_LIST);
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        const LRESULT top = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        int sel = -1;
        for (size_t i = 0; i < t.skins.size(); ++i) {
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.skins[i].name.c_str()));
            if (!t.pending.empty() && _wcsicmp(t.skins[i].path.c_str(), t.pending.c_str()) == 0) sel = static_cast<int>(i);
        }
        SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(sel), 0);
        if (keep && top > 0) SendMessageW(list, LB_SETTOPINDEX, static_cast<WPARAM>(top), 0);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, nullptr, TRUE);
        // The selected skin is gone (deleted, or another folder): select none.
        if (sel < 0 && !t.pending.empty() && !keep) select_pending(t, {});
    }

    void select_pending(Tab& t, const std::wstring& path) {
        t.pending = path;
        load_preview(t);
        changed();
    }

    void load_preview(Tab& t) {
        t.classic.reset();
        t.shot = {};
        pfc::string8 info;
        if (t.pending.empty()) {
            info = "No skin selected.";
        } else if (t.kind == Kind::classic) {
            try {
                t.classic = Skin::load(utf8(t.pending));
                info = t.classic->readme().c_str();
                if (!t.classic->warnings().empty()) info << (info.is_empty() ? "[" : "\n\n[") << t.classic->warnings().size() << " warning(s), see console after applying]";
            } catch (const std::exception& e) {
                info = pfc::format("Cannot load skin:\n", e.what());
            }
            if (t.classic) {
                MainState st;
                st.active = true;
                st.volume = player::db_to_slider(playback_control::get()->get_volume());
                st.marquee = utf8(file_title(t.pending)).get_ptr();
                t.canvas.resize(MainWindow::base_width, MainWindow::base_height);
                render_main(t.canvas, *t.classic, st);
            }
        } else {
            try {
                const auto skin = modern::SkinData::load(t.pending);
                info = modern_info(skin->info());
                if (!skin->info().screenshot.empty()) t.shot = skin->bitmap(skin->info().screenshot);
            } catch (const std::exception& e) {
                info = pfc::format("Cannot load skin:\n", e.what());
            }
        }
        uSetDlgItemText(t.wnd, IDC_SKIN_INFO, to_crlf(info));
        InvalidateRect(GetDlgItem(t.wnd, IDC_PREVIEW), nullptr, FALSE);
    }

    // skin.xml's <skininfo>: name, version, author, e-mail, homepage, comment.
    static pfc::string8 modern_info(const modern::SkinInfo& i) {
        pfc::string8 out;
        auto line = [&](const std::string& s, const char* prefix = "") {
            if (s.empty()) return;
            if (!out.is_empty()) out << "\n";
            out << prefix << s.c_str();
        };
        line(i.version.empty() ? i.name : i.name + " " + i.version);
        line(i.author, "by ");
        line(i.email);
        line(i.homepage);
        if (!i.comment.empty()) out << (out.is_empty() ? "" : "\n\n") << i.comment.c_str();
        return out;
    }

    void draw_preview(Tab& t, HDC dc, const RECT& rc) {
        // Page background (dark mode aware: the dialog answers WM_CTLCOLORDLG), seen around and through the skin's shape.
        HBRUSH bg = reinterpret_cast<HBRUSH>(SendMessageW(t.wnd, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(t.wnd)));
        if (!bg) bg = GetSysColorBrush(COLOR_BTNFACE);
        FillRect(dc, &rc, bg);
        if (t.kind == Kind::modern) {
            if (t.shot) draw_shot(t.shot, dc, rc, bg);
            else draw_centered_text(dc, rc, t.pending.empty() ? L"" : L"No screenshot in this skin");
            return;
        }
        if (!t.classic) return;
        const int bw = MainWindow::base_width, bh = MainWindow::base_height;
        const RECT dst = fit(rc, bw, bh);
        const int w = dst.right - dst.left, h = dst.bottom - dst.top;
        // The skin's region.txt shapes the real main window: mask the preview the same way.
        HRGN shape = nullptr;
        auto& regions = t.classic->regions();
        if (auto it = regions.find("normal"); it != regions.end()) {
            std::vector<POINT> points;
            std::vector<INT> counts;
            for (auto& poly : it->second) {
                for (auto pt : poly.points) points.push_back({ dst.left + pt.x * w / bw, dst.top + pt.y * h / bh });
                counts.push_back(static_cast<INT>(poly.points.size()));
            }
            shape = CreatePolyPolygonRgn(points.data(), counts.data(), static_cast<int>(counts.size()), WINDING);
        }
        const int saved = SaveDC(dc);
        if (shape) SelectClipRgn(dc, shape); // inside the preview control anyway
        t.canvas.present(dc, dst);
        RestoreDC(dc, saved);
        if (shape) DeleteObject(shape);
    }

    // Largest integer scale that fits; shrink smoothly if even 1x doesn't.
    static RECT fit(const RECT& rc, int bw, int bh) {
        const int aw = rc.right - rc.left, ah = rc.bottom - rc.top;
        int w, h;
        const int scale = std::min(aw / bw, ah / bh);
        if (scale >= 1) { w = bw * scale; h = bh * scale; }
        else if (aw * bh < ah * bw) { w = aw; h = std::max(1, aw * bh / bw); }
        else { h = ah; w = std::max(1, ah * bw / bh); }
        return { rc.left + (aw - w) / 2, rc.top + (ah - h) / 2, rc.left + (aw - w) / 2 + w, rc.top + (ah - h) / 2 + h };
    }

    // The screenshot over the page background (it may be transparent), scaled to fit.
    static void draw_shot(const modern::BitmapRef& b, HDC dc, const RECT& rc, HBRUSH bg) {
        LOGBRUSH lb = {};
        GetObjectW(bg, sizeof(lb), &lb);
        const COLORREF c = lb.lbColor;
        const int bw = b.width(), bh = b.height();
        std::vector<uint32_t> px(size_t(bw) * bh);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) {
                const uint32_t p = b.pixel(x, y); // premultiplied
                const uint32_t ia = 255 - (p >> 24);
                const uint32_t r = ((p >> 16) & 0xFF) + GetRValue(c) * ia / 255;
                const uint32_t g = ((p >> 8) & 0xFF) + GetGValue(c) * ia / 255;
                const uint32_t bl = (p & 0xFF) + GetBValue(c) * ia / 255;
                px[size_t(y) * bw + x] = std::min(r, 255u) << 16 | std::min(g, 255u) << 8 | std::min(bl, 255u);
            }
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = bw;
        bi.bmiHeader.biHeight = -bh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        const RECT dst = fit(rc, bw, bh);
        const int old = SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top, 0, 0, bw, bh, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
        SetStretchBltMode(dc, old);
    }

    void draw_centered_text(HDC dc, const RECT& rc, const wchar_t* text) {
        if (!*text) return;
        RECT r = rc;
        const int saved = SaveDC(dc);
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(m_wnd, WM_GETFONT, 0, 0)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    bool has_changed() const {
        if (!m_wnd || !m_tabs[0].wnd) return false;
        for (const Tab& t : m_tabs)
            if (folder_changed(t)) return true;
        return random_checked() != config::random_skin.get() || random_on_play() != config::random_skin_on_play.get()
            || _wcsicmp(m_tabs[0].pending.c_str(), wide(config::skin_path.get()).c_str()) != 0
            || _wcsicmp(m_tabs[1].pending.c_str(), modern_ui::skin_path().c_str()) != 0;
    }

    bool random_checked() const { return IsDlgButtonChecked(m_tabs[0].wnd, IDC_RANDOM_SKIN) == BST_CHECKED; }
    bool random_on_play() const { return IsDlgButtonChecked(m_tabs[0].wnd, IDC_RANDOM_PLAY) == BST_CHECKED; }
    void update_random_enabled() {
        for (int id : { IDC_RANDOM_STARTUP, IDC_RANDOM_PLAY }) EnableWindow(GetDlgItem(m_tabs[0].wnd, id), random_checked());
    }

    static bool folder_changed(const Tab& t) { return _wcsicmp(t.folder.c_str(), skins_folder::path(t.kind).c_str()) != 0; }

    void changed() { m_callback->on_state_changed(); }

    static inline int s_last_tab = -1; // for this session

    HWND m_wnd = nullptr;
    preferences_page_callback::ptr m_callback;
    fb2k::CCoreDarkModeHooks m_dark;
    const wchar_t* m_icon_face = nullptr;
    bool m_fluent = false;
    HFONT m_icon_font = nullptr;
    HICON m_folder_icon = nullptr;
    Tab m_tabs[2] = { Tab(Kind::classic), Tab(Kind::modern) };
};

class PrefsPage : public preferences_page_v3 {
public:
    const char* get_name() override { return COMPONENT_NAME; }
    GUID get_guid() override { return guids::prefs_page; }
    GUID get_parent_guid() override { return preferences_page::guid_display; }
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent, preferences_page_callback::ptr callback) override {
        auto obj = fb2k::service_new<PrefsInstance>(callback);
        obj->create(parent);
        if (!obj->get_wnd()) throw exception_win32(GetLastError());
        return obj;
    }
};

preferences_page_factory_t<PrefsPage> g_prefs_page;

} // namespace
} // namespace wsz
