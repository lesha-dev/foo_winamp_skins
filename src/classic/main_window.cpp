#include "common/stdafx.h"
#include "classic/main_window.h"
#include "common/balance_dsp.h"
#include "common/config.h"
#include "common/docking.h"
#include "common/dpi.h"
#include "common/eq.h"
#include "common/guids.h"
#include "classic/eq_window.h"
#include "classic/playlist_window.h"
#include "classic/element_window.h"
#include "common/player.h"
#include "common/skins_folder.h"
#include "common/ui_host.h"
#include "classic/text_font.h"
#include "common/version.h"

#include <cmath>

namespace wsz {
namespace L = layout;
namespace {

constexpr wchar_t window_class[] = L"foo_winamp_skins_main";
constexpr int titlebar_height = 14;
constexpr UINT_PTR marquee_timer_id = 1;
constexpr UINT marquee_interval_ms = 220;
constexpr UINT_PTR vis_timer_id = 2;
constexpr UINT_PTR status_timer_id = 3;
constexpr UINT status_ms = 1000; // how long a volume change shows "Volume: N%"
constexpr UINT vis_interval_ms = 25;

// Top-level fb2k main menu groups, shown as submenus of the context menu.
struct MenuRoot { const GUID* guid; const wchar_t* label; };
const MenuRoot menu_roots[] = {
    { &mainmenu_groups::file,     L"&File" },
    { &mainmenu_groups::edit,     L"&Edit" },
    { &mainmenu_groups::view,     L"&View" },
    { &mainmenu_groups::playback, L"&Playback" },
    { &mainmenu_groups::library,  L"&Library" },
    { &mainmenu_groups::help,     L"&Help" },
};
constexpr UINT menu_id_stride = 0x1000;
enum : UINT { id_lock_ui = 1, id_vis_spectrum, id_vis_osc, id_vis_off,
    id_open_skins_folder, id_choose_skins_folder, id_toggle_eq, id_toggle_pl, id_autoscroll, id_random_skin, id_reload_skin,
    id_panel_double = 0x80, id_panel_shade, id_panel_rename, id_panel_close, id_exit,
    id_skin_first = 0x100, id_skin_last = 0x7FF,
    id_playlist_first = 0x800, id_playlist_last = 0xBFF,
    id_element_first = 0xC00, id_element_last = 0xFFF }; // must stay below menu_id_stride

// Element windows are stored as: u32 magic, u32 count, then per window: GUID, u8 visible, i32 x, y, w, h,
// u32 size + config bytes, u32 size + title (UTF-8), u8 shade, u8 double size. Older blobs: "WSE3" has no
// double size byte, "WSE2" no shade byte either; without a magic there's no title either.
constexpr uint32_t element_states_magic_v2 = 0x32455357; // "WSE2"
constexpr uint32_t element_states_magic_v3 = 0x33455357; // "WSE3"
constexpr uint32_t element_states_magic = 0x34455357;    // "WSE4"

std::vector<ElementState> load_element_states() {
    std::vector<ElementState> out;
    auto blob = config::element_windows.get();
    if (blob.is_empty()) return out;
    const auto* p = static_cast<const uint8_t*>(blob->get_ptr());
    const uint8_t* end = p + blob->size();
    auto read = [&](void* dst, size_t n) {
        if (static_cast<size_t>(end - p) < n) return false;
        memcpy(dst, p, n);
        p += n;
        return true;
    };
    uint32_t count = 0;
    if (!read(&count, 4)) return out;
    const bool with_double = count == element_states_magic;
    const bool with_shade = with_double || count == element_states_magic_v3;
    const bool with_title = with_shade || count == element_states_magic_v2;
    if (with_title && !read(&count, 4)) return out;
    for (uint32_t i = 0; i < count; ++i) {
        ElementState s;
        uint8_t vis = 0;
        int32_t v[4] = {};
        uint32_t size = 0;
        if (!read(&s.guid, sizeof(GUID)) || !read(&vis, 1) || !read(v, sizeof(v)) || !read(&size, 4)) break;
        if (static_cast<size_t>(end - p) < size) break;
        s.visible = vis != 0;
        s.x = v[0]; s.y = v[1]; s.w = v[2]; s.h = v[3];
        s.config.assign(p, p + size);
        p += size;
        if (with_title) {
            uint32_t len = 0;
            if (!read(&len, 4) || static_cast<size_t>(end - p) < len) break;
            s.title.set_string(reinterpret_cast<const char*>(p), len);
            p += len;
        }
        if (with_shade) {
            uint8_t shade = 0;
            if (!read(&shade, 1)) break;
            s.shade = shade != 0;
        }
        if (with_double) {
            uint8_t dbl = 0;
            if (!read(&dbl, 1)) break;
            s.double_size = dbl != 0;
        }
        out.push_back(std::move(s));
    }
    return out;
}

void save_element_states(const std::vector<ElementState>& states) {
    std::vector<uint8_t> buf;
    auto write = [&](const void* src, size_t n) { const auto* b = static_cast<const uint8_t*>(src); buf.insert(buf.end(), b, b + n); };
    const uint32_t count = static_cast<uint32_t>(states.size());
    write(&element_states_magic, 4);
    write(&count, 4);
    for (const auto& s : states) {
        const uint8_t vis = s.visible ? 1 : 0;
        const int32_t v[4] = { s.x, s.y, s.w, s.h };
        const uint32_t size = static_cast<uint32_t>(s.config.size());
        write(&s.guid, sizeof(GUID));
        write(&vis, 1);
        write(v, sizeof(v));
        write(&size, 4);
        write(s.config.data(), s.config.size());
        const uint32_t len = static_cast<uint32_t>(s.title.length());
        write(&len, 4);
        write(s.title.get_ptr(), len);
        const uint8_t shade = s.shade ? 1 : 0;
        write(&shade, 1);
        const uint8_t dbl = s.double_size ? 1 : 0;
        write(&dbl, 1);
    }
    config::element_windows.set(buf.data(), buf.size());
}


// Winamp's tooltip texts; "(doesn't work)" marks what isn't implemented here.
const wchar_t* tooltip_text(Control id) {
    switch (id) {
    case Control::options: return L"Main Menu";
    case Control::minimize: return L"Minimize";
    case Control::shade: return L"Toggle Windowshade Mode";
    case Control::close: return L"Close";
    case Control::clutter_o: return L"Options Menu";
    case Control::clutter_a: return L"Toggle Always-On-Top";
    case Control::clutter_i: return L"File Info";
    case Control::clutter_d: return L"Toggle Doublesize Mode";
    case Control::clutter_v: return L"Visualization";
    case Control::prev: return L"Previous Track";
    case Control::play: return L"Play";
    case Control::pause: return L"Pause";
    case Control::stop: return L"Stop";
    case Control::next: return L"Next Track";
    case Control::eject: return L"Open file(s)";
    case Control::shuffle: return L"Shuffle Modes";
    case Control::repeat: return L"Repeat Modes";
    case Control::eq: return L"Toggle Equalizer Window";
    case Control::pl: return L"Toggle Playlist Window";
    case Control::posbar: return L"Seekbar";
    case Control::volume: return L"Volume";
    case Control::balance: return L"Balance";
    case Control::time: return L"Time Display (click to toggle elapsed/remaining)";
    case Control::marquee: return L"Song Title";
    case Control::about: return L"Winamp Skins Preferences";
    default: return nullptr;
    }
}

std::wstring menu_label(const std::wstring& s) {
    std::wstring out;
    for (wchar_t ch : s) { if (ch == L'&') out += L'&'; out += ch; }
    return out;
}

void register_class(WNDPROC proc) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = proc;
    wc.hInstance = core_api::get_my_instance();
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = window_class;
    wc.hIcon = ui_control::get()->get_main_icon();
    if (!RegisterClassExW(&wc)) throw exception_win32(GetLastError());
    registered = true;
}

pfc::string8 format_time(double seconds) {
    const int s = std::max(0, static_cast<int>(seconds));
    return pfc::format(s / 60, ":", pfc::format_int(s % 60, 2));
}

int track_info_int(const metadb_handle_ptr& track, const char* field) {
    metadb_info_container::ptr info;
    if (!track.is_valid() || !track->get_info_ref(info)) return -1;
    const t_int64 v = info->info().info_get_int(field);
    return v > 0 ? static_cast<int>(v) : -1;
}

// The track's codec_profile is "CBR..." (foobar2000's MP3/AAC decoders).
bool track_is_cbr(const metadb_handle_ptr& track) {
    metadb_info_container::ptr info;
    if (!track.is_valid() || !track->get_info_ref(info)) return false;
    const char* p = info->info().info_get("codec_profile");
    return p && strncmp(p, "CBR", 3) == 0;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// fb2k callbacks -> window refresh

class MainWindow::Callbacks : public play_callback_impl_base, public playlist_callback_single_impl_base {
public:
    explicit Callbacks(MainWindow& w)
        : play_callback_impl_base(),
          playlist_callback_single_impl_base(flag_on_playback_order_changed | flag_on_item_focus_change | flag_on_playlist_switch),
          m_w(w) {}

    void on_playback_starting(play_control::t_track_command cmd, bool) override {
        m_resume = cmd == play_control::track_command_resume; // playback restored at startup
        m_w.update_vis_timer();
        m_w.invalidate();
    }
    void on_playback_new_track(metadb_handle_ptr) override {
        if (!m_resume) m_w.random_skin_on_play();
        m_resume = false;
        m_w.on_track_changed();
    }
    void on_playback_stop(play_control::t_stop_reason) override { m_w.on_playback_stopped(); }
    void on_playback_seek(double) override { m_w.invalidate(); }
    void on_playback_pause(bool) override { m_w.update_vis_timer(); m_w.invalidate(); }
    void on_playback_edited(metadb_handle_ptr) override { m_w.on_track_changed(); }
    void on_playback_dynamic_info(const file_info& info) override { m_w.on_dynamic_info(info); }
    void on_playback_dynamic_info_track(const file_info&) override { m_w.on_track_changed(); }
    void on_playback_time(double) override { m_w.invalidate(); }
    void on_volume_change(float) override { m_w.on_volume_changed(); }

    void on_playback_order_changed(t_size) override { m_w.invalidate(); }
    void on_item_focus_change(t_size, t_size) override { m_w.on_focus_changed(); }
    void on_playlist_switch() override { m_w.on_focus_changed(); }

private:
    MainWindow& m_w;
    bool m_resume = false;
};

MainWindow::MainWindow() = default;
MainWindow::~MainWindow() {
    if (m_title_font) DeleteObject(m_title_font);
    if (m_title_font2x) DeleteObject(m_title_font2x);
}

// Winamp's colours for the title in a Windows font (its draw.cpp): text.bmp's pixel at (150,4) as the background,
// and as the text the pixel of the bitmap font's top-left 20x6 that differs most from it. Without a usable
// text.bmp, the playlist's colours - deliberately unlike Winamp (a decision): for a text.bmp narrower than 151 px
// Winamp's GetPixel(150,4) returns CLR_INVALID, taken as white, so its text becomes the font's darkest pixel, nearly
// invisible on the dark title background (e.g. Ice, 145 px wide: #08111D on black).
void MainWindow::title_font_colors(const Skin& skin, COLORREF& fg, COLORREF& bg) {
    const Image& t = skin.bitmap(SkinBitmap::text);
    if (t.width <= 150 || t.height <= 5) {
        fg = skin.playlist_colors().normal;
        bg = skin.playlist_colors().normal_bg;
        return;
    }
    auto rgb = [](uint32_t p) { return RGB((p >> 16) & 0xff, (p >> 8) & 0xff, p & 0xff); };
    const uint32_t b = t.pixels[size_t(4) * t.width + 150];
    uint32_t best = b;
    int best_d = 0;
    for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 20; ++x) {
            const uint32_t p = t.pixels[size_t(y) * t.width + x];
            const int dr = int((p >> 16) & 0xff) - int((b >> 16) & 0xff), dg = int((p >> 8) & 0xff) - int((b >> 8) & 0xff),
                      db = int(p & 0xff) - int(b & 0xff);
            const int d = dr * dr + dg * dg + db * db;
            if (d > best_d) {
                best_d = d;
                best = p;
            }
        }
    fg = rgb(best);
    bg = rgb(b);
}

// Winamp draws the non-bitmap title with the playlist font; the scaled one serves the alternative style
// (full resolution at 2x and above).
void MainWindow::update_title_fonts() {
    if (m_title_font) DeleteObject(m_title_font);
    if (m_title_font2x) DeleteObject(m_title_font2x);
    m_title_font = m_title_font2x = nullptr;
    if (!m_skin) return;
    LOGFONTW lf = {};
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = DRAFT_QUALITY; // as Winamp: the system's smoothing (ClearType) applies
    // As Winamp: the playlist font (the skin's pledit.txt one, or the one Options names) at 10 px
    const char* face = config::pl_skin_font.get() ? m_skin->playlist_colors().font.c_str() : config::pl_font.get().get_ptr();
    wcsncpy_s(lf.lfFaceName, pfc::stringcvt::string_wide_from_utf8(face), _TRUNCATE);
    lf.lfHeight = -10;
    m_title_font = CreateFontIndirectW(&lf);
    lf.lfHeight = -10 * m_scale;
    m_title_font2x = CreateFontIndirectW(&lf);
}

// ---------------------------------------------------------------------------------------------
// lifetime

MainWindow* MainWindow::s_instance = nullptr;

namespace {
class always_on_top_notify : public config_object_notify {
public:
    t_size get_watched_object_count() override { return 1; }
    GUID get_watched_object(t_size) override { return standard_config_objects::bool_ui_always_on_top; }
    void on_watched_object_changed(const service_ptr_t<config_object>&) override {
        if (MainWindow* w = MainWindow::instance()) w->sync_always_on_top();
    }
};
FB2K_SERVICE_FACTORY(always_on_top_notify);
}

HWND MainWindow::create(HookProc hook) {
    register_class(&s_wndproc);
    s_instance = this;
    eq::set_listener([this] { on_eq_changed(); });
    m_hook = hook;
    m_double_size = config::double_size.get();
    m_scale = target_scale();
    m_shade = config::shade.get();
    m_always_on_top = config_object::g_get_data_bool_simple(standard_config_objects::bool_ui_always_on_top, false);
    m_vis.set_mode(static_cast<VisMode>(std::clamp<int>(static_cast<int>(config::vis_mode.get()), 0, 2)));
    m_vis.set_options(config::vis_options());
    update_title_formats();
    titleformat_compiler::get()->compile_safe(m_caption_script, "[%artist% - ]%title%");

    // foobar2000's "Remember window positions" decides whether saved positions are used.
    const bool remember = standard_config_objects::query_remember_window_positions();
    int x = remember ? static_cast<int>(config::window_x.get()) : CW_USEDEFAULT;
    int y = remember ? static_cast<int>(config::window_y.get()) : CW_USEDEFAULT;
    const int w = base_width * m_scale, h = (m_shade ? L::shade_height : base_height) * m_scale;
    if (x != CW_USEDEFAULT) {
        RECT rc = { x, y, x + w, y + h };
        if (!MonitorFromRect(&rc, MONITOR_DEFAULTTONULL)) x = y = CW_USEDEFAULT;
    }
    if (x == CW_USEDEFAULT) {
        // First start (CW_USEDEFAULT means 0,0 for popups): centre the main/equalizer/playlist stack
        // on the primary monitor's work area.
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int stack_h = h + EqWindow::height * m_scale + PlaylistWindow::min_height + 4 * PlaylistWindow::step_h;
        x = work.left + std::max(0, static_cast<int>(work.right - work.left - w) / 2);
        y = work.top + std::max(0, static_cast<int>(work.bottom - work.top - stack_h) / 2);
    }

    m_wnd = CreateWindowExW(WS_EX_APPWINDOW | (m_always_on_top ? WS_EX_TOPMOST : 0), window_class, L"foobar2000",
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
        x, y, w, h, nullptr, nullptr, core_api::get_my_instance(), this);
    if (!m_wnd) throw exception_win32(GetLastError());
    m_scale = target_scale(); // the window's own DPI
    m_tooltip.attach(m_wnd);
    m_taskbar_buttons.attach(m_wnd);
    m_drop.attach(m_wnd, &m_shell_drop);

    pfc::string8 path = config::skin_path.get();
    if (config::random_skin.get() && !config::random_skin_on_play.get()) {
        const std::wstring r = skins_folder::random(pfc::stringcvt::string_wide_from_utf8(path).get_ptr());
        if (!r.empty()) path = pfc::stringcvt::string_utf8_from_wide(r.c_str()).get_ptr();
    }
    if (!path.is_empty()) load_skin(path, false);
    apply_geometry();

    if (balance::get() != 0) balance::ensure_dsp();
    eq::sync();
    docking::add(m_wnd);

    // Equalizer and playlist: default below the main window, stacked.
    RECT mrc{};
    GetWindowRect(m_wnd, &mrc);
    m_eq = std::make_unique<EqWindow>();
    m_eq->set_double_size(config::eq_double.get());
    if (config::eq_shade.get()) m_eq->set_shade(true);
    m_eq->create(m_wnd, L"Winamp Equalizer", remember ? static_cast<int>(config::eq_x.get()) : CW_USEDEFAULT,
        remember ? static_cast<int>(config::eq_y.get()) : CW_USEDEFAULT);
    m_eq->set_skin(m_skin.get());
    m_pl = std::make_unique<PlaylistWindow>();
    m_pl->set_double_size(config::pl_double.get());
    int px = remember ? static_cast<int>(config::pl_x.get()) : CW_USEDEFAULT;
    int py = remember ? static_cast<int>(config::pl_y.get()) : CW_USEDEFAULT;
    if (px == CW_USEDEFAULT) {
        // Below the equalizer, whatever its size (shade, double size).
        RECT erc{};
        GetWindowRect(m_eq->hwnd(), &erc);
        px = erc.left;
        py = erc.bottom;
    }
    m_pl->create(m_wnd, L"Winamp Playlist Editor", px, py);
    m_pl->set_skin(m_skin.get());
    m_pl->on_skin_changed();
    // Like Default UI's playlist view: the active playlist's selection is the UI selection.
    m_selection = ui_selection_manager::get()->acquire();
    m_selection->set_playlist_selection_tracking();

    if (config::eq_visible.get()) m_eq->show(true);
    if (config::pl_visible.get()) m_pl->show(true);

    // UI element windows (Elements menu), restored with their placement and element settings.
    const GUID playlist_view = playlist_view_guid();
    for (auto& s : load_element_states()) {
        if (s.guid == playlist_view) continue; // older builds gave it a window of its own
        if (!remember) s.x = s.y = CW_USEDEFAULT;
        ElementPanel* panel = create_element_window(s);
        if (s.visible) panel->window().show(true);
    }

    m_callbacks = std::make_unique<Callbacks>(*this);
    on_track_changed();
    SetTimer(m_wnd, marquee_timer_id, marquee_interval_ms, nullptr);
    update_vis_timer();
    return m_wnd;
}

void MainWindow::destroy() {
    if (!m_wnd) return;
    m_callbacks.reset();
    m_taskbar_buttons.detach();
    save_position();
    // Keep the visibility flags: hiding during teardown would clear them.
    if (m_eq) { m_eq->save_position(); m_eq->destroy(); m_eq.reset(); }
    if (m_pl) { m_pl->save_position(); m_pl->release_element(); m_pl->destroy(); m_pl.reset(); }
    save_element_windows();
    for (auto& w : m_elements) { w->release_element(); w->window().destroy(); }
    m_elements.clear();
    m_selection.release();
    s_instance = nullptr;
    eq::set_listener(nullptr);
    m_drop.detach();
    m_tooltip.destroy();
    docking::remove(m_wnd);
    HWND wnd = m_wnd;
    KillTimer(wnd, marquee_timer_id);
    KillTimer(wnd, vis_timer_id);
    m_vis_running = false;
    m_vis.release();
    m_wnd = nullptr;
    SetWindowLongPtrW(wnd, GWLP_USERDATA, 0);
    DestroyWindow(wnd);
}

LRESULT CALLBACK MainWindow::s_wndproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* self = static_cast<MainWindow*>(cs->lpCreateParams);
        self->m_wnd = wnd;
        SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(wnd, msg, wp, lp);
    LRESULT ret = 0;
    if (self->m_hook && self->m_hook(wnd, msg, wp, lp, &ret)) return ret;
    return self->wndproc(msg, wp, lp);
}

LRESULT MainWindow::wndproc(UINT msg, WPARAM wp, LPARAM lp) {
    if (m_taskbar_buttons.on_message(msg)) return 0;
    switch (msg) {
    case WM_PAINT:
        on_paint();
        return 0;
    case WM_COMMAND:
        if (const Control c = m_taskbar_buttons.on_command(wp); c != Control::none) {
            activate_control(c);
            return 0;
        }
        if (reinterpret_cast<HWND>(lp) == m_choose_skin && m_choose_skin && HIWORD(wp) == BN_CLICKED) {
            ui_control::get()->show_preferences(guids::prefs_page);
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const POINT p = to_skin({ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) });
        // Everything that isn't a control drags the window, like Winamp; double-click on the title bar toggles shade.
        if (!hit(p)) {
            if (msg == WM_LBUTTONDBLCLK && p.y < titlebar_height) set_shade(!m_shade);
            else docking::begin_move(m_wnd, true);
            return 0;
        }
        if (msg == WM_LBUTTONDBLCLK && hit(p)->id == Control::marquee) { player::show_file_info(); return 0; }
        on_lbutton_down(p);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (docking::moving(m_wnd)) { m_tooltip.set(nullptr); docking::move_to_cursor(m_wnd); return 0; }
        const POINT p = to_skin({ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) });
        const ControlRect* r = m_skin && GetCapture() != m_wnd ? hit(p) : nullptr;
        m_tooltip.set(r ? tooltip_text(r->id) : nullptr);
        on_mouse_move(p);
        return 0;
    }
    case WM_LBUTTONUP:
        if (docking::end_move(m_wnd)) { save_positions(); return 0; }
        on_lbutton_up(to_skin({ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }));
        return 0;
    case WM_CAPTURECHANGED:
        if (docking::end_move(m_wnd)) { save_positions(); return 0; }
        if (reinterpret_cast<HWND>(lp) != m_wnd) cancel_drag();
        return 0;
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wp) == m_wnd && LOWORD(lp) == HTCLIENT) {
            POINT p; GetCursorPos(&p); ScreenToClient(m_wnd, &p);
            set_skin_cursor(m_skin.get(), cursor_at(to_skin(p)));
            return TRUE;
        }
        break;
    case WM_MOUSEWHEEL:
        wheel(GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (keyboard_shortcut_manager::get()->on_keydown_auto(wp)) return 0;
        break;
    case WM_CONTEXTMENU: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (msg == WM_CONTEXTMENU && pt.x == -1 && pt.y == -1) {
            RECT rc; GetWindowRect(m_wnd, &rc);
            pt = { rc.left, rc.top };
        } else {
            // Right-click on the visualizer opens its own menu, like Winamp.
            POINT client = pt;
            ScreenToClient(m_wnd, &client);
            const ControlRect* r = hit(to_skin(client));
            if (r && show_control_menu(r->id, pt)) return 0;
        }
        show_context_menu(pt);
        return 0;
    }
    case WM_TIMER:
        if (wp == marquee_timer_id && m_skin) {
            // 5 px per tick like Winamp; paused while the title is dragged and for 10 ticks after.
            if (m_pressed != Control::marquee && config::autoscroll.get()) {
                if (m_marquee_hold > 0) --m_marquee_hold;
                else m_marquee_px += font_char_w;
            }
            invalidate();
            if (m_pl && m_pl->visible() && playback_control::get()->is_paused()) m_pl->invalidate();
        } else if (wp == status_timer_id) {
            KillTimer(m_wnd, status_timer_id);
            if (m_status_timed) { m_status.reset(); m_status_timed = false; invalidate(); }
        } else if (wp == vis_timer_id) {
            on_vis_timer();
        }
        return 0;
    case WM_SIZE:
        update_vis_timer();
        break;
    case WM_ACTIVATE:
        m_active = LOWORD(wp) != WA_INACTIVE;
        invalidate();
        break;
    case WM_DPICHANGED: // only with per-monitor DPI awareness; the size follows the skin, not the suggestion
        apply_scale();
        return 0;
    case WM_WINDOWPOSCHANGING:
        docking::snap(m_wnd, reinterpret_cast<WINDOWPOS*>(lp));
        break;
    case WM_ENTERSIZEMOVE:
        docking::begin_group_move(m_wnd);
        return 0;
    case WM_MOVE:
        docking::group_moved(m_wnd);
        break;
    case WM_EXITSIZEMOVE:
        docking::end_group_move();
        save_positions();
        return 0;
    case WM_CLOSE:
        // Core runs the shutdown sequence, which calls user_interface::shutdown() -> destroy().
        standard_commands::main_exit();
        return 0;
    }
    return DefWindowProcW(m_wnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// painting

void MainWindow::invalidate() {
    if (m_wnd) InvalidateRect(m_wnd, nullptr, FALSE);
    if (m_eq && m_eq->visible() && m_eq->shade()) m_eq->invalidate(); // shows volume/balance
}

void MainWindow::update_title_formats() {
    titleformat_compiler::get()->compile_safe(m_title_script, config::format_main.get());
    if (m_pl) { m_pl->update_title_formats(); m_pl->apply_list_font(); }
}

void MainWindow::apply_display_options() {
    update_title_formats();
    update_title_fonts(); // the playlist font can have changed
    if (m_pl) { m_pl->apply_resize_mode(); m_pl->update_font(); }
    for (auto& w : m_elements) w->apply_resize_mode();
    invalidate_all();
}

void MainWindow::invalidate_all() {
    invalidate();
    if (m_eq) m_eq->invalidate();
    if (m_pl) m_pl->invalidate();
    for (auto& w : m_elements) w->window().invalidate();
}

void MainWindow::set_status(const char* text) {
    m_status = text ? text : "";
    if (m_status_timed) { KillTimer(m_wnd, status_timer_id); m_status_timed = false; }
    invalidate();
}

// Like Winamp, any volume change outside a slider drag shows "Volume: N%" in the song title for a moment.
void MainWindow::on_volume_changed() {
    if (m_wnd && m_pressed == Control::none && (m_status.is_empty() || m_status_timed)) {
        const double v = player::db_to_slider(playback_control::get()->get_volume());
        m_status = pfc::format("Volume: ", static_cast<int>(v * 100 + 0.5), "%");
        m_status_timed = true;
        SetTimer(m_wnd, status_timer_id, status_ms, nullptr);
    }
    invalidate();
}

void MainWindow::wheel(int delta) {
    auto pc = playback_control::get();
    if (delta > 0) pc->volume_up();
    else pc->volume_down();
}

void MainWindow::on_eq_changed() {
    if (m_eq) m_eq->invalidate();
}

void MainWindow::toggle_eq() {
    if (m_eq) m_eq->show(!m_eq->visible());
    invalidate();
}

void MainWindow::toggle_playlist() {
    if (m_pl) m_pl->show(!m_pl->visible());
    invalidate();
}

ElementPanel* MainWindow::create_element_window(ElementState s) {
    // New windows open to the right of the main window.
    if (s.x == CW_USEDEFAULT) {
        RECT mrc{};
        GetWindowRect(m_wnd, &mrc);
        s.x = mrc.right;
        s.y = mrc.top;
    }
    std::unique_ptr<ElementPanel> w = std::make_unique<ElementWindow>(s);
    pfc::string8 name;
    element_name(s.guid, name);
    SkinWindow& wnd = w->window();
    wnd.create(m_wnd, pfc::stringcvt::string_wide_from_utf8(name), s.x, s.y);
    wnd.set_skin(m_skin.get());
    w->on_skin_changed();
    m_elements.push_back(std::move(w));
    return m_elements.back().get();
}

void MainWindow::toggle_element(const GUID& guid) {
    if (guid == pfc::guid_null) return;
    // Playlist views live in the playlist editor: its switch, showing the editor when turned on.
    cui::PanelInfo cui_info;
    if (guid == playlist_view_guid() || (cui::find_panel(guid, &cui_info) && cui_info.playlist)) {
        if (!m_pl) return;
        if (m_pl->hosted_guid() == guid) m_pl->set_use_view(false);
        else m_pl->use_view(guid);
        if (m_pl->is_view_switched()) m_pl->show(true);
        invalidate();
        return;
    }
    for (auto& w : m_elements) {
        if (w->element_guid() == guid) { w->window().show(!w->window().visible()); save_element_windows(); return; }
    }
    ElementState s;
    s.guid = guid;
    // New windows join the others' double size when it applies to all windows.
    s.double_size = config::double_size_all.get() && m_double_size;
    create_element_window(s)->window().show(true);
    save_element_windows();
}

void MainWindow::save_element_windows() {
    std::vector<ElementState> states;
    for (auto& w : m_elements) states.push_back(w->element_state());
    save_element_states(states);
}

void MainWindow::on_paint() {
    layout_placeholder();
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(m_wnd, &ps);
    if (m_skin) {
        const MainState st = build_state();
        render_main(m_canvas, *m_skin, st);
        m_canvas.present(dc, m_scale);
        if (m_scale >= 2 && !m_shade && st.title_font && config::title_font_alt.get())
            draw_title_font(dc, m_scale, m_title_font2x, st);
    } else {
        paint_placeholder(dc);
    }
    EndPaint(m_wnd, &ps);
}

void MainWindow::paint_placeholder(HDC dc) {
    RECT rc; GetClientRect(m_wnd, &rc);
    HBRUSH bg = CreateSolidBrush(RGB(32, 32, 48));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    RECT title = { 0, 0, rc.right, titlebar_height * m_scale };
    HBRUSH tb = CreateSolidBrush(m_active ? RGB(64, 64, 128) : RGB(48, 48, 72));
    FillRect(dc, &title, tb);
    DeleteObject(tb);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0, 230, 0));
    HGDIOBJ old_font = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    RECT text = title;
    if (!m_shade) {
        // Body: text in the upper half, the button below it.
        text = { 0, title.bottom, rc.right, title.bottom + (rc.bottom - title.bottom) / 2 };
    }
    DrawTextW(dc, L"No skin selected", -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old_font);
}

void MainWindow::layout_placeholder() {
    const bool show = !m_skin && !m_shade;
    if (!show) {
        if (m_choose_skin) ShowWindow(m_choose_skin, SW_HIDE);
        return;
    }
    if (!m_choose_skin) {
        m_choose_skin = CreateWindowExW(0, L"BUTTON", L"Choose a skin...", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, m_wnd, nullptr, core_api::get_my_instance(), nullptr);
        if (!m_choose_skin) return;
        SendMessageW(m_choose_skin, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
    }
    RECT rc; GetClientRect(m_wnd, &rc);
    const int top = titlebar_height * m_scale;
    const int body_mid = top + (rc.bottom - top) / 2;
    const int dpi = static_cast<int>(dpi::window_dpi(m_wnd));
    const int bw = MulDiv(110, dpi, USER_DEFAULT_SCREEN_DPI), bh = MulDiv(24, dpi, USER_DEFAULT_SCREEN_DPI);
    SetWindowPos(m_choose_skin, nullptr, (rc.right - bw) / 2, body_mid + 2, bw, bh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

pfc::string8 MainWindow::current_title() {
    pfc::string8 out;
    auto pc = playback_control::get();
    if (pc->is_playing()) {
        player::format_playing_title(out, m_title_script);
        metadb_handle_ptr now;
        if (pc->get_now_playing(now)) m_last_played = now;
    } else {
        auto pm = playlist_manager::get();
        const size_t focus = pm->activeplaylist_get_focus_item();
        if (focus < pm->activeplaylist_get_item_count()) pm->activeplaylist_item_format_title(focus, nullptr, out, m_title_script, nullptr, playback_control::display_level_all);
        else if (m_last_played.is_valid()) m_last_played->format_title(nullptr, out, m_title_script, nullptr); // nothing focused
    }
    return out;
}

MainState MainWindow::build_state() {
    MainState st;
    st.active = m_active || !config::dim_titlebars.get();
    st.clutterbar = config::clutterbar.get();
    st.shade = m_shade;
    st.easter_egg = config::title_easter_egg.get();
    st.always_on_top = m_always_on_top;
    st.double_size = m_double_size;
    st.pressed = m_pressed_inside ? m_pressed : Control::none;
    if (m_pressed == Control::volume || m_pressed == Control::balance || m_pressed == Control::posbar) st.pressed = m_pressed;

    auto pc = playback_control::get();
    if (pc->is_playing()) st.play = pc->is_paused() ? PlayState::paused : PlayState::playing;
    st.volume = m_pressed == Control::volume ? m_drag_value : player::db_to_slider(pc->get_volume());
    st.balance = m_pressed == Control::balance ? m_drag_value : balance::get();
    st.seekable = pc->playback_can_seek();

    double length = 0, pos = 0;
    metadb_handle_ptr track;
    if (st.play != PlayState::stopped && pc->get_now_playing(track)) {
        length = track->get_length();
        pos = pc->playback_get_position();
        if (length > 0) st.position = pos / length;
        st.channels = std::max(0, track_info_int(track, "channels"));
    }
    if (m_pressed == Control::posbar) st.position = m_drag_value;

    const auto order = player::order_state();
    st.shuffle = order.shuffle;
    st.repeat = order.repeat;
    st.eq_on = m_eq && m_eq->visible();
    st.pl_on = m_pl && m_pl->visible();

    // Time: hidden while stopped; blinks while paused.
    const bool blink_off = st.play == PlayState::paused && (GetTickCount64() / 1000) % 2 == 1;
    st.show_time = st.play != PlayState::stopped && !blink_off;
    st.time_blank = blink_off;
    st.time_negative = config::time_remaining.get() && length > 0;
    st.time_seconds = static_cast<int>(st.time_negative ? std::max(0.0, length - pos) : pos);
    if (m_pl) m_pl->set_time(st.show_time, st.time_negative, st.time_seconds);

    st.marquee = !m_status.is_empty() ? m_status.get_ptr() : current_title().get_ptr();
    st.marquee_px = m_status.is_empty() ? m_marquee_px : 0;
    // A held clutterbar button shows its action in the song title, like Winamp.
    if (is_clutter(m_pressed) && m_pressed_inside) {
        switch (m_pressed) {
        case Control::clutter_o: st.marquee = "Options menu"; break;
        case Control::clutter_a: st.marquee = m_always_on_top ? "Disable always on top" : "Enable always on top"; break;
        case Control::clutter_i: st.marquee = "File info box"; break;
        case Control::clutter_d: st.marquee = m_double_size ? "Disable doublesize mode" : "Enable doublesize mode"; break;
        default: st.marquee = "Visualization menu"; break;
        }
        st.marquee_px = 0;
    }
    if (!config::title_bitmap_font.get()) {
        st.title_font = m_title_font;
        title_font_colors(*m_skin, st.title_fg, st.title_bg);
    }
    if (st.play != PlayState::stopped) {
        st.kbps = m_kbps;
        st.khz = m_khz;
    }
    if (m_vis.mode() != VisMode::off && (st.play != PlayState::stopped || m_vis_running)) st.vis = &m_vis;
    return st;
}

// ---------------------------------------------------------------------------------------------
// input

// Hit areas follow Winamp's main window cursor map.
SkinCursor MainWindow::cursor_at(POINT p) const {
    if (m_shade) {
        if (in_rect(p, 254, 3, 262, 12)) return SkinCursor::ws_winbut;
        if (in_rect(p, 244, 3, 253, 12)) return SkinCursor::ws_min;
        if (in_rect(p, 228, 3, 242, 12)) return SkinCursor::ws_posbar;
        if (in_rect(p, 264, 3, 272, 12)) return SkinCursor::ws_close;
        if (in_rect(p, 5, 3, 17, 13)) return SkinCursor::ws_mainmenu;
        return SkinCursor::ws_normal;
    }
    if (in_rect(p, 107, 58, 215, 66)) return SkinCursor::volbal;
    if (in_rect(p, 18, 73, 263, 81)) return SkinCursor::posbar;
    if (in_rect(p, 254, 3, 262, 12)) return SkinCursor::winbut;
    if (in_rect(p, 244, 3, 253, 12)) return SkinCursor::min;
    if (in_rect(p, 264, 3, 272, 12)) return SkinCursor::close;
    if (in_rect(p, 5, 3, 17, 13)) return SkinCursor::mainmenu;
    if (in_rect(p, 0, 0, 275, 13)) return SkinCursor::titlebar;
    if (in_rect(p, 105, 24, 266, 35)) return SkinCursor::songname;
    return SkinCursor::normal;
}

POINT MainWindow::to_skin(POINT client) const {
    return { client.x / m_scale, client.y / m_scale };
}

const ControlRect* MainWindow::hit(POINT p) const {
    if (!m_skin) return nullptr;
    return m_shade ? hit_test(shade_controls, p.x, p.y) : hit_test(normal_controls, p.x, p.y);
}

void MainWindow::save_positions() {
    save_position();
    if (m_eq) m_eq->save_position();
    if (m_pl) m_pl->save_position();
    for (auto& w : m_elements) w->element_state();
}

void MainWindow::on_lbutton_down(POINT p) {
    const ControlRect* r = hit(p);
    if (!r) return;
    if (r->id == Control::posbar && !playback_control::get()->playback_can_seek()) return;
    if (r->id == Control::balance && !balance::enabled()) return;
    m_pressed = r->id;
    m_pressed_inside = true;
    SetCapture(m_wnd);
    if (m_pressed == Control::volume || m_pressed == Control::balance || m_pressed == Control::posbar) {
        // Like Winamp: grabbing the thumb keeps the cursor's offset in it; clicking elsewhere centres it.
        auto pc = playback_control::get();
        int x = 0, w = 0;
        if (m_pressed == Control::volume) {
            x = L::pos_volume.x + static_cast<int>(player::db_to_slider(pc->get_volume()) * L::volume_travel);
            w = L::volume_thumb.w;
        } else if (m_pressed == Control::balance) {
            x = L::pos_balance.x + 12 + static_cast<int>(balance::get() * 127) * 12 / 127;
            w = L::balance_thumb.w;
        } else if (!m_shade) {
            metadb_handle_ptr track;
            double pos = 0;
            if (pc->get_now_playing(track) && track->get_length() > 0) pos = std::clamp(pc->playback_get_position() / track->get_length(), 0.0, 1.0);
            x = L::pos_posbar.x + static_cast<int>(pos * 256) * (L::posbar_bg.w - L::posbar_thumb.w) / 256;
            w = L::posbar_thumb.w;
        } else {
            x = INT_MIN; // shade posbar: the cursor is the thumb's centre
            w = L::shade_posbar_thumb.w;
        }
        m_grab = p.x >= x && p.x < x + w ? p.x - x : w / 2;
        update_slider(p);
    }
    if (m_pressed == Control::marquee) m_marquee_drag_x = p.x;
    invalidate();
}

void MainWindow::on_mouse_move(POINT p) {
    if (m_pressed == Control::none) return;
    if (m_pressed == Control::marquee) {
        // Dragging the title scrolls it by hand, like Winamp.
        m_marquee_px -= p.x - m_marquee_drag_x;
        m_marquee_drag_x = p.x;
        invalidate();
        return;
    }
    if (m_pressed == Control::volume || m_pressed == Control::balance || m_pressed == Control::posbar) {
        update_slider(p);
    } else {
        const ControlRect* r = hit(p);
        // Holding the button down, the clutterbar follows the cursor from one button to the next.
        if (r && is_clutter(m_pressed) && is_clutter(r->id) && r->id != m_pressed) { m_pressed = r->id; invalidate(); }
        const bool inside = r && r->id == m_pressed;
        if (inside != m_pressed_inside) { m_pressed_inside = inside; invalidate(); }
    }
}

void MainWindow::on_lbutton_up(POINT) {
    if (m_pressed == Control::none) return;
    const Control id = m_pressed;
    const bool inside = m_pressed_inside;
    if (id == Control::posbar) {
        auto pc = playback_control::get();
        metadb_handle_ptr track;
        if (pc->playback_can_seek() && pc->get_now_playing(track) && track->get_length() > 0)
            pc->playback_seek(m_drag_value * track->get_length());
    }
    if (id == Control::balance && balance::get() != 0) balance::ensure_dsp();
    if (id == Control::marquee) m_marquee_hold = 10;
    m_pressed = Control::none;
    m_pressed_inside = false;
    m_status.reset();
    ReleaseCapture();
    if (inside && id != Control::volume && id != Control::balance && id != Control::posbar) activate_control(id);
    invalidate();
}

void MainWindow::cancel_drag() {
    if (m_pressed == Control::none) return;
    m_pressed = Control::none;
    m_pressed_inside = false;
    m_status.reset();
    invalidate();
}

void MainWindow::update_slider(POINT p) {
    auto ratio = [&](int x0, int w, int thumb_w) {
        return std::clamp(double(p.x - x0 - m_grab) / double(w - thumb_w), 0.0, 1.0);
    };
    if (m_status_timed) { KillTimer(m_wnd, status_timer_id); m_status_timed = false; }
    switch (m_pressed) {
    case Control::volume: {
        m_drag_value = ratio(L::pos_volume.x, L::volume_travel + L::volume_thumb.w, L::volume_thumb.w);
        playback_control::get()->set_volume(static_cast<float>(player::slider_to_db(m_drag_value)));
        m_status = pfc::format("Volume: ", static_cast<int>(m_drag_value * 100 + 0.5), "%");
        break;
    }
    case Control::balance: {
        double b = ratio(L::pos_balance.x, L::balance_bg.w, L::balance_thumb.w) * 2.0 - 1.0;
        if (GetKeyState(VK_SHIFT) >= 0 && std::abs(b) * 100 < static_cast<double>(config::balance_snap.get())) b = 0; // Shift: no snap
        m_drag_value = b;
        balance::set(b);
        const int pct = static_cast<int>(std::abs(b) * 100 + 0.5);
        m_status = pct == 0 ? pfc::string8("Balance: Center") : pfc::format("Balance: ", pct, "% ", b < 0 ? "Left" : "Right");
        break;
    }
    case Control::posbar: {
        m_drag_value = m_shade ? ratio(L::pos_shade_posbar.x, L::shade_posbar_bg.w, L::shade_posbar_thumb.w)
                               : ratio(L::pos_posbar.x, L::posbar_bg.w, L::posbar_thumb.w);
        metadb_handle_ptr track;
        if (playback_control::get()->get_now_playing(track) && track->get_length() > 0) {
            const double len = track->get_length();
            m_status = pfc::format("Seek to: ", format_time(m_drag_value * len), "/", format_time(len),
                " (", static_cast<int>(m_drag_value * 100 + 0.5), "%)");
        }
        break;
    }
    default:
        return;
    }
    invalidate();
}

void MainWindow::activate_control(Control id) {
    switch (id) {
    case Control::options:
    case Control::clutter_o: {
        const ControlRect* r = m_shade ? find_control(shade_controls, id) : find_control(normal_controls, id);
        POINT pt = { 0, 0 };
        if (r) pt = { r->x * m_scale, (r->y + r->h) * m_scale };
        ClientToScreen(m_wnd, &pt);
        show_context_menu(pt);
        break;
    }
    case Control::minimize: ShowWindow(m_wnd, SW_MINIMIZE); break;
    case Control::shade: set_shade(!m_shade); break;
    case Control::close: PostMessageW(m_wnd, WM_CLOSE, 0, 0); break;
    case Control::clutter_a: set_always_on_top(!m_always_on_top); break;
    case Control::clutter_i: player::show_file_info(); break;
    case Control::clutter_d: toggle_double_size(); break;
    case Control::clutter_v: {
        const ControlRect* r = find_control(normal_controls, id);
        POINT pt = { (r->x + r->w) * m_scale, r->y * m_scale };
        ClientToScreen(m_wnd, &pt);
        show_vis_menu(pt);
        break;
    }
    case Control::vis: // like Winamp, clicking cycles the modes only while something plays
        if (playback_control::get()->is_playing()) set_vis_mode(static_cast<VisMode>((static_cast<int>(m_vis.mode()) + 1) % 3));
        break;
    case Control::prev: player::prev_button(); break;
    case Control::play: player::play(); break;
    case Control::pause: player::pause(); break;
    case Control::stop: player::stop_button(); break;
    case Control::next: player::next_button(); break;
    case Control::eject: player::open_files(); break;
    case Control::shuffle: show_order_menu(true); break;
    case Control::repeat: show_order_menu(false); break;
    case Control::eq: toggle_eq(); break;
    case Control::pl: toggle_playlist(); break;
    case Control::about: ui_control::get()->show_preferences(guids::prefs_page); break;
    case Control::time: config::time_remaining = !config::time_remaining.get(); break;
    default: break;
    }
    invalidate();
}

void MainWindow::show_context_menu(POINT pt, SkinWindow* panel) {
    const HWND owner = panel ? panel->hwnd() : m_wnd;
    const bool shortcuts = standard_config_objects::query_show_keyboard_shortcuts_in_menus();
    HMENU menu = CreatePopupMenu();

    // The clicked window's own actions.
    {
        auto flags = [](bool can, bool on) { return MF_STRING | (can ? 0u : UINT(MF_GRAYED)) | (on ? UINT(MF_CHECKED) : 0u); };
        const bool dbl_can = true, dbl_on = panel ? panel->is_double_size() : m_double_size;
        const bool shade_can = panel ? panel->can_shade() : true, shade_on = panel ? panel->is_shaded() : m_shade;
        AppendMenuW(menu, flags(dbl_can, dbl_on), id_panel_double, L"&Double size");
        AppendMenuW(menu, flags(shade_can, shade_on), id_panel_shade, L"&Windowshade");
        AppendMenuW(menu, flags(panel && panel->can_rename(), false), id_panel_rename, L"&Rename...");
        AppendMenuW(menu, MF_STRING | (panel ? 0 : MF_GRAYED), id_panel_close, L"&Close"); // the main window: Exit below
        if (!panel) AppendMenuW(menu, MF_STRING | (config::autoscroll.get() ? MF_CHECKED : 0), id_autoscroll, L"Autoscroll song &title");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING | (m_eq && m_eq->visible() ? MF_CHECKED : 0), id_toggle_eq, L"E&qualizer");
    AppendMenuW(menu, MF_STRING | (m_pl && m_pl->visible() ? MF_CHECKED : 0), id_toggle_pl, L"Pla&ylist");
    // Elements submenus: foobar2000's UI elements by group, like Default UI's "Replace UI Element" list,
    // then Columns UI's panels by category (when there are any). One id range covers both lists.
    std::vector<ElementInfo> elements = list_elements();
    const size_t dui_count = elements.size();
    for (auto& p : list_cui_panels(elements)) elements.push_back(std::move(p));
    auto fill_elements = [&](HMENU sub, size_t from, size_t to) {
        // One flat list: each group starts with a separator and its name as an unclickable header.
        bool first_group = true;
        pfc::string8 group;
        for (size_t i = from; i < to && i <= id_element_last - id_element_first; ++i) {
            const ElementInfo& e = elements[i];
            if (first_group || e.group != group) {
                if (!first_group) AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
                first_group = false;
                group = e.group;
                AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, menu_label(pfc::stringcvt::string_wide_from_utf8(group).get_ptr()).c_str());
            }
            bool open = false;
            for (auto& w : m_elements) if (w->element_guid() == e.guid && w->window().visible()) open = true;
            if (e.playlist && m_pl) open = m_pl->hosted_guid() == e.guid;
            std::wstring label = menu_label(pfc::stringcvt::string_wide_from_utf8(e.name).get_ptr());
            AppendMenuW(sub, MF_STRING | (open ? MF_CHECKED : 0), id_element_first + i, label.c_str());
        }
    };
    HMENU elements_menu = CreatePopupMenu();
    fill_elements(elements_menu, 0, dui_count);
    if (!dui_count) AppendMenuW(elements_menu, MF_STRING | MF_GRAYED, 0, L"(no UI elements)");
    AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(elements_menu), L"Default UI Ele&ments");
    if (elements.size() > dui_count) {
        HMENU cui_menu = CreatePopupMenu();
        fill_elements(cui_menu, dui_count, elements.size());
        AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(cui_menu), L"Columns &UI Panels");
    }
    AppendMenuW(menu, MF_STRING | (config::lock_ui.get() ? MF_CHECKED : 0), id_lock_ui, L"Loc&k UI");
    // Skins submenu: contents of the skins folder.
    const auto skins = skins_folder::list();
    const std::wstring current = pfc::stringcvt::string_wide_from_utf8(config::skin_path.get()).get_ptr();
    HMENU skins_menu = CreatePopupMenu();
    const size_t max_skins = id_skin_last - id_skin_first + 1;
    // A list taller than the screen wraps into columns instead of scrolling (a scrolled menu always opens at its top).
    size_t per_column = SIZE_MAX;
    {
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) {
            // Themed popup items (Windows 11 especially) are taller than the menu bar metric.
            const int item_h = std::max(1, GetSystemMetrics(SM_CYMENUSIZE) * 3 / 2);
            const int rows = (mi.rcWork.bottom - mi.rcWork.top) / item_h - 3; // room for the folder items below
            per_column = static_cast<size_t>(std::max(8, rows));
        }
    }
    for (size_t i = 0; i < skins.size() && i < max_skins; ++i) {
        const bool sel = m_skin && _wcsicmp(skins[i].path.c_str(), current.c_str()) == 0;
        const UINT brk = i > 0 && i % per_column == 0 ? MF_MENUBARBREAK : 0;
        AppendMenuW(skins_menu, MF_STRING | brk | (sel ? MF_CHECKED : 0), id_skin_first + i, menu_label(skins[i].name).c_str());
    }
    if (skins.empty()) AppendMenuW(skins_menu, MF_STRING | MF_GRAYED, 0, L"(skins folder is empty)");
    AppendMenuW(skins_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(skins_menu, MF_STRING | (m_skin ? 0 : MF_GRAYED), id_reload_skin, L"Re&load skin");
    AppendMenuW(skins_menu, MF_STRING | (skins.empty() ? MF_GRAYED : 0), id_random_skin, L"&Random skin");
    AppendMenuW(skins_menu, MF_STRING, id_choose_skins_folder, L"&Choose skins folder...");
    AppendMenuW(skins_menu, MF_STRING, id_open_skins_folder, L"&Open skins folder in Explorer");
    AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(skins_menu), L"&Skins");
    HMENU vis = CreatePopupMenu();
    append_vis_items(vis);
    AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(vis), L"Visuali&zation");
    // Playlists submenu: fb2k's playlists; picking one makes it active (shown in the playlist editor).
    auto pm = playlist_manager::get();
    HMENU playlists = CreatePopupMenu();
    const size_t pl_count = std::min<size_t>(pm->get_playlist_count(), id_playlist_last - id_playlist_first + 1);
    const size_t pl_active = pm->get_active_playlist();
    for (size_t i = 0; i < pl_count; ++i) {
        pfc::string8 name;
        pm->playlist_get_name(i, name);
        const std::wstring label = menu_label(pfc::stringcvt::string_wide_from_utf8(name).get_ptr());
        AppendMenuW(playlists, MF_STRING | (i == pl_active ? MF_CHECKED : 0), id_playlist_first + i, label.c_str());
    }
    if (!pl_count) AppendMenuW(playlists, MF_STRING | MF_GRAYED, 0, L"(no playlists)");
    AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(playlists), L"Pl&aylists");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    std::vector<mainmenu_manager::ptr> managers;
    for (size_t i = 0; i < std::size(menu_roots); ++i) {
        auto mgr = mainmenu_manager::get();
        mgr->instantiate(*menu_roots[i].guid);
        HMENU sub = CreatePopupMenu();
        const UINT base = static_cast<UINT>((i + 1) * menu_id_stride);
        mgr->generate_menu_win32(sub, base, menu_id_stride - 1, shortcuts ? mainmenu_manager::flag_show_shortcuts : 0);
        AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(sub), menu_roots[i].label);
        managers.push_back(std::move(mgr));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, id_exit, L"E&xit");

    SetForegroundWindow(owner);
    const UINT cmd = track_menu(m_skin.get(), SkinCursor::normal, menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt, owner);
    DestroyMenu(menu);

    switch (cmd) {
    case 0: break;
    case id_panel_double: toggle_double_size(panel); break;
    case id_panel_shade: if (panel) panel->toggle_shade(); else set_shade(!m_shade); break;
    case id_panel_rename: if (panel) panel->rename(); break;
    case id_panel_close: if (panel) panel->show(false); break;
    case id_exit: standard_commands::main_exit(); break;
    case id_lock_ui: config::lock_ui = !config::lock_ui.get(); break;
    case id_autoscroll:
        config::autoscroll = !config::autoscroll.get();
        m_marquee_px = 0;
        m_marquee_hold = 0;
        invalidate();
        break;
    case id_vis_spectrum: set_vis_mode(VisMode::spectrum); break;
    case id_vis_osc: set_vis_mode(VisMode::oscilloscope); break;
    case id_vis_off: set_vis_mode(VisMode::off); break;
    case id_open_skins_folder: skins_folder::open_in_explorer(); break;
    case id_reload_skin: {
        const pfc::string8 path = config::skin_path.get(); // re-read from disk, e.g. after editing the skin
        if (!path.is_empty()) load_skin(path, true);
        break;
    }
    case id_random_skin: {
        const std::wstring r = skins_folder::random(pfc::stringcvt::string_wide_from_utf8(config::skin_path.get()).get_ptr());
        if (!r.empty()) load_skin(pfc::stringcvt::string_utf8_from_wide(r.c_str()), true);
        break;
    }
    case id_choose_skins_folder: {
        std::wstring dir;
        if (skins_folder::browse(m_wnd, skins_folder::path(), dir)) skins_folder::set_path(dir);
        break;
    }
    case id_toggle_eq: toggle_eq(); break;
    case id_toggle_pl: toggle_playlist(); break;
    default:
        if (cmd >= id_element_first && cmd <= id_element_last) {
            const size_t i = cmd - id_element_first;
            if (i < elements.size()) toggle_element(elements[i].guid);
        } else if (cmd >= id_playlist_first && cmd <= id_playlist_last) {
            const size_t i = cmd - id_playlist_first;
            if (i < playlist_manager::get()->get_playlist_count()) playlist_manager::get()->set_active_playlist(i);
        } else if (cmd >= id_skin_first && cmd <= id_skin_last) {
            const size_t i = cmd - id_skin_first;
            // the host: a modern skin switches engines, which destroys this window (later, not under its menu)
            if (i < skins.size()) {
                const std::wstring path = skins[i].path;
                fb2k::inMainThread([path] { ui_host::select_skin(path); });
            }
        } else if (cmd >= menu_id_stride) {
            const size_t idx = cmd / menu_id_stride - 1;
            if (idx < managers.size()) managers[idx]->execute_command(cmd - static_cast<UINT>((idx + 1) * menu_id_stride));
        }
    }
}

void MainWindow::append_vis_items(HMENU menu) {
    const VisMode m = m_vis.mode();
    AppendMenuW(menu, MF_STRING | (m == VisMode::spectrum ? MF_CHECKED : 0), id_vis_spectrum, L"&Spectrum analyzer");
    AppendMenuW(menu, MF_STRING | (m == VisMode::oscilloscope ? MF_CHECKED : 0), id_vis_osc, L"&Oscilloscope");
    AppendMenuW(menu, MF_STRING | (m == VisMode::off ? MF_CHECKED : 0), id_vis_off, L"O&ff");
}

void MainWindow::set_vis_options(const VisOptions& o) {
    config::set_vis_options(o);
    m_vis.set_options(o);
    invalidate();
}

void MainWindow::show_order_menu(bool shuffle) {
    // Menu of fb2k's matching playback orders, opened under the button.
    const auto names = player::orders(shuffle);
    const pfc::string8 active = player::active_order();
    const bool any = shuffle ? player::order_state().shuffle : player::order_state().repeat;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (any ? 0 : MF_CHECKED), 1, L"None");
    for (size_t i = 0; i < names.size(); ++i) {
        const bool sel = strcmp(names[i], active) == 0;
        AppendMenuW(menu, MF_STRING | (sel ? MF_CHECKED : 0), static_cast<UINT_PTR>(i + 2), pfc::stringcvt::string_wide_from_utf8(names[i]).get_ptr());
    }
    const L::Pos pos = shuffle ? L::pos_shuffle : L::pos_repeat;
    const int h = shuffle ? L::shuffle_btn.h : L::repeat_btn.h;
    POINT pt = { pos.x * m_scale, (pos.y + h) * m_scale };
    ClientToScreen(m_wnd, &pt);
    SetForegroundWindow(m_wnd);
    const UINT cmd = track_menu(m_skin.get(), SkinCursor::normal, menu, TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_NONOTIFY, pt, m_wnd);
    DestroyMenu(menu);
    if (cmd == 1) {
        if (any) player::set_order("Default"); // only clears this button's kind of order
    } else if (cmd >= 2 && cmd - 2 < names.size()) {
        player::set_order(names[cmd - 2]);
    }
    invalidate();
}

void MainWindow::show_vis_menu(POINT pt) {
    HMENU menu = CreatePopupMenu();
    append_vis_items(menu);
    SetForegroundWindow(m_wnd);
    const UINT cmd = track_menu(m_skin.get(), SkinCursor::normal, menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt, m_wnd);
    DestroyMenu(menu);
    switch (cmd) {
    case id_vis_spectrum: set_vis_mode(VisMode::spectrum); break;
    case id_vis_osc: set_vis_mode(VisMode::oscilloscope); break;
    case id_vis_off: set_vis_mode(VisMode::off); break;
    default: break;
    }
}

namespace {
// foobar2000's main menu command as a menu item: its name, check state and key binding.
void append_main_command(HMENU menu, UINT id, const GUID& guid) {
    mainmenu_commands::ptr cmd;
    uint32_t index = 0;
    if (!menu_item_resolver::g_resolve_main_command(guid, cmd, index)) return;
    pfc::string8 text;
    uint32_t flags = 0;
    if (!cmd->get_display(index, text, flags)) return;
    pfc::string8 keys;
    if (standard_config_objects::query_show_keyboard_shortcuts_in_menus()
        && keyboard_shortcut_manager::get()->get_key_description_for_action(guid, pfc::guid_null, keys, keyboard_shortcut_manager::TYPE_MAIN, false))
        text << "\t" << keys;
    UINT mf = MF_STRING;
    if (flags & mainmenu_commands::flag_disabled) mf |= MF_GRAYED;
    if (flags & (mainmenu_commands::flag_checked | mainmenu_commands::flag_radiochecked)) mf |= MF_CHECKED;
    AppendMenuW(menu, mf, id, pfc::stringcvt::string_wide_from_utf8(text).get_ptr());
}
}

bool MainWindow::show_control_menu(Control id, POINT pt) {
    using sc = standard_commands;
    enum : UINT { id_start_of_list = 0x100, id_end_of_list, id_elapsed, id_remaining };
    std::vector<GUID> commands; // menu item i + 1
    bool start = false, end = false;
    switch (id) {
    case Control::vis: show_vis_menu(pt); return true;
    case Control::shuffle: show_order_menu(true); return true;
    case Control::repeat: show_order_menu(false); return true;
    case Control::eject: case Control::eq: case Control::pl: return true; // none, like Winamp
    case Control::marquee: {
        // foobar2000's menu for the playing track; while stopped, for the focused playlist entry
        // (the track double-click and the clutterbar's I show), else the main context menu.
        contextmenu_manager::ptr cm;
        contextmenu_manager::g_create(cm);
        const unsigned flags = standard_config_objects::query_show_keyboard_shortcuts_in_menus() ? contextmenu_manager::flag_show_shortcuts : 0;
        if (!cm->init_context_now_playing(flags)) {
            metadb_handle_ptr focus;
            if (!playlist_manager::get()->activeplaylist_get_focus_item_handle(focus)) return false;
            metadb_handle_list items;
            items.add_item(focus);
            cm->init_context_ex(items, flags, contextmenu_item::caller_undefined);
        }
        HMENU menu = CreatePopupMenu();
        cm->win32_build_menu(menu, 1, 0x7FFF);
        SetForegroundWindow(m_wnd);
        const UINT cmd = track_menu(m_skin.get(), SkinCursor::normal, menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt, m_wnd);
        DestroyMenu(menu);
        if (cmd) cm->execute_by_id(cmd - 1);
        return true;
    }
    case Control::time: {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, id_elapsed, L"Time &elapsed");
        AppendMenuW(menu, MF_STRING, id_remaining, L"Time &remaining");
        CheckMenuRadioItem(menu, id_elapsed, id_remaining, config::time_remaining.get() ? id_remaining : id_elapsed, MF_BYCOMMAND);
        SetForegroundWindow(m_wnd);
        const UINT cmd = track_menu(m_skin.get(), SkinCursor::normal, menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt, m_wnd);
        DestroyMenu(menu);
        if (cmd) {
            config::time_remaining = cmd == id_remaining;
            invalidate();
        }
        return true;
    }
    case Control::posbar: {
        auto pc = playback_control::get();
        if (!pc->is_playing() || !pc->playback_can_seek()) return true;
        commands = { sc::guid_seek_back_5s, sc::guid_seek_ahead_5s };
        break;
    }
    case Control::prev: commands = { sc::guid_main_previous, sc::guid_seek_back_5s }; start = true; break;
    case Control::play: commands = { sc::guid_main_play, sc::guid_main_random }; break;
    case Control::pause: commands = { sc::guid_main_pause, sc::guid_main_play_or_pause }; break;
    case Control::stop: commands = { sc::guid_main_stop, sc::guid_main_stop_after_current }; break;
    case Control::next: commands = { sc::guid_main_next, sc::guid_seek_ahead_5s }; end = true; break;
    default: return false;
    }
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < commands.size(); ++i) append_main_command(menu, static_cast<UINT>(i + 1), commands[i]);
    if (start) AppendMenuW(menu, MF_STRING, id_start_of_list, L"&Start of list");
    if (end) AppendMenuW(menu, MF_STRING, id_end_of_list, L"&End of list");
    SetForegroundWindow(m_wnd);
    const UINT cmd = track_menu(m_skin.get(), SkinCursor::normal, menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt, m_wnd);
    DestroyMenu(menu);
    if (cmd == id_start_of_list) player::first_track(false);
    else if (cmd == id_end_of_list) player::first_track(true);
    else if (cmd >= 1 && cmd <= commands.size()) sc::run_main(commands[cmd - 1]);
    invalidate();
    return true;
}

// ---------------------------------------------------------------------------------------------
// visualizer

void MainWindow::set_vis_mode(VisMode mode) {
    m_vis.set_mode(mode);
    config::vis_mode = static_cast<int>(mode);
    if (mode == VisMode::off && m_vis_running) {
        KillTimer(m_wnd, vis_timer_id);
        m_vis_running = false;
    }
    update_vis_timer();
    invalidate();
}

void MainWindow::update_vis_timer() {
    if (!m_wnd) return;
    auto pc = playback_control::get();
    const bool playing = pc->is_playing() && !pc->is_paused();
    if (IsIconic(m_wnd)) {
        if (m_vis_running) KillTimer(m_wnd, vis_timer_id);
        m_vis_running = false;
        m_vis.reset();
        return;
    }
    // Stopping is left to on_vis_timer() so bars can fall off after pause/stop.
    if (playing && m_vis.mode() != VisMode::off && !m_vis_running) {
        SetTimer(m_wnd, vis_timer_id, vis_interval_ms, nullptr);
        m_vis_running = true;
    }
}

void MainWindow::on_vis_timer() {
    auto pc = playback_control::get();
    if (pc->is_playing() && pc->is_paused()) {
        // Winamp freezes the visualizer while paused; resume continues from the frozen state.
        KillTimer(m_wnd, vis_timer_id);
        m_vis_running = false;
        m_vis.freeze();
        return;
    }
    if (!m_vis.tick(pc->is_playing() && !pc->is_paused())) {
        KillTimer(m_wnd, vis_timer_id);
        m_vis_running = false;
        m_vis.reset();
    }
    if (m_vis.take_redraw()) invalidate();
}

// ---------------------------------------------------------------------------------------------
// playback events

// Random skin "on play": a new skin for each new track, but not for playback resumed at startup.
void MainWindow::random_skin_on_play() {
    if (!config::random_skin.get() || !config::random_skin_on_play.get()) return;
    const std::wstring r = skins_folder::random(pfc::stringcvt::string_wide_from_utf8(config::skin_path.get()).get_ptr());
    if (!r.empty()) load_skin(pfc::stringcvt::string_utf8_from_wide(r.c_str()), false);
}

void MainWindow::on_track_changed() {
    metadb_handle_ptr track;
    auto pc = playback_control::get();
    if (pc->get_now_playing(track)) {
        m_kbps = track_info_int(track, "bitrate");
        m_cbr = track_is_cbr(track);
        const int sr = track_info_int(track, "samplerate");
        m_khz = sr > 0 ? (sr + 500) / 1000 : -1;
        pfc::string8 title;
        pc->playback_format_title(nullptr, title, m_caption_script, nullptr, playback_control::display_level_titles);
        uSetWindowText(m_wnd, pfc::format(title, " - foobar2000"));
    }
    m_marquee_px = 0;
    m_marquee_hold = 0;
    invalidate();
}

void MainWindow::on_focus_changed() {
    if (!playback_control::get()->is_playing()) { // another title: scroll it from its start
        m_marquee_px = 0;
        m_marquee_hold = 0;
    }
    invalidate();
}

void MainWindow::on_playback_stopped() {
    m_kbps = m_khz = -1;
    m_marquee_px = 0;
    m_marquee_hold = 0;
    uSetWindowText(m_wnd, "foobar2000");
    invalidate();
}

void MainWindow::on_dynamic_info(const file_info& info) {
    // Winamp shows the bitrate in each frame's header (in_mp3 DecodeThread: SetInfo(br)): a CBR file's never
    // changes. foobar2000's dynamic bitrate is bytes over time per chunk and can differ (335 for a 320 kbps
    // file), so it's taken for VBR tracks only.
    const t_int64 br = info.info_get_bitrate_vbr();
    if (br > 0 && !m_cbr) m_kbps = static_cast<int>(br);
    invalidate();
}

// ---------------------------------------------------------------------------------------------
// window modes

void MainWindow::set_shade(bool on) {
    if (on == m_shade) return;
    m_shade = on;
    config::shade = on;
    cancel_drag();
    apply_geometry();
}

void MainWindow::set_double_size(bool on) {
    if (on == m_double_size) return;
    m_double_size = on;
    config::double_size = on;
    apply_scale();
}

int MainWindow::target_scale() const { return dpi::skin_scale(m_wnd) * (m_double_size ? 2 : 1); }

void MainWindow::apply_scale() {
    const int scale = target_scale();
    if (scale == m_scale) return;
    m_scale = scale;
    update_title_fonts();
    apply_geometry();
}

void MainWindow::toggle_double_size(SkinWindow* source) {
    const bool on = source ? !source->is_double_size() : !m_double_size;
    if (!config::double_size_all.get()) {
        if (source) source->set_double_size(on);
        else set_double_size(on);
    } else {
        docking::begin_relayout(m_wnd);
        set_double_size(on);
        sync_double_size();
        docking::end_relayout();
    }
    save_element_windows();
}

void MainWindow::sync_double_size() {
    const bool on = m_double_size;
    const bool outer = !docking::relayout_active();
    if (outer) docking::begin_relayout(m_wnd);
    if (m_eq) m_eq->set_double_size(on);
    if (m_pl) m_pl->set_double_size(on);
    for (auto& w : m_elements) w->window().set_double_size(on);
    if (outer) docking::end_relayout();
    save_element_windows();
}

void MainWindow::set_always_on_top(bool on) {
    // foobar2000's own View > Always on top; the change comes back through sync_always_on_top.
    config_object::g_set_data_bool(standard_config_objects::bool_ui_always_on_top, on);
}

void MainWindow::sync_always_on_top() {
    const bool on = config_object::g_get_data_bool_simple(standard_config_objects::bool_ui_always_on_top, false);
    if (!m_wnd || on == m_always_on_top) return;
    m_always_on_top = on;
    SetWindowPos(m_wnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    invalidate();
}

void MainWindow::apply_geometry() {
    const int h = m_shade ? L::shade_height : base_height;
    m_canvas.resize(base_width, h);
    RECT before{};
    GetWindowRect(m_wnd, &before);
    const auto docked = docking::docked_to(m_wnd);
    SetWindowPos(m_wnd, nullptr, 0, 0, base_width * m_scale, h * m_scale, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT after{};
    GetWindowRect(m_wnd, &after);
    docking::resized(m_wnd, before, after, docked);
    apply_region();
    invalidate();
}

void MainWindow::apply_region() {
    const std::vector<RegionPolygon>* polys = nullptr;
    if (m_skin) {
        auto& regions = m_skin->regions();
        auto it = regions.find(m_shade ? "windowshade" : "normal");
        if (it != regions.end()) polys = &it->second;
    }
    if (!polys) {
        SetWindowRgn(m_wnd, nullptr, TRUE);
        return;
    }
    std::vector<POINT> points;
    std::vector<INT> counts;
    for (auto& poly : *polys) {
        for (auto pt : poly.points) points.push_back({ pt.x * m_scale, pt.y * m_scale });
        counts.push_back(static_cast<INT>(poly.points.size()));
    }
    HRGN rgn = CreatePolyPolygonRgn(points.data(), counts.data(), static_cast<int>(counts.size()), WINDING);
    if (rgn && !SetWindowRgn(m_wnd, rgn, TRUE)) DeleteObject(rgn); // on success the system owns rgn
}

void MainWindow::save_position() {
    if (!m_wnd || IsIconic(m_wnd)) return;
    RECT rc;
    if (GetWindowRect(m_wnd, &rc)) {
        config::window_x = rc.left;
        config::window_y = rc.top;
    }
}

// ---------------------------------------------------------------------------------------------
// skins

void MainWindow::unload_skin() {
    m_skin.reset();
    config::skin_path = "";
    skin_changed();
}

void MainWindow::skin_changed() {
    m_taskbar_buttons.set_skin(m_skin.get());
    if (m_eq) m_eq->set_skin(m_skin.get());
    if (m_pl) { m_pl->set_skin(m_skin.get()); m_pl->on_skin_changed(); }
    for (auto& w : m_elements) { w->window().set_skin(m_skin.get()); w->on_skin_changed(); }
    update_title_fonts();
    apply_region();
    invalidate_all();
}

bool MainWindow::load_skin(const char* path, bool interactive) {
    try {
        auto skin = Skin::load(path, config::fallback_skin_path.get());
        for (auto& w : skin->warnings()) FB2K_console_formatter() << COMPONENT_NAME ": " << path << ": " << w.c_str();
        m_skin = std::move(skin);
        config::skin_path = path;
        skin_changed();
        return true;
    } catch (const std::exception& e) {
        const pfc::string8 msg = pfc::format("Cannot load skin:\n", path, "\n\n", e.what());
        FB2K_console_formatter() << COMPONENT_NAME ": " << msg;
        if (interactive) popup_message::g_show(msg, COMPONENT_NAME, popup_message::icon_error);
        return false;
    }
}

} // namespace wsz
