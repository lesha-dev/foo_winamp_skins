#include "common/stdafx.h"
#include "modern/ui/playlist_list.h"
#include "common/config.h"

#include <cmath>

namespace wsz::modern_ui {
namespace {

constexpr wchar_t list_class[] = L"foo_winamp_skins_modern_pllist";

// Whole seconds, truncated like Winamp's track lengths.
// foobar2000's %length%: rounded to the nearest second (pfc::format_time_ex), as Default UI and the title show it
std::wstring time_str(double seconds) {
    const long s = std::max(0L, static_cast<long>(pfc::rint64(std::max(0.0, seconds))));
    pfc::string8 t = s >= 3600 ? pfc::format(s / 3600, ":", pfc::format_int((s / 60) % 60, 2), ":", pfc::format_int(s % 60, 2))
                               : pfc::format(s / 60, ":", pfc::format_int(s % 60, 2));
    return pfc::stringcvt::string_wide_from_utf8(t).get_ptr();
}

} // namespace

class PlaylistList::Callbacks : public playlist_callback_single_impl_base, public play_callback_impl_base {
public:
    explicit Callbacks(PlaylistList& l)
        : playlist_callback_single_impl_base(static_cast<t_uint32>(flag_all)),
          play_callback_impl_base(flag_on_playback_new_track | flag_on_playback_stop | flag_on_playback_pause), m_l(l) {}

    void on_items_added(t_size, metadb_handle_list_cref, const bit_array&) override { m_l.changed(); }
    void on_items_reordered(const t_size*, t_size) override { m_l.changed(); }
    void on_items_removed(const bit_array&, t_size, t_size) override { m_l.changed(); }
    void on_items_selection_change(const bit_array&, const bit_array&) override { InvalidateRect(m_l.m_wnd, nullptr, FALSE); }
    void on_item_focus_change(t_size, t_size to) override {
        if (to != SIZE_MAX) m_l.ensure_visible(to);
        InvalidateRect(m_l.m_wnd, nullptr, FALSE);
    }
    void on_items_modified(const bit_array&) override { m_l.changed(); }
    void on_items_replaced(const bit_array&, const pfc::list_base_const_t<playlist_callback::t_on_items_replaced_entry>&) override { m_l.changed(); }
    void on_playlist_switch() override {
        m_l.m_scroll = 0;
        m_l.m_anchor = SIZE_MAX;
        m_l.changed();
    }
    void on_playlist_renamed(const char*, t_size) override {}

    void on_playback_new_track(metadb_handle_ptr) override { InvalidateRect(m_l.m_wnd, nullptr, FALSE); }
    void on_playback_stop(play_control::t_stop_reason) override { InvalidateRect(m_l.m_wnd, nullptr, FALSE); }
    void on_playback_pause(bool) override { InvalidateRect(m_l.m_wnd, nullptr, FALSE); }

private:
    PlaylistList& m_l;
};

PlaylistList::PlaylistList() { update_title_format(); }

PlaylistList::~PlaylistList() {
    m_callbacks.reset();
    if (m_wnd) {
        m_drop.detach();
        SetWindowLongPtrW(m_wnd, GWLP_USERDATA, 0);
        DestroyWindow(m_wnd);
    }
    if (m_font) DeleteObject(m_font);
}

bool PlaylistList::create(HWND parent) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = s_proc;
        wc.hInstance = core_api::get_my_instance();
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = list_class;
        registered = RegisterClassExW(&wc) != 0;
    }
    m_wnd = CreateWindowExW(0, list_class, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP, 0, 0, 0, 0, parent, nullptr,
                            core_api::get_my_instance(), this);
    if (!m_wnd) return false;
    update_font();
    m_drop.attach(m_wnd, this);
    m_callbacks = std::make_unique<Callbacks>(*this);
    update_scrollbar();
    return true;
}

void PlaylistList::set_rect(const RECT& r) {
    if (m_wnd) SetWindowPos(m_wnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

void PlaylistList::set_colors(const ListColors& c) {
    m_colors = c;
    if (m_wnd) InvalidateRect(m_wnd, nullptr, FALSE);
}

void PlaylistList::update_font() {
    // The playlist font settings of Options (a modern skin has no pledit.txt: Arial when "skin's font").
    const pfc::string8 face = config::pl_skin_font.get() ? pfc::string8("Arial") : pfc::string8(config::pl_font.get());
    const int size = std::clamp(static_cast<int>(config::pl_font_size.get()), config::pl_font_size_min, config::pl_font_size_max);
    m_row_h = size + 3;
    LOGFONTW lf{};
    lf.lfHeight = -size;
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = config::pl_font_smooth.get() ? DEFAULT_QUALITY : NONANTIALIASED_QUALITY;
    wcsncpy_s(lf.lfFaceName, pfc::stringcvt::string_wide_from_utf8(face).get_ptr(), _TRUNCATE);
    if (m_font) DeleteObject(m_font);
    m_font = CreateFontIndirectW(&lf);
    clamp_scroll();
    update_scrollbar();
    if (m_wnd) InvalidateRect(m_wnd, nullptr, FALSE);
}

void PlaylistList::update_title_format() {
    titleformat_compiler::get()->compile_safe(m_script, config::format_playlist.get());
    if (m_wnd) InvalidateRect(m_wnd, nullptr, FALSE);
}

int PlaylistList::rows() const {
    RECT c{};
    if (m_wnd) GetClientRect(m_wnd, &c);
    return std::max(1, int(c.bottom) / m_row_h);
}

int PlaylistList::row_at(int y) const {
    if (y < 0) return -1;
    const size_t row = m_scroll + size_t(y / m_row_h);
    return row < playlist_manager::get()->activeplaylist_get_item_count() ? int(row) : -1;
}

void PlaylistList::clamp_scroll() {
    const size_t count = playlist_manager::get()->activeplaylist_get_item_count();
    const size_t r = size_t(rows());
    m_scroll = std::min(m_scroll, count > r ? count - r : 0);
}

void PlaylistList::ensure_visible(size_t item) {
    const size_t r = size_t(rows());
    if (item < m_scroll) m_scroll = item;
    else if (item >= m_scroll + r) m_scroll = item - r + 1;
    clamp_scroll();
    update_scrollbar();
}

void PlaylistList::show_playing() {
    auto pm = playlist_manager::get();
    t_size pl = 0, item = 0;
    if (!pm->get_playing_item_location(&pl, &item)) return;
    if (pl != pm->get_active_playlist()) pm->set_active_playlist(pl);
    show_item(item);
}

void PlaylistList::show_item(size_t item) {
    const size_t r = size_t(std::max(1, rows()));
    if (item >= m_scroll && item < m_scroll + r) return;
    scroll_to((long long)item - (long long)(r / 2));
}

void PlaylistList::update_scrollbar() {
    if (!m_wnd) return;
    const size_t count = playlist_manager::get()->activeplaylist_get_item_count();
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL | SIF_DISABLENOSCROLL; // always there: the client width stays the same
    si.nMin = 0;
    si.nMax = int(std::min<size_t>(count ? count - 1 : 0, INT_MAX));
    si.nPage = UINT(rows());
    si.nPos = int(m_scroll);
    SetScrollInfo(m_wnd, SB_VERT, &si, TRUE);
}

void PlaylistList::scroll_to(long long first) {
    m_scroll = size_t(std::max(0LL, first));
    clamp_scroll();
    update_scrollbar();
    InvalidateRect(m_wnd, nullptr, FALSE);
}

void PlaylistList::changed() {
    clamp_scroll();
    update_scrollbar();
    if (m_wnd) InvalidateRect(m_wnd, nullptr, FALSE);
    if (on_changed) on_changed();
}

bool PlaylistList::overflows() const {
    return playlist_manager::get()->activeplaylist_get_item_count() > size_t(rows());
}

// --- painting -------------------------------------------------------------------------------------

void PlaylistList::paint() {
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(m_wnd, &ps);
    RECT c;
    GetClientRect(m_wnd, &c);
    const int cw = std::max<int>(c.right, 1), ch = std::max<int>(c.bottom, 1);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, cw, ch);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);
    auto fill = [&](const RECT& r, COLORREF col) {
        SetBkColor(dc, col);
        ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
    };
    if (paint_backdrop) paint_backdrop(dc, cw, ch);
    else fill(RECT{0, 0, cw, ch}, m_colors.background);

    auto pm = playlist_manager::get();
    const size_t count = pm->activeplaylist_get_item_count();
    const size_t focus = pm->activeplaylist_get_focus_item();
    size_t playing_pl = SIZE_MAX, playing_idx = SIZE_MAX;
    const bool playing_here = pm->get_playing_item_location(&playing_pl, &playing_idx) && playing_pl == pm->get_active_playlist();
    const size_t n = size_t(rows()) + 1; // a partial last row
    const bool has_focus = GetFocus() == m_wnd;
    HGDIOBJ old_font = SelectObject(dc, m_font);
    SetBkMode(dc, TRANSPARENT);
    for (size_t i = 0; i < n && m_scroll + i < count; ++i) {
        const size_t item = m_scroll + i;
        const int y = int(i) * m_row_h;
        const bool selected = pm->activeplaylist_is_item_selected(item);
        if (selected) fill(RECT{0, y, cw, y + m_row_h}, m_colors.selected_bg);
        pfc::string8 title;
        pm->activeplaylist_item_format_title(item, nullptr, title, m_script, nullptr, playback_control::display_level_titles);
        const double len = pm->activeplaylist_get_item_handle(item)->get_length();
        const std::wstring left = pfc::stringcvt::string_wide_from_utf8(title).get_ptr();
        const std::wstring right = len > 0 ? time_str(len) : std::wstring();
        SetTextColor(dc, playing_here && item == playing_idx ? m_colors.current : m_colors.text);
        RECT tr{2, y, cw - 3, y + m_row_h};
        SIZE rs{};
        if (!right.empty()) {
            GetTextExtentPoint32W(dc, right.c_str(), int(right.size()), &rs);
            DrawTextW(dc, right.c_str(), int(right.size()), &tr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        RECT lr{tr.left, y, tr.right - (rs.cx ? rs.cx + 4 : 0), y + m_row_h};
        DrawTextW(dc, left.c_str(), int(left.size()), &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (item == focus && has_focus) {
            // A dotted frame in the row's text color (DrawFocusRect XORs it with the row's background,
            // which turns it e.g. green on a grey selection).
            const COLORREF fc = m_colors.text;
            const int bottom = y + m_row_h - 1;
            for (int x = 0; x < cw; ++x) {
                if ((x + y) & 1) SetPixelV(dc, x, y, fc);
                if ((x + bottom) & 1) SetPixelV(dc, x, bottom, fc);
            }
            for (int yy = y + 1; yy < bottom; ++yy) {
                if (yy & 1) SetPixelV(dc, 0, yy, fc);
                if ((cw - 1 + yy) & 1) SetPixelV(dc, cw - 1, yy, fc);
            }
        }
    }
    if (m_drop_at != SIZE_MAX && m_drop_at >= m_scroll && m_drop_at <= m_scroll + n) {
        const int y = int(m_drop_at - m_scroll) * m_row_h;
        fill(RECT{0, std::max(0, y - 1), cw, std::max(0, y - 1) + 2}, m_colors.text);
    }
    SelectObject(dc, old_font);
    BitBlt(wdc, 0, 0, cw, ch, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(m_wnd, &ps);
}

// --- mouse ------------------------------------------------------------------------------------------

void PlaylistList::mouse_down(POINT p, bool dbl) {
    SetFocus(m_wnd);
    auto pm = playlist_manager::get();
    m_drag_reorder = false;
    const int row = row_at(p.y);
    if (row < 0) {
        pm->activeplaylist_clear_selection();
        return;
    }
    const size_t item = size_t(row);
    if (dbl) {
        pm->activeplaylist_execute_default_action(item);
        return;
    }
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    const size_t count = pm->activeplaylist_get_item_count();
    if (shift && m_anchor < count) {
        const size_t a = std::min(m_anchor, item), b = std::max(m_anchor, item);
        pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_range(a, b - a + 1));
    } else if (ctrl) {
        pm->activeplaylist_set_selection_single(item, !pm->activeplaylist_is_item_selected(item));
        m_anchor = item;
    } else {
        // A selected row keeps the selection for dragging it; a click without a drag reduces it on release.
        if (!pm->activeplaylist_is_item_selected(item))
            pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_one(item));
        else
            m_reduce_to = item;
        m_anchor = item;
        m_drag_row = row;
        m_drag_reorder = true;
    }
    pm->activeplaylist_set_focus_item(item);
    m_pressed = true;
    SetCapture(m_wnd);
}

void PlaylistList::mouse_move(POINT p) {
    if (!m_pressed || !m_drag_reorder) return;
    const int count = int(playlist_manager::get()->activeplaylist_get_item_count());
    const int row = std::clamp(int(m_scroll) + int(p.y / m_row_h) - (p.y < 0 ? 1 : 0), 0, std::max(0, count - 1));
    if (row == m_drag_row) return;
    m_reduce_to = SIZE_MAX;
    playlist_manager::get()->activeplaylist_move_selection(row - m_drag_row);
    m_drag_row = row;
    ensure_visible(size_t(row));
    InvalidateRect(m_wnd, nullptr, FALSE);
}

void PlaylistList::mouse_up() {
    if (m_pressed && m_reduce_to != SIZE_MAX) {
        auto pm = playlist_manager::get();
        if (m_reduce_to < pm->activeplaylist_get_item_count())
            pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_one(m_reduce_to));
    }
    m_reduce_to = SIZE_MAX;
    m_pressed = false;
    if (GetCapture() == m_wnd) ReleaseCapture();
}

void PlaylistList::context_menu(POINT screen, bool from_keyboard) {
    auto pm = playlist_manager::get();
    if (!from_keyboard) {
        POINT p = screen;
        ScreenToClient(m_wnd, &p);
        const int row = row_at(p.y);
        if (row >= 0 && !pm->activeplaylist_is_item_selected(size_t(row))) {
            pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_one(size_t(row)));
            pm->activeplaylist_set_focus_item(size_t(row));
        }
    } else {
        RECT r;
        GetWindowRect(m_wnd, &r);
        screen = POINT{r.left + 8, r.top + 8};
    }
    metadb_handle_list items;
    pm->activeplaylist_get_selected_items(items);
    if (items.get_count()) contextmenu_manager::win32_run_menu_context(m_wnd, items, &screen);
    else if (on_menu) on_menu(screen);
}

// --- keyboard ---------------------------------------------------------------------------------------

void PlaylistList::move_focus(int delta, bool extend) {
    auto pm = playlist_manager::get();
    const size_t n = pm->activeplaylist_get_item_count();
    if (!n) return;
    size_t focus = pm->activeplaylist_get_focus_item();
    if (focus >= n) focus = 0;
    const size_t item = size_t(std::clamp<long long>((long long)focus + delta, 0, (long long)n - 1));
    if (extend) {
        if (m_anchor >= n) m_anchor = focus;
        const size_t a = std::min(m_anchor, item), b = std::max(m_anchor, item);
        pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_range(a, b - a + 1));
    } else {
        pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_one(item));
        m_anchor = item;
    }
    pm->activeplaylist_set_focus_item(item);
    ensure_visible(item);
    InvalidateRect(m_wnd, nullptr, FALSE);
}

bool PlaylistList::key_down(WPARAM vk) {
    const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    auto pm = playlist_manager::get();
    const int page = std::max(1, rows() - 1);
    switch (vk) {
    case VK_UP: move_focus(-1, shift); return true;
    case VK_DOWN: move_focus(1, shift); return true;
    case VK_PRIOR: move_focus(-page, shift); return true;
    case VK_NEXT: move_focus(page, shift); return true;
    case VK_HOME: move_focus(-0x3fffffff, shift); return true;
    case VK_END: move_focus(0x3fffffff, shift); return true;
    case VK_RETURN: {
        const size_t focus = pm->activeplaylist_get_focus_item();
        if (focus < pm->activeplaylist_get_item_count()) pm->activeplaylist_execute_default_action(focus);
        return true;
    }
    case VK_DELETE: pm->activeplaylist_remove_selection(false); return true;
    case 'A':
        if (!ctrl) return false;
        pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_true());
        return true;
    }
    return false;
}

// --- drag and drop ------------------------------------------------------------------------------------

size_t PlaylistList::drop_index(POINT client) const {
    const size_t count = playlist_manager::get()->activeplaylist_get_item_count();
    if (client.y < 0) return count;
    return std::min(count, m_scroll + size_t((client.y + m_row_h / 2) / m_row_h));
}

bool PlaylistList::drop_over(POINT client) {
    const size_t at = drop_index(client);
    if (at != m_drop_at) {
        m_drop_at = at;
        InvalidateRect(m_wnd, nullptr, FALSE);
    }
    return true;
}

void PlaylistList::drop_leave() {
    if (m_drop_at == SIZE_MAX) return;
    m_drop_at = SIZE_MAX;
    InvalidateRect(m_wnd, nullptr, FALSE);
}

DropTarget::Sink PlaylistList::drop(POINT client) {
    drop_leave();
    auto pm = playlist_manager::get();
    const size_t pl = pm->get_active_playlist();
    if (pl == SIZE_MAX) return {};
    const size_t at = drop_index(client);
    return [pl, at](metadb_handle_list_cref items) {
        auto pm = playlist_manager::get();
        if (!items.get_count() || pl >= pm->get_playlist_count()) return;
        const size_t base = std::min(at, pm->playlist_get_item_count(pl));
        pm->playlist_undo_backup(pl);
        pm->playlist_clear_selection(pl);
        const size_t first = pm->playlist_insert_items(pl, base, items, pfc::bit_array_true());
        if (first != SIZE_MAX) pm->playlist_set_focus_item(pl, first);
    };
}

// --- window procedure ---------------------------------------------------------------------------------

LRESULT CALLBACK PlaylistList::s_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<PlaylistList*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->m_wnd = wnd;
        SetWindowLongPtrW(wnd, GWLP_USERDATA, LONG_PTR(self));
    }
    auto* self = reinterpret_cast<PlaylistList*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(wnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        // destroyed with its parent: forget the window
        self->m_drop.detach();
        self->m_callbacks.reset();
        self->m_wnd = nullptr;
        SetWindowLongPtrW(wnd, GWLP_USERDATA, 0);
        return DefWindowProcW(wnd, msg, wp, lp);
    }
    return self->proc(msg, wp, lp);
}

LRESULT PlaylistList::proc(UINT msg, WPARAM wp, LPARAM lp) {
    const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_PAINT: paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: changed(); return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: InvalidateRect(m_wnd, nullptr, FALSE); break;
    case WM_LBUTTONDOWN: mouse_down(p, false); return 0;
    case WM_LBUTTONDBLCLK: mouse_down(p, true); return 0;
    case WM_MOUSEMOVE: mouse_move(p); return 0;
    case WM_LBUTTONUP: mouse_up(); return 0;
    case WM_CAPTURECHANGED:
        m_pressed = false;
        m_reduce_to = SIZE_MAX;
        return 0;
    case WM_RBUTTONDOWN: SetFocus(m_wnd); return 0;
    case WM_CONTEXTMENU: context_menu(p, p.x == -1 && p.y == -1); return 0;
    case WM_MOUSEWHEEL: {
        m_wheel += GET_WHEEL_DELTA_WPARAM(wp);
        const int notches = m_wheel / WHEEL_DELTA;
        m_wheel -= notches * WHEEL_DELTA;
        if (notches) scroll_to((long long)m_scroll - notches * 3);
        return 0;
    }
    case WM_VSCROLL: {
        const int page = std::max(1, rows() - 1);
        long long first = (long long)m_scroll;
        switch (LOWORD(wp)) {
        case SB_LINEUP: --first; break;
        case SB_LINEDOWN: ++first; break;
        case SB_PAGEUP: first -= page; break;
        case SB_PAGEDOWN: first += page; break;
        case SB_TOP: first = 0; break;
        case SB_BOTTOM: first = LLONG_MAX / 2; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: {
            // the position is set before the message (full 32 bits)
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_POS;
            GetScrollInfo(m_wnd, SB_VERT, &si);
            first = si.nPos;
            break;
        }
        default: return 0;
        }
        scroll_to(first);
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (msg == WM_KEYDOWN && key_down(wp)) return 0;
        if (keyboard_shortcut_manager::get()->on_keydown_auto(wp)) return 0;
        break;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    }
    return DefWindowProcW(m_wnd, msg, wp, lp);
}

} // namespace wsz::modern_ui
