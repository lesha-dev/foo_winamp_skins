#include "common/stdafx.h"
#include "common/config.h"
#include "common/guids.h"
#include "classic/eq_window.h"
#include "classic/main_renderer.h"
#include "classic/main_window.h"
#include "common/player.h"
#include "common/resource.h"
#include "common/skins_folder.h"
#include "common/ui_host.h"
#include "common/version.h"
#include "modern/engine.h"
#include "modern/objects.h"
#include "modern/skin_data.h"

#include <foobar2000/SDK/coreDarkMode.h>

#include <commctrl.h>
#include <functional>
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

// Display > Winamp Skins: the skin, classic or modern, from the skins folder; the engine it needs runs it.
// The selection is edited here and only takes effect on Apply.
class PrefsInstance : public preferences_page_instance {
    using Kind = skins_folder::Kind;

    struct Tab {
        Kind kind = Kind::classic; // the pending skin's
        HWND wnd = nullptr;
        std::vector<skins_folder::Entry> skins;
        std::wstring pending; // skin path applied on Apply; empty = no skin
        std::wstring folder;  // skins folder applied on Apply
        std::wstring fallback; // fallback classic skin path applied on Apply; empty = none
        // classic preview: the main window drawn from the skin
        std::unique_ptr<Skin> classic;
        Canvas canvas;    // its main window
        Canvas eq_canvas; // its equalizer, below
        // modern preview: the skin's own screenshot (<skininfo><screenshot>), else its main window run by the engine
        modern::Surface shot;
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
        Tab& t = m_tab;
        if (folder_changed(t)) skins_folder::set_path(t.folder);
        const bool fallback_changed = fallback_differs(t);
        if (fallback_changed) config::fallback_skin_path = utf8(t.fallback);
        // a classic skin again for a new fallback
        if (_wcsicmp(t.pending.c_str(), ui_host::skin_path().c_str()) != 0 || (fallback_changed && t.kind == Kind::classic && !t.pending.empty()))
            ui_host::select_skin(t.pending);
        changed();
    }

    void reset() override {}

private:
    static INT_PTR CALLBACK s_dlgproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            auto* self = reinterpret_cast<PrefsInstance*>(lp);
            self->m_wnd = self->m_tab.wnd = wnd;
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
        }
        auto* self = reinterpret_cast<PrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        // Modal dialogs spawned from handlers can destroy the page under us; stay alive until we return.
        service_ptr_t<PrefsInstance> keep(self);
        const INT_PTR ret = self->dlgproc(msg, wp, lp);
        if (msg == WM_DESTROY) {
            SetWindowLongPtrW(wnd, DWLP_USER, 0);
            self->m_wnd = self->m_tab.wnd = nullptr;
            if (self->m_icon_font) { DeleteObject(self->m_icon_font); self->m_icon_font = nullptr; }
            if (self->m_folder_icon) { DestroyIcon(self->m_folder_icon); self->m_folder_icon = nullptr; }
        }
        return ret;
    }

    INT_PTR dlgproc(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_INITDIALOG:
            on_init();
            return TRUE;
        case WM_COMMAND:
            on_command(m_tab, LOWORD(wp), HIWORD(wp));
            return TRUE;
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (dis->CtlID != IDC_PREVIEW) return FALSE;
            draw_preview(m_tab, dis->hDC, dis->rcItem);
            return TRUE;
        }
        }
        return FALSE;
    }

    void on_init() {
        m_dark.AddDialogWithControls(m_wnd);
        init_icon_font();
        Tab& t = m_tab;
        t.pending = ui_host::skin_path();
        t.folder = skins_folder::path();
        t.fallback = wide(config::fallback_skin_path.get());
        uSetDlgItemText(t.wnd, IDC_FOLDER, utf8(t.folder));
        init_folder_buttons(t);
        refresh_list(t, true);
        load_preview(t);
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
            if (code == BN_CLICKED && !t.pending.empty() && t.kind == Kind::classic) {
                t.fallback = is_fallback(t, t.pending) ? std::wstring() : t.pending;
                refresh_list(t, true);
                load_preview(t);
                changed();
            }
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
            ti.hwnd = t.wnd;
            ti.uId = reinterpret_cast<UINT_PTR>(GetDlgItem(t.wnd, IDC_FALLBACK_HELP));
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
        t.skins = skins_folder::list(t.folder);
        HWND list = GetDlgItem(t.wnd, IDC_SKIN_LIST);
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        const LRESULT top = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        int sel = -1;
        for (size_t i = 0; i < t.skins.size(); ++i) {
            std::wstring label = t.skins[i].name;
            if (is_fallback(t, t.skins[i].path)) label += L" (fallback)";
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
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

    static bool is_fallback(const Tab& t, const std::wstring& path) {
        return !t.fallback.empty() && _wcsicmp(path.c_str(), t.fallback.c_str()) == 0;
    }
    static bool fallback_differs(const Tab& t) {
        return _wcsicmp(t.fallback.c_str(), wide(config::fallback_skin_path.get()).c_str()) != 0;
    }

    void update_fallback_button(Tab& t) {
        HWND btn = GetDlgItem(t.wnd, IDC_SET_FALLBACK);
        if (!btn) return;
        SetWindowTextW(btn, is_fallback(t, t.pending) ? L"Unset Fallback" : L"Set as Fallback");
        EnableWindow(btn, !t.pending.empty() && t.kind == Kind::classic); // a modern skin can't stand in
    }

    void load_preview(Tab& t) {
        t.classic.reset();
        t.shot = modern::Surface{};
        t.kind = t.pending.empty() ? Kind::classic : skins_folder::kind_of(t.pending);
        pfc::string8 info;
        if (t.pending.empty()) {
            info = "No skin selected.";
        } else if (t.kind == Kind::classic) {
            try {
                t.classic = Skin::load(utf8(t.pending), utf8(t.fallback));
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
                t.eq_canvas.resize(EqWindow::width, EqWindow::height);
                render_eq(t.eq_canvas, *t.classic, EqDrawState{});
            }
        } else {
            try {
                auto skin = modern::SkinData::load(t.pending);
                info = skin->info().text().c_str();
                modern::BitmapRef shot;
                if (!skin->info().screenshot.empty()) shot = skin->bitmap(skin->info().screenshot);
                if (shot) {
                    t.shot.resize(shot.width(), shot.height());
                    for (int y = 0; y < shot.height(); ++y)
                        for (int x = 0; x < shot.width(); ++x) t.shot.data()[size_t(y) * shot.width() + x] = shot.pixel(x, y);
                } else {
                    render_modern(std::move(skin), t.fallback, t.shot);
                }
                trim(t.shot);
            } catch (const std::exception& e) {
                info = pfc::format("Cannot load skin:\n", e.what());
            }
        }
        uSetDlgItemText(t.wnd, IDC_SKIN_INFO, to_crlf(info));
        SetDlgItemTextW(t.wnd, IDC_SKIN_TYPE, t.pending.empty() ? L"" : t.kind == Kind::modern ? L"Type: Modern" : L"Type: Classic");
        InvalidateRect(GetDlgItem(t.wnd, IDC_PREVIEW), nullptr, FALSE);
        update_fallback_button(t);
    }

    void draw_preview(Tab& t, HDC dc, const RECT& rc) {
        // Page background (dark mode aware: the dialog answers WM_CTLCOLORDLG), seen around and through the skin's shape.
        HBRUSH bg = reinterpret_cast<HBRUSH>(SendMessageW(t.wnd, WM_CTLCOLORDLG, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(t.wnd)));
        if (!bg) bg = GetSysColorBrush(COLOR_BTNFACE);
        FillRect(dc, &rc, bg);
        if (t.kind == Kind::modern && !t.pending.empty()) {
            if (t.shot.width() > 0) draw_shot(t.shot, dc, rc, bg);
            else draw_centered_text(dc, rc, L"No preview");
            return;
        }
        if (!t.classic) return;
        // The main window with the equalizer below it, as Winamp stacks them.
        const int bw = MainWindow::base_width, bh = MainWindow::base_height;
        const RECT all = fit(rc, bw, bh + EqWindow::height);
        const int h = (all.bottom - all.top) * bh / (bh + EqWindow::height);
        draw_panel(*t.classic, t.canvas, "normal", dc, { all.left, all.top, all.right, all.top + h });
        draw_panel(*t.classic, t.eq_canvas, "equalizer", dc, { all.left, all.top + h, all.right, all.bottom });
    }

    // A window's picture at dst, shaped as its region.txt shapes the real window.
    static void draw_panel(const Skin& skin, const Canvas& canvas, const char* region, HDC dc, const RECT& dst) {
        const int bw = canvas.width(), bh = canvas.height();
        const int w = dst.right - dst.left, h = dst.bottom - dst.top;
        HRGN shape = nullptr;
        auto& regions = skin.regions();
        if (auto it = regions.find(region); it != regions.end()) {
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
        canvas.present(dc, dst);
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

    // What the modern engine runs without a player: no tracks, no actions, nothing saved.
    struct PreviewHost : modern::Host {
        std::wstring fallback;
        std::wstring fallback_skin_path() override { return fallback; }
    };

    static void each_object(modern::Group& g, const std::function<void(modern::GuiObject*)>& f) {
        for (const auto& o : g.children) {
            if (auto* sub = dynamic_cast<modern::Group*>(o.get())) each_object(*sub, f);
            f(o.get());
        }
    }

    // The layout drawn, its looping animations and scrolling tickers blanked (they never settle), as the harness
    // compares it.
    static void render_steady(modern::Engine& e, modern::Layout& l, modern::Surface& s) {
        e.render(l, s);
        each_object(l, [&](modern::GuiObject* o) {
            RECT r{};
            auto* a = dynamic_cast<modern::AnimatedLayer*>(o);
            auto* t = dynamic_cast<modern::Text*>(o);
            if (a && a->autoplay && a->autoreplay && a->frame_count() >= 2) r = a->rect();
            else if (t && t->ticker && t->drawn_width() > t->width()) r = t->rect();
            else return;
            for (int y = std::max(0, int(r.top)); y < std::min(s.height(), int(r.bottom)); ++y)
                for (int x = std::max(0, int(r.left)); x < std::min(s.width(), int(r.right)); ++x) s.data()[size_t(y) * s.width() + x] = 0;
        });
    }

    // The skin's main window (else its first open one) once its start-up animations are over, on the simulated
    // clock: run in 0.1 s steps until it hasn't changed for 1 s (looping animations aside), 10 s at most.
    // False when it has no window.
    static bool render_modern(std::unique_ptr<modern::SkinData> skin, const std::wstring& fallback, modern::Surface& out) {
        try {
            PreviewHost host;
            host.fallback = fallback;
            modern::Engine e(host, std::move(skin));
            e.use_simulated_clock();
            e.start();
            auto pick = [&]() -> modern::Layout* {
                modern::Layout* first = nullptr;
                for (const auto& c : e.containers()) {
                    if (c->dynamic || !c->visible || !c->current || c->current->width() <= 0 || c->current->height() <= 0) continue;
                    if (_stricmp(c->id.c_str(), "main") == 0) return c->current;
                    if (!first) first = c->current;
                }
                return first;
            };
            auto run = [&](double secs) {
                const double end = e.now() + secs;
                while (e.now() < end) {
                    e.tick();
                    e.advance_clock(0.01);
                }
            };
            run(0.1);
            modern::Surface prev, cur;
            modern::Layout* l = pick();
            if (l) render_steady(e, *l, prev);
            for (int step = 0, quiet = 0; step < 100 && quiet < 10; ++step) {
                run(0.1);
                modern::Layout* nl = pick();
                if (nl) render_steady(e, *nl, cur);
                const bool same = nl == l && cur.width() == prev.width() && cur.height() == prev.height() &&
                                  std::equal(cur.data(), cur.data() + size_t(cur.width()) * cur.height(), prev.data());
                quiet = same ? quiet + 1 : 0;
                l = nl;
                std::swap(prev, cur);
            }
            if (l) e.render(*l, out);
            e.stop();
            return l && out.width() > 0;
        } catch (const std::exception&) {
            out = {};
            return false;
        }
    }

    // Cuts off the fully transparent rows and columns around the picture.
    static void trim(modern::Surface& s) {
        const int w = s.width(), h = s.height();
        int l = w, r = -1, top = h, bot = -1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (s.at(x, y) >> 24) {
                    l = std::min(l, x); r = std::max(r, x);
                    top = std::min(top, y); bot = std::max(bot, y);
                }
        if (r < 0) { s = {}; return; } // nothing visible
        if (l == 0 && top == 0 && r == w - 1 && bot == h - 1) return;
        modern::Surface out;
        out.resize(r - l + 1, bot - top + 1);
        for (int y = top; y <= bot; ++y)
            std::copy(s.data() + size_t(y) * w + l, s.data() + size_t(y) * w + r + 1, out.data() + size_t(y - top) * out.width());
        s = std::move(out);
    }

    // A premultiplied picture over the page background (it may be transparent), scaled to fit.
    static void draw_shot(const modern::Surface& b, HDC dc, const RECT& rc, HBRUSH bg) {
        LOGBRUSH lb = {};
        GetObjectW(bg, sizeof(lb), &lb);
        const COLORREF c = lb.lbColor;
        const int bw = b.width(), bh = b.height();
        std::vector<uint32_t> px(size_t(bw) * bh);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) {
                const uint32_t p = b.at(x, y); // premultiplied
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
        const Tab& t = m_tab;
        if (!m_wnd) return false;
        return folder_changed(t) || fallback_differs(t) || _wcsicmp(t.pending.c_str(), ui_host::skin_path().c_str()) != 0;
    }

    static bool folder_changed(const Tab& t) { return _wcsicmp(t.folder.c_str(), skins_folder::path().c_str()) != 0; }

    void changed() { m_callback->on_state_changed(); }

    HWND m_wnd = nullptr;
    preferences_page_callback::ptr m_callback;
    fb2k::CCoreDarkModeHooks m_dark;
    const wchar_t* m_icon_face = nullptr;
    bool m_fluent = false;
    HFONT m_icon_font = nullptr;
    HICON m_folder_icon = nullptr;
    Tab m_tab;
};

// Display > Winamp Skins itself.
class SkinsPage : public preferences_page_v3 {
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

preferences_page_factory_t<SkinsPage> g_skins_page;

} // namespace
} // namespace wsz
