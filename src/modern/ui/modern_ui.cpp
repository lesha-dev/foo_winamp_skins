// "Winamp Modern Skins" user interface: runs the modern skin engine (src/modern) on foobar2000.
// One layered window per shown layout, all owned by a hidden application window.
#include "common/stdafx.h"
#include "common/balance_dsp.h"
#include "common/config.h"
#include "common/docking.h"
#include "common/dpi.h"
#include "common/eq.h"
#include "common/guids.h"
#include "common/player.h"
#include "common/playlist_actions.h"
#include "common/skins_folder.h"
#include "common/tooltip.h"
#include "common/hosted_element.h"
#include "common/version.h"
#include "classic/visualizer.h"
#include "classic/taskbar_buttons.h"

#include "modern/engine.h"
#include "modern/objects.h"
#include "modern/list_colors.h"
#include "modern/ui/playlist_list.h"
#include "modern/ui/modern_ui.h"
#include "common/ui_host.h"

#include <shellapi.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

#include <cmath>
#include <filesystem>
#include <map>
#include <deque>
#include <memory>
#include <numeric>

namespace wsz::modern_ui {

using namespace wsz::modern;

namespace {

cfg_string cfg_skin(guids::cfg_modern_skin_path, "");
int g_test_clock = -1; // set_test_clock
int g_test_time = -1;  // set_test_time: the virtual time's target (ms); -1 none, -2 real time
bool g_test_scale_one = false; // set_test_scale_one
bool g_test_msgbox_off = false; // set_test_msgbox_off
cfg_blob cfg_store(guids::cfg_modern_store);

constexpr wchar_t app_class[] = L"foo_winamp_skins_modern_app";
constexpr wchar_t layout_class[] = L"foo_winamp_skins_modern_layout";
// Posted to a layout window when it or a window it owns (the playlist's list, an edit) was activated or
// deactivated: repainted once the active window is settled (objects' inactiveAlpha=).
constexpr UINT active_changed_msg = WM_APP + 0x51;
constexpr UINT edit_focus_msg = WM_APP + 0x5e; // an edit's host: its control takes the focus
constexpr UINT app_activate_msg = WM_APP + 0x52; // app_window_proc: its activation passed on
// For the skin tests (fb2k_capture), to a layout window: where our stand-in frame texture shows (layout_proc).
inline UINT fallback_area_msg() {
    static const UINT m = RegisterWindowMessageW(L"foo_winamp_skins.fallback_area");
    return m;
}
constexpr UINT_PTR tick_timer = 1;
constexpr UINT_PTR viewport_timer = 2; // System.onViewPortChanged, 100 ms after the change (gen_ff's VIEWPORT timer)
constexpr UINT tick_ms = 15;

// --- persistent key/value store (scripts' private settings, window positions) ------------------

class Store {
public:
    void load() {
        m_map.clear();
        auto blob = cfg_store.get();
        if (blob.is_empty()) return;
        const auto* p = static_cast<const uint8_t*>(blob->get_ptr());
        const uint8_t* end = p + blob->size();
        auto rd = [&](std::wstring& out) {
            uint32_t n = 0;
            if (end - p < 4) return false;
            memcpy(&n, p, 4);
            p += 4;
            if (static_cast<size_t>(end - p) < n) return false;
            out = pfc::stringcvt::string_wide_from_utf8(reinterpret_cast<const char*>(p), n).get_ptr();
            p += n;
            return true;
        };
        for (;;) {
            std::wstring k, v;
            if (!rd(k) || !rd(v)) break;
            m_map[k] = v;
        }
    }
    void save() const {
        std::vector<uint8_t> buf;
        auto wr = [&](const std::wstring& s) {
            pfc::stringcvt::string_utf8_from_wide u(s.c_str());
            const uint32_t n = static_cast<uint32_t>(strlen(u.get_ptr()));
            buf.insert(buf.end(), reinterpret_cast<const uint8_t*>(&n), reinterpret_cast<const uint8_t*>(&n) + 4);
            buf.insert(buf.end(), u.get_ptr(), u.get_ptr() + n);
        };
        for (const auto& [k, v] : m_map) {
            wr(k);
            wr(v);
        }
        cfg_store.set(buf.data(), buf.size());
    }
    std::wstring get(const std::wstring& k, const std::wstring& def) const {
        auto it = m_map.find(k);
        return it == m_map.end() ? def : it->second;
    }
    void set(const std::wstring& k, const std::wstring& v) { m_map[k] = v; }
    bool has_prefix(const std::wstring& prefix) const {
        auto it = m_map.lower_bound(prefix);
        return it != m_map.end() && it->first.compare(0, prefix.size(), prefix) == 0;
    }
    // case ignored (container ids: ZDL_GOLD_STACK's main container is "Main")
    bool has_prefix_nocase(const std::wstring& prefix) const {
        for (const auto& [k, v] : m_map)
            if (k.size() >= prefix.size() && _wcsnicmp(k.c_str(), prefix.c_str(), prefix.size()) == 0) return true;
        return false;
    }
    void erase_prefix(const std::wstring& prefix) {
        for (auto it = m_map.lower_bound(prefix); it != m_map.end() && it->first.compare(0, prefix.size(), prefix) == 0;)
            it = m_map.erase(it);
    }

private:
    std::map<std::wstring, std::wstring> m_map;
};

std::wstring wide(const char* s) { return pfc::stringcvt::string_wide_from_utf8(s).get_ptr(); }

// --- vis -------------------------------------------------------------------------------------

// Winamp's VU meter (vu.cpp calcVuData): per 576-sample block, the L2 norm of each channel scaled by
// a loudness-following peak, squared and smoothed (fast attack, slow release), 0..255.
class VuMeter {
public:
    // Winamp computes the level as it decodes, whether a skin reads it or not (classic_vis.cpp calcVuData), so a
    // skin that starts reading while paused gets what was last played: updated every UI tick.
    int get(bool right) const { return m_ok ? m_out[right ? 1 : 0] : 0; }
    void release() { m_stream.release(); }
    void update() {
        if (!m_stream.is_valid()) {
            try {
                visualisation_manager::get()->create_stream(m_stream, 0);
            } catch (...) {
                return;
            }
        }
        auto pc = playback_control::get();
        // paused: the level stays (vu.cpp vu_get: the data at the output time, which doesn't move); foobar2000's
        // stream has no time then. Moved while paused (foobar2000 reports no seek then): Winamp's output takes no
        // data while paused, so nothing is decoded at the new place and vu_get finds no block within 200 ms of it;
        // gen_ff then reads the SA data (wa2core.cpp core_getLeftVuMeter), which has none there either and gives
        // its idle pattern (SA.cpp sa_get: 7 * sin, whose peak truncates to 6): 6 * 16 on both channels.
        if (pc->is_paused()) {
            const double pos = pc->playback_get_position();
            // (from the last place seen playing: the seek can come before the first paused tick)
            if (m_at >= 0 && std::abs(pos - m_at) > 0.2) {
                m_out[0] = m_out[1] = kIdleSaLevel;
                m_ok = true;
            }
            m_at = pos;
            return;
        }
        m_at = pc->is_playing() ? pc->playback_get_position() : -1;
        double t;
        if (!m_stream.is_valid() || !pc->is_playing() || !m_stream->get_absolute_time(t)) {
            m_ok = false;
            return;
        }
        const double block = 576.0 / m_rate;
        if (!m_ok || t < m_done || t - m_done > 0.5) m_done = t - block; // (re)start: the block ending now
        m_ok = true;
        for (int guard = 0; m_done + block <= t && guard < 64; ++guard, m_done += block) {
            if (!m_stream->get_chunk_absolute(m_chunk, m_done, block)) continue;
            if (m_chunk.get_sample_rate()) m_rate = m_chunk.get_sample_rate();
            if (const audio_sample* d = m_chunk.get_data()) feed(d, std::min<size_t>(m_chunk.get_sample_count(), 576), std::max(1u, m_chunk.get_channels()));
        }
    }

private:
    // one block of calcVuData
    void feed(const audio_sample* d, size_t n, unsigned ch) {
        for (int c = 0; c < 2; ++c) {
            const unsigned k = ch > 1 ? unsigned(c) : 0u;
            double sum = 0;
            for (size_t i = 0; i < n; ++i) sum += double(d[i * ch + k]) * d[i * ch + k];
            float rms = float(std::sqrt(sum)); // ippsNorm_L2: not divided by the count
            m_peak[c] = 0.855f * m_peak[c] + 0.095f * rms + 0.5f;
            rms = 10.0f * rms / m_peak[c];
            float db = rms * rms;
            db = db < m_hist[c] ? db * 0.2f + m_hist[c] * 0.8f : db * 0.75f + m_hist[c] * 0.25f;
            m_hist[c] = db;
            m_out[c] = int(std::clamp(db, 0.0f, 255.0f));
        }
    }

    static constexpr int kIdleSaLevel = 96;
    double m_at = -1; // the playback position at the last update
    visualisation_stream_v2::ptr m_stream;
    audio_chunk_impl m_chunk;
    unsigned m_rate = 44100;
    double m_done = 0;
    bool m_ok = false;
    float m_peak[2] = {10.0f, 10.0f}, m_hist[2] = {};
    int m_out[2] = {};
};

class ModernUI;
ModernUI* g_ui = nullptr;

// --- window per layout -------------------------------------------------------------------------

// Wasabi's Keyboard string of the keys held (onForwardOnKeyDown): their names in virtual-key order joined by '+',
// "alt+f" (letters and digits as themselves, lowercase; keys without a name left out). vk: the key just pressed.
std::string wasabi_key_string(WPARAM vk) {
    static const std::pair<int, const char*> names[] = {
        {0x03, "cancel"}, {0x08, "backspace"}, {0x09, "tab"}, {0x0c, "clear"}, {0x0d, "return"}, {0x10, "shift"},
        {0x11, "ctrl"}, {0x12, "alt"}, {0x13, "pause"}, {0x14, "capslock"}, {0x1b, "esc"}, {0x20, "space"},
        {0x21, "pgup"}, {0x22, "pgdn"}, {0x23, "end"}, {0x24, "home"}, {0x25, "left"}, {0x26, "up"}, {0x27, "right"},
        {0x28, "down"}, {0x29, "select"}, {0x2b, "execute"}, {0x2c, "prtscr"}, {0x2d, "insert"}, {0x2e, "del"},
        {0x2f, "help"}, {0x5b, "lwin"}, {0x5c, "rwin"}, {0x5d, "mwin"}, {0x60, "n0"}, {0x61, "n1"}, {0x62, "n2"},
        {0x63, "n3"}, {0x64, "n4"}, {0x65, "n5"}, {0x66, "n6"}, {0x67, "n7"}, {0x68, "n8"}, {0x69, "n9"},
        {0x6a, "numpad_multiply"}, {0x6b, "numpad_add"}, {0x6c, "separator"}, {0x6d, "numpad_substract"},
        {0x6e, "numpad_point"}, {0x6f, "numpad_divide"}, {0x70, "f1"}, {0x71, "f2"}, {0x72, "f3"}, {0x73, "f4"},
        {0x74, "f5"}, {0x75, "f6"}, {0x76, "f7"}, {0x77, "f8"}, {0x78, "f9"}, {0x79, "f10"}, {0x7a, "f11"},
        {0x7b, "f12"}, {0x90, "numlock"}, {0x91, "scroll"}, {0xbb, "equal"}, {0xbd, "minus"}, {0xbf, "slash"},
        {0xf6, "attn"}, {0xfe, "clear"}};
    std::string s;
    for (int i = 1; i < 256; ++i) {
        if (i != int(vk) && !(GetKeyState(i) & 0x8000)) continue;
        std::string n;
        if (i >= 'A' && i <= 'Z') n = char(i + 0x20);
        else if (i >= '0' && i <= '9') n = char(i);
        else
            for (const auto& [k, name] : names)
                if (k == i) n = name;
        if (n.empty()) continue;
        if (!s.empty()) s += '+';
        s += n;
    }
    return s;
}

struct LayoutWindow {
    HWND wnd = nullptr;
    int menus_at_down = 0; // the engine's script_menus when a button went down
    Tooltip tip; // the skin's tooltip="" of the object under the mouse (Options: tooltips)
    Layout* layout = nullptr;
    Surface surface;   // the layout as drawn, in its own pixels
    Surface scaled;    // the window's pixels when the factor isn't 1 (ModernUI::factor), else empty
    const Surface& shown() const { return scaled.width() ? scaled : surface; }
    bool dirty = true;
    // only this area (layout coordinates) to draw again (Engine::invalidate_area: a visualizer): no whole render
    bool area_dirty = false;
    RECT area{};
    // the bitmap UpdateLayeredWindow takes the window's pixels from, kept: an area drawn again copies only its rows
    HDC dib_dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ dib_old = nullptr;
    void* dib_bits = nullptr;
    int dib_w = 0, dib_h = 0;
    void free_dib() {
        if (dib_dc) {
            SelectObject(dib_dc, dib_old);
            DeleteDC(dib_dc);
        }
        if (dib) DeleteObject(dib);
        dib_dc = nullptr;
        dib = nullptr;
        dib_bits = nullptr;
        dib_w = dib_h = 0;
    }
    ~LayoutWindow() { free_dib(); }
    // Where the window shows, per layout pixel (1: drawn), before our playlist area is painted in: the popups over
    // it are clipped to it as Windows clips Winamp's child windows (ModernUI::clip_popup).
    std::vector<uint8_t> shape;
    // mouse
    GuiObject* hover = nullptr;
    Ref<GuiObject> left; // the object the last hover change left (GuiObject::check_state)
    GuiObject* captured = nullptr;
    bool tracking = false;
    // the hovered object released with the pointer already off the window (a Slider: stays_entered_on_release):
    // kept entered past WM_MOUSELEAVE, as Wasabi (no WM_MOUSELEAVE) keeps it until a mouse move reaches the window
    bool hover_kept = false;
    bool in_onmove = false; // firing the layout's onMove (its handler may move the window again)
    enum class Drag { none, move, resize, scale } drag = Drag::none;
    POINT drag_start{};
    RECT drag_rect{};  // the window's at the press (screen pixels)
    SIZE drag_size{};  // the layout's size at the press
    std::string resize_mode;
    bool user_sized = false;   // resized by the user: its size is saved
    // The playlist in the skin's playlist component (an owned popup: layered windows can't show child
    // windows): Winamp's own list, or a playlist view element chosen in the menu.
    struct Embedded {
        Ref<GuiObject> holder;
        HWND wnd = nullptr;
        std::unique_ptr<HostedElement> element;
        std::unique_ptr<PlaylistList> list;
        // Not the playlist: a UI element in its own generic window (element_container), no bar or scrollbar.
        bool playlist = true;
        bool art = false;    // over an <albumart> object (sync_album_art), not the window's content
        bool no_bar = false; // gen_ff's <PlaylistEditor>: the list alone, no command bar
        GUID guid{};
        RECT placed{};        // screen rect last applied
        bool shown = false;
        uint64_t clip = 0, bar_clip = 0, sb_clip = 0; // the shape last given each popup (clip_popup)
        // Winamp's playlist buttons (Add, Rem, Sel, Misc, List): in the frame's LayoutStatus when the
        // component says noshowcmdbar="1" (Winamp moves its command bar there), else under the list.
        HWND bar = nullptr;
        Ref<GuiObject> status;
        RECT bar_layout{};    // layout coordinates
        int bar_pressed = -1; // the button whose menu is open (drawn down)
        RECT bar_placed{};
        bool bar_shown = false;
        uint64_t bar_art = 0; // hash of the skin under the bar (bar_layout) it last copied
        // Skinned vertical scrollbar beside the list, always shown (the element's own one is clipped off); for a
        // PlaylistEditor (a Wasabi ListWnd) only while its rows overflow.
        HWND sb = nullptr;
        RECT sb_layout{};
        RECT sb_placed{};
        bool sb_shown = false;
        uint64_t sb_art = 0; // hash of the skin under the scrollbar (sb_layout)
        RECT list_layout{};   // the list's rect (layout coordinates)
        uint64_t list_art = 0; // no_bar: hash of the skin under the list (list_layout), its background
        int sb_hover = 0, sb_pressed = 0; // SbPart
        int sb_grab = 0;                  // cursor offset inside the dragged thumb
        int sb_last_pos = -1, sb_last_range = -1;
    };
    std::vector<Embedded> embedded;
    bool art_synced = false; // its <albumart> objects got their elements (sync_album_art)
    std::vector<RECT> fallback_area; // fallback_area_msg's answer, counted at its first rect
    // The skin's Edit boxes: a Win32 EDIT each (Wasabi's EditWnd), in an owned popup over the box.
    struct EditHost {
        Ref<GuiObject> obj; // EditBox
        HWND host = nullptr, edit = nullptr;
        WNDPROC prev = nullptr;
        HBRUSH brush = nullptr;
        COLORREF brush_color = CLR_INVALID;
        RECT placed{};
        bool shown = false;
        int rev = -1;
        DWORD style = 0;
        EditBox* box() const { return obj && obj->alive() ? static_cast<EditBox*>(obj.get()) : nullptr; }
    };
    std::vector<std::unique_ptr<EditHost>> edits;
};

constexpr wchar_t host_class[] = L"foo_winamp_skins_modern_host";
constexpr wchar_t edit_host_class[] = L"foo_winamp_skins_modern_edit";
constexpr char playlist_component_guid[] = "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}";

// The first WindowHolder of a layout (an element window's content).
GuiObject* find_window_holder(Group& g) {
    for (const auto& c : g.children) {
        if (dynamic_cast<Placeholder*>(c.get()) && c->is_a(cls::WindowHolder)) return c.get();
        if (auto* sub = dynamic_cast<Group*>(c.get()))
            if (GuiObject* o = find_window_holder(*sub)) return o;
    }
    return nullptr;
}

// A layout's WindowHolders for one of Winamp's windows (hold= / param= / component=): "video", or "library" / "vis"
// (only those that open it themselves, WindowHolderWnd's autoopen, 1 by default: Bento's Media Library tab, its
// Visualization tab and info panel holding AVS).
void find_alias_holders(Group& g, const char* alias, std::vector<GuiObject*>& out) {
    for (const auto& c : g.children) {
        if (auto* sub = dynamic_cast<Group*>(c.get())) {
            find_alias_holders(*sub, alias, out);
            continue;
        }
        if (strcmp(alias, "playlists") == 0) { // a <PlaylistDirectory>
            if (dynamic_cast<PlaylistDirectory*>(c.get())) out.push_back(c.get());
            continue;
        }
        if (!dynamic_cast<Placeholder*>(c.get()) || !c->is_a(cls::WindowHolder)) continue;
        if (strcmp(alias, "video") != 0 && trim(c->get_param("autoopen")) == "0") continue;
        for (const char* p : {"hold", "param", "component"})
            if (window_alias(c->get_param(p)) == alias) {
                out.push_back(c.get());
                break;
            }
    }
}

// A layout's <albumart> objects.
void find_album_art(Group& g, std::vector<GuiObject*>& out) {
    for (const auto& c : g.children) {
        if (c->is_a(cls::AlbumArtLayer)) out.push_back(c.get());
        if (auto* sub = dynamic_cast<Group*>(c.get())) find_album_art(*sub, out);
    }
}

// Containers of UI element windows: "fb2k.element.<guid>".
constexpr char element_prefix[] = "fb2k.element.";
std::string element_container_id(const GUID& g) { return element_prefix + to_lower(pfc::print_guid(g).get_ptr()); }
GUID element_of(const Container* c) {
    if (!c || c->id.rfind(element_prefix, 0) != 0) return pfc::guid_null;
    return pfc::GUID_from_text(c->id.c_str() + strlen(element_prefix));
}

// The playlist editor of skins without one (e.g. Flo): like Winamp, the playlist in the skin's generic
// component frame.
constexpr char fallback_playlist_id[] = "fb2k.playlist";

// The element a layout's WindowHolder shows: an element window's own, else for a script's layout
// (newGroupAsLayout, newDynamicContainer) or a holder a script's onLookForComponent gave (Engine::claimed_alias) the
// one chosen in Options for the Winamp window it names (Official_Mad_Magazine_Skin's video panel, a component of
// guid:{F0816D7B...}).
GUID holder_element(const Engine* e, const Layout& l, const GuiObject& h) {
    if (const GUID g = element_of(l.container); g != pfc::guid_null) return g;
    if (!l.container || (!l.container->script_made && !(e && !e->claimed_alias(&h).empty()))) return pfc::guid_null;
    for (const char* p : {"param", "hold", "component"}) {
        const std::string alias = window_alias(h.get_param(p));
        if (alias == "library" || alias == "vis" || alias == "video") return window_element(alias.c_str());
    }
    return pfc::guid_null;
}

// Component placeholders that ask for the playlist editor.
void find_playlist_holders(Group& g, std::vector<GuiObject*>& out) {
    for (const auto& c : g.children) {
        if (auto* sub = dynamic_cast<Group*>(c.get())) {
            find_playlist_holders(*sub, out);
            continue;
        }
        if (!dynamic_cast<Placeholder*>(c.get()) || !c->is_a(cls::WindowHolder)) continue;
        std::string ref = to_lower(c->get_param("param") + ";" + c->get_param("hold") + ";" + c->get_param("component"));
        if (ref.find(playlist_component_guid) != std::string::npos || ref.find("guid:pl") != std::string::npos)
            out.push_back(c.get());
    }
}

// A container of the playlist's ids that can show it: a layout holding it. Not one built empty (Jessica_Alba_Modern_
// Skin_ver_1's Pledit: its Wasabi:PlaylistFrame:NoStatus is defined by the skin after it, so nothing is made there);
// Winamp's playlist then opens in the skin's generic frame (SkinEmbedder::create: no holder takes it).
bool shows_playlist(const Container& c) {
    for (const auto& l : c.layouts) {
        std::vector<GuiObject*> hs;
        find_playlist_holders(*l, hs);
        if (!hs.empty()) return true;
    }
    return false;
}

// The modern engine, run by the user interface (common/ui_host.cpp) while a modern skin is selected.
class ModernUI : private Host {
public:
    void init(user_interface::HookProc_t hook) {
        g_ui = this;
        m_hook = hook;
        m_callbacks = std::make_unique<Callbacks>(*this); // registering needs fb2k services: not before init
        m_playlists_cb = std::make_unique<PlaylistsCallback>(*this);
        {
            auto aa = now_playing_album_art_notify_manager::get();
            m_art_state = aa->current().is_valid() ? 1 : playback_control::get()->is_playing() ? -1 : 0;
            aa->add(&m_art_notify);
        }
        eq::set_listener([this] {
            if (m_engine) m_engine->on_eq_changed();
            sync_toggle_buttons();
        });
        m_store.load();
        register_classes();
        // the skin windows' owner with the taskbar button (update_owners): shown with a skin, of no size, transparent
        m_app = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT, app_class, L"foobar2000", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX, 0, 0, 0,
                                0, nullptr, nullptr, core_api::get_my_instance(), this);
        if (m_app) {
            SetLayeredWindowAttributes(m_app, 0, 0, LWA_ALPHA);
            // its taskbar thumbnail, peek and Alt+Tab image ours: the main window's (DWM would take one of its
            // owned windows, the bottom one); app_window_proc
            const BOOL on = TRUE;
            DwmSetWindowAttribute(m_app, DWMWA_FORCE_ICONIC_REPRESENTATION, &on, sizeof(on));
            DwmSetWindowAttribute(m_app, DWMWA_HAS_ICONIC_BITMAP, &on, sizeof(on));
            // the preview's Previous, Play, Pause, Stop, Next: neutral glyphs (as the Default UI's), not the skin's
            m_thumb_buttons.attach(m_app);
            m_thumb_buttons.set_neutral(true);
        }
        SetTimer(m_app, tick_timer, tick_ms, nullptr);
        titleformat_compiler::get()->compile_safe(m_title_script, config::format_main.get());
        // Options applied: title formats and the playlist font, live.
        config::add_options_listener(this, [this] {
            titleformat_compiler::get()->compile_safe(m_title_script, config::format_main.get());
            for (auto& [l, w] : m_windows)
                for (auto& e : w->embedded)
                    if (e.list) {
                        e.list->update_title_format();
                        e.list->update_font();
                    }
            update_playlist_view_font();
        });
        load_skin(wide(cfg_skin.get()));
    }

    void shutdown() {
        config::remove_options_listener(this);
        unload_skin();
        if (m_pl_font) DeleteObject(m_pl_font);
        m_pl_font = nullptr;
        m_store.save();
        m_thumb_buttons.detach();
        if (m_app) DestroyWindow(m_app);
        m_app = nullptr;
        m_sa.release();
        m_vu.release();
        now_playing_album_art_notify_manager::get()->remove(&m_art_notify);
        m_callbacks.reset();
        m_playlists_cb.reset();
        eq::set_listener(nullptr);
        g_ui = nullptr;
    }

    void activate() {
        if (m_app && IsIconic(m_app)) ShowWindow(m_app, SW_RESTORE);
        for (auto& [l, w] : m_windows) {
            if (IsIconic(w->wnd)) ShowWindow(w->wnd, SW_RESTORE);
        }
        if (HWND m = main_window()) SetForegroundWindow(m);
    }
    void hide() { minimize(); }
    bool is_visible() {
        HWND m = main_window();
        return m && IsWindowVisible(m) && !IsIconic(m) && !(m_app && IsIconic(m_app));
    }
    // The app window minimized (its taskbar button): the skin windows it owns hidden with it; else the placeholder.
    void minimize() {
        if (m_app && IsWindowVisible(m_app)) ShowWindow(m_app, SW_MINIMIZE);
        else if (HWND m = main_window()) ShowWindow(m, SW_MINIMIZE);
    }

private:
    // --- skin --------------------------------------------------------------------------------

    void load_skin(const std::wstring& path) {
        unload_skin();
        m_skin_path = path;
        if (!path.empty()) {
            try {
                m_engine = std::make_unique<Engine>(static_cast<Host&>(*this), SkinData::load(path));
                if (g_test_clock >= 0) m_engine->set_wall_clock(g_test_clock);
                if (g_test_time != -1) m_engine->use_virtual_time();
                for (const auto& w : m_engine->skin().warnings()) FB2K_console_formatter() << "foo_winamp_skins (modern): " << w.c_str();
#ifdef _DEBUG
                for (const auto& w : m_engine->skin().debug_warnings()) log_debug(w);
#endif
                // As Wasabi: a skin whose main window has no saved position is moved onto the screen
                // as a whole once loaded (SkinParser::centerSkin).
                // (the main container's id with any case, as Wasabi's isMainContainer: ZDL_GOLD_STACK's "Main" was
                // centred again on every load, each time shifted further, its saved place taken as the default one)
                const bool center = !m_store.has_prefix_nocase(L"pos2:" + skin_key() + L"main/");
                m_engine->start();
                if (g_test_scale_one) m_engine->set_every_scale(1.0);
                // the skin's own windows only: Winamp's library/playlist windows (our stand-ins) open after
                m_shown_factor = factor(nullptr);
                if (center) center_skin();
                restore_elements();
                open_playlist_at_start();
                remember_skin(m_engine->skin().file_name());
                // the main window in front of the skin's others once loaded, as in Winamp (they open after it:
                // OrbFace's playlist and Thinger over its buttons)
                for (const auto& [l, w] : m_windows)
                    if (l->shown && w->wnd && l->container && iequals(l->container->id, "main"))
                        SetWindowPos(w->wnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                // loaded and shown at virtual time 0: on to the test's time from here
                if (m_engine->virtual_time()) m_engine->advance_virtual_time(g_test_time >= 0 ? g_test_time / 1000.0 : -1);
            } catch (const std::exception& e) {
                FB2K_console_formatter() << "foo_winamp_skins: cannot load modern skin: " << e.what();
                m_engine.reset();
            }
        }
        if (!m_engine || !main_window()) show_placeholder();
        else show_app_window(true);
    }

    // Wasabi's SkinParser::centerSkin: every shown window moves by (work area size - size of the box
    // around all containers at their default positions, Engine::center_shift) / 2 - not centred when the box doesn't start at 0,0, as in Winamp. Wasabi uses the
    // work area's size only; we add its origin (a taskbar at the left or top).
    void center_skin() {
        RECT wa{};
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) return;
        const POINT d = m_engine->center_shift(wa, [this](const Layout& l) { return SIZE{px(&l, l.width()), px(&l, l.height())}; });
        const int dx = d.x, dy = d.y;
        // As Wasabi, every visible container moves (Layout::move: no onMove), also one a script placed relative to
        // another (Steamed_up's playlist overlay, on its playlist) - unless the move takes a window a script placed off
        // the work area: the script put it on the screen itself (Atomic_v1-1's notifier in the work area's corner)
        for (auto& [l, w] : m_windows) {
            if (!l->shown || !w->wnd) continue;
            if (l->moved_by_script) {
                const int x = l->screen_x + dx, y = l->screen_y + dy;
                if (x < wa.left || y < wa.top || x + px(l, l->width()) > wa.right || y + px(l, l->height()) > wa.bottom)
                    continue;
            }
            l->screen_x += dx;
            l->screen_y += dy;
            SetWindowPos(w->wnd, nullptr, l->screen_x, l->screen_y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            save_pos(*w);
        }
    }

    void unload_skin() {
        if (m_placeholder) {
            DestroyWindow(m_placeholder);
            m_placeholder = nullptr;
        }
        if (!m_engine) return;
        save_open_windows();
        m_unloading = true;
        show_app_window(false); // hidden first: destroying the active skin window activates no other one
        m_last_active = nullptr;
        for (auto& [l, w] : m_windows) destroy_embedded(*w);
        m_engine->stop();
        for (auto& [l, w] : m_windows)
            if (w->wnd) DestroyWindow(w->wnd);
        m_windows.clear();
        m_redock.clear();
        m_bar.closed = {};
        m_engine.reset();
        m_locked_input.clear(); // the unloaded skin's held input
        clear_cursors();
        m_unloading = false;
    }

    // Skin cursors (<cursor id= bitmap= hotspot_x= hotspot_y=>), built on first use.
    void clear_cursors() {
        for (auto& [id, c] : m_cursors)
            if (c) DestroyCursor(c);
        m_cursors.clear();
    }

    HCURSOR skin_cursor(const std::string& id) {
        const std::string key = to_lower(id);
        if (auto it = m_cursors.find(key); it != m_cursors.end()) return it->second;
        HCURSOR& out = m_cursors[key];
        const CursorDef* d = m_engine ? m_engine->skin().cursor(key) : nullptr;
        if (!d) return out;
        const BitmapRef b = m_engine->skin().bitmap(d->bitmap, d->dir);
        if (!b) return out;
        const int cw = b.width(), ch = b.height();
        BITMAPV5HEADER bh{};
        bh.bV5Size = sizeof bh;
        bh.bV5Width = cw;
        bh.bV5Height = -ch;
        bh.bV5Planes = 1;
        bh.bV5BitCount = 32;
        bh.bV5Compression = BI_BITFIELDS;
        bh.bV5RedMask = 0x00FF0000;
        bh.bV5GreenMask = 0x0000FF00;
        bh.bV5BlueMask = 0x000000FF;
        bh.bV5AlphaMask = 0xFF000000;
        void* bits = nullptr;
        HDC dc = GetDC(nullptr);
        HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bh), DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, dc);
        if (!color) return out;
        auto* px = static_cast<uint32_t*>(bits);
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const uint32_t p = b.pixel(x, y); // premultiplied; cursors want straight alpha
                const uint32_t a = p >> 24;
                uint32_t r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, bl = p & 0xFF;
                if (a && a < 255) {
                    r = std::min(255u, r * 255 / a);
                    g = std::min(255u, g * 255 / a);
                    bl = std::min(255u, bl * 255 / a);
                }
                px[size_t(y) * cw + x] = a << 24 | r << 16 | g << 8 | bl;
            }
        HBITMAP mask = CreateBitmap(cw, ch, 1, 1, nullptr);
        ICONINFO ii{};
        ii.fIcon = FALSE;
        ii.xHotspot = static_cast<DWORD>(std::clamp(d->hotspot_x, 0, cw - 1));
        ii.yHotspot = static_cast<DWORD>(std::clamp(d->hotspot_y, 0, ch - 1));
        ii.hbmMask = mask;
        ii.hbmColor = color;
        out = reinterpret_cast<HCURSOR>(CreateIconIndirect(&ii));
        DeleteObject(mask);
        DeleteObject(color);
        return out;
    }

    // An object's cursor= value: a Windows IDC_* name, or (with skinned cursors on) a skin cursor.
    HCURSOR object_cursor(const std::string& id) {
        static const std::pair<const char*, LPCWSTR> system[] = {
            {"idc_arrow", IDC_ARROW},   {"idc_sizens", IDC_SIZENS},   {"idc_sizewe", IDC_SIZEWE},
            {"idc_sizenwse", IDC_SIZENWSE}, {"idc_sizenesw", IDC_SIZENESW}, {"idc_sizeall", IDC_SIZEALL},
            {"idc_ibeam", IDC_IBEAM},   {"idc_wait", IDC_WAIT},       {"idc_cross", IDC_CROSS},
            {"idc_uparrow", IDC_UPARROW}, {"idc_no", IDC_NO},         {"idc_hand", IDC_HAND},
            {"idc_appstarting", IDC_APPSTARTING}, {"idc_help", IDC_HELP},
        };
        const std::string key = to_lower(id);
        for (const auto& [name, idc] : system)
            if (key == name) return LoadCursorW(nullptr, idc);
        return config::skin_cursors.get() ? skin_cursor(key) : nullptr;
    }

    // Size cursor over a resize layer (as Winamp's Layer).
    static LPCWSTR resize_cursor(const std::string& mode) {
        if (mode == "bottomright" || mode == "topleft") return IDC_SIZENWSE;
        if (mode == "bottomleft" || mode == "topright") return IDC_SIZENESW;
        if (mode == "right" || mode == "left") return IDC_SIZEWE;
        if (mode == "bottom" || mode == "top") return IDC_SIZENS;
        return nullptr;
    }

public:
    // Preferences: the skin to use from now on (empty = none).
    void select_skin(const std::wstring& path) { switch_skin(path); }
    Engine* engine() const { return m_engine.get(); }
    // Preferences: another element for the album art.
    void art_element_changed() { album_art_changed(); }
    // Preferences: another element for Winamp's library, video, vis or playlists window: the holders showing one
    // that is no longer the choice (Bento's Media Library and Visualization tabs, its Stored Playlists, a Winamp
    // window's own frame) get the new one, as if first shown
    void window_elements_changed() {
        for (auto& [l, w] : m_windows) {
            Layout* lay = w->layout;
            if (!lay || !m_engine) continue;
            std::map<const GuiObject*, GUID> want; // what sync_embedded would make for each holder now
            for (const char* alias : {"video", "library", "vis", "playlists"}) {
                std::vector<GuiObject*> hs;
                find_alias_holders(*lay, alias, hs);
                for (GuiObject* h : hs) want.emplace(h, window_element(alias));
            }
            auto stale = [&](const LayoutWindow::Embedded& e) {
                if (e.art || e.playlist || !e.holder) return false;
                const auto it = want.find(e.holder.get());
                return (it != want.end() ? it->second : holder_element(m_engine.get(), *lay, *e.holder)) != e.guid;
            };
            auto& v = w->embedded;
            bool any = false;
            for (auto& e : v)
                if (stale(e)) {
                    if (e.element) {
                        m_store.set(element_key(e.guid), hex(e.element->config()));
                        e.element->release();
                    }
                    if (e.wnd) DestroyWindow(e.wnd);
                    any = true;
                }
            if (!any) continue;
            v.erase(std::remove_if(v.begin(), v.end(), stale), v.end());
            sync_embedded(*w);
        }
    }

private:
    void switch_skin(const std::wstring& path) {
        cfg_skin = pfc::stringcvt::string_utf8_from_wide(path.c_str()).get_ptr();
        m_store.save();
        load_skin(path);
    }

    // A small window to reach the menu when no skin is loaded.
    void show_placeholder() {
        if (m_placeholder) return;
        m_placeholder = CreateWindowExW(WS_EX_APPWINDOW, layout_class, L"foobar2000 - Winamp Skins",
                                        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 360, 120,
                                        nullptr, nullptr, core_api::get_my_instance(), nullptr); // unowned: the process's main window
        ShowWindow(m_placeholder, SW_SHOW);
    }

    HWND main_window() const {
        if (m_placeholder) return m_placeholder;
        for (const auto& [l, w] : m_windows)
            if (l->container && iequals(l->container->id, "main") && IsWindowVisible(w->wnd)) return w->wnd;
        for (const auto& [l, w] : m_windows)
            if (IsWindowVisible(w->wnd)) return w->wnd;
        return nullptr;
    }

    // The skin's own windows whose open state is kept per skin: not the main window (always open),
    // the generic component frame or our UI element windows (those are kept by restore_elements).
    static bool keeps_open_state(const Container& c) {
        return !iequals(c.id, "main") && !c.dynamic && !c.layouts.empty() && c.id.rfind(element_prefix, 0) != 0;
    }
    std::wstring open_key(const std::string& id) const { return L"open:" + skin_key() + widen(id); }

    bool initial_visible(const std::string& id, bool def) override {
        const Container* c = m_engine ? m_engine->find_container(id) : nullptr;
        if (!c || !keeps_open_state(*c)) return def;
        const std::wstring saved = m_store.get(open_key(id), L"");
        return saved.empty() ? def : saved == L"1";
    }

    std::wstring layout_key(const std::string& id) const { return L"layout:" + skin_key() + widen(id); }

    std::string initial_layout(const std::string& id) override {
        return pfc::stringcvt::string_utf8_from_wide(m_store.get(layout_key(id), L"").c_str()).get_ptr();
    }

    void save_open_windows() {
        for (const auto& c : m_engine->containers())
            if (keeps_open_state(*c)) m_store.set(open_key(c->id), c->visible ? L"1" : L"0");
        if (const Container* c = m_engine->find_container(fallback_playlist_id))
            m_store.set(open_key(fallback_playlist_id), c->visible ? L"1" : L"0");
    }

    // Window state (positions, sizes, open flags) is kept for the last few skins used; older skins'
    // entries are dropped. The skins' script settings stay.
    static constexpr size_t remembered_skins = 10;
    void remember_skin(const std::wstring& name) {
        std::vector<std::wstring> recent{name};
        const std::wstring list = m_store.get(L"recent_skins", L"");
        for (size_t pos = 0; pos < list.size();) {
            size_t end = list.find(L'|', pos);
            if (end == std::wstring::npos) end = list.size();
            std::wstring n = list.substr(pos, end - pos);
            if (!n.empty() && _wcsicmp(n.c_str(), name.c_str()) != 0) recent.push_back(std::move(n));
            pos = end + 1;
        }
        while (recent.size() > remembered_skins) {
            m_store.erase_prefix(L"pos2:" + recent.back() + L":");
            m_store.erase_prefix(L"open:" + recent.back() + L":");
            m_store.erase_prefix(L"layout:" + recent.back() + L":");
            recent.pop_back();
        }
        std::wstring out;
        for (const auto& n : recent) out += (out.empty() ? L"" : L"|") + n;
        m_store.set(L"recent_skins", out);
    }

    // Per skin; "pos2" so entries saved before positions were per skin are ignored.
    std::wstring pos_key(Layout* l) const {
        return L"pos2:" + skin_key() + (l->container ? widen(l->container->id) : std::wstring()) + L"/" + widen(l->id);
    }

    void initial_place(Layout& l) override {
        int x = l.container && l.container->default_x != -1 ? m_engine->from_script(l.container->default_x) : 0;
        int y = l.container && l.container->default_y != -1 ? m_engine->from_script(l.container->default_y) : 0;
        int sx, sy, sw, sh;
        if (swscanf_s(m_store.get(pos_key(&l), L"").c_str(), L"%d,%d,%d,%d", &sx, &sy, &sw, &sh) == 4) {
            x = sx;
            y = sy;
        }
        l.screen_x = x;
        l.screen_y = y;
        l.placed_at_load = true;
    }

    bool saved_size(Layout& l, int& w, int& h) override {
        if (l.placed_by_switch || l.placed_by_script) return false; // show_layout doesn't take the saved entry either
        int sx, sy, sw, sh;
        if (swscanf_s(m_store.get(pos_key(&l), L"").c_str(), L"%d,%d,%d,%d", &sx, &sy, &sw, &sh) != 4 || sw <= 0 || sh <= 0) return false;
        w = sw;
        h = sh;
        return true;
    }

    // --- Host: windows ---------------------------------------------------------------------------

    void show_layout(Layout* l) override {
        // As Wasabi (container_<name>|active): the shown layout is the one to open with next time.
        if (l->container && !l->container->dynamic && !m_unloading) m_store.set(layout_key(l->container->id), widen(l->id));
        auto& w = m_windows[l];
        if (!w) {
            w = std::make_unique<LayoutWindow>();
            w->layout = l;
            const bool is_main = l->container && iequals(l->container->id, "main");
            // Position as Wasabi's Layout::loadSavedState: saved, else the container's default_x/default_y
            // (any value; -1 = none: 0). A layout switched to takes the old layout's place instead; on
            // skin load the whole skin is then shifted to the screen (center_skin).
            const std::wstring saved = l->placed_by_switch || l->placed_by_script ? std::wstring() : m_store.get(pos_key(l), L"");
            int x = l->container && l->container->default_x != -1 ? m_engine->from_script(l->container->default_x) : 0;
            int y = l->container && l->container->default_y != -1 ? m_engine->from_script(l->container->default_y) : 0;
            // placed at load (initial_place): where that put it, or where the skin's scripts moved it since; or by
            // a script's resize before it opened
            if (l->placed_by_switch || l->placed_at_load || l->placed_by_script) {
                x = l->screen_x;
                y = l->screen_y;
            }
            if (!saved.empty()) {
                int sx, sy, sw, sh;
                if (swscanf_s(saved.c_str(), L"%d,%d,%d,%d", &sx, &sy, &sw, &sh) == 4) {
                    if (!l->placed_at_load) {
                        x = sx;
                        y = sy;
                    }
                    // Size only when the user or a script resized it (saved as -1 otherwise).
                    if (sw > 0 && sh > 0) {
                        if (l->width() <= 0) l->layout_now();
                        l->clamp_size(sw, sh, true);
                        l->set_size(sw, sh);
                        w->user_sized = true;
                    }
                }
            }
            // lockto=: at its x/y inside the layout it's locked to (Layout::updateLockedLayouts)
            if (const Layout* t = m_engine->locked_to(*l); t && t->shown) {
                const POINT p = locked_pos(*l, *t);
                x = p.x;
                y = p.y;
            }
            l->screen_x = x;
            l->screen_y = y;
            l->placed_by_switch = false;
            l->placed_at_load = false;
            l->placed_by_script = false;
            // topmost from the start when it's to be: set later only (apply_always_on_top), a user's Ebonite notifier
            // shown while foobar2000 was minimized stayed under other windows
            w->wnd = CreateWindowExW(WS_EX_LAYERED | (is_main ? 0 : WS_EX_TOOLWINDOW) | (wants_top(*l) ? WS_EX_TOPMOST : 0), layout_class,
                                     l->container ? l->container->name.c_str() : L"", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
                                     x, y, std::max(1, px(l, l->width())), std::max(1, px(l, l->height())),
                                     // owned by the app window, which has the taskbar button (update_owners)
                                     owner_wnd(*l), nullptr,
                                     core_api::get_my_instance(), w.get());
            // nodock=: not one of the windows others snap and dock to (Wasabi's WindowTracker skips it); it still
            // snaps to them and to the screen when moved itself
            if (!l->no_dock && l->lock_to.empty()) docking::add(w->wnd); // a locked one moves only with its target
            set_snap_points(*w);
            w->tip.attach(w->wnd);
        }
        w->dirty = true;
        present(*w);
        ShowWindow(w->wnd, SW_SHOWNOACTIVATE);
        update_owners();
        apply_always_on_top();
        sync_embedded(*w);
        sync_toggle_buttons();
    }

    // As Winamp's: every skin window is owned by one window, the app window, which has the taskbar button (a
    // visible window of no size, see show_app_window). Siblings, a click brings just that one to the front, the
    // main one too (owned by the main window, the others always covered it: OrbFace's buttons under its playlist
    // and Thinger); the taskbar button stays active with any of them; minimizing the app window from the taskbar or
    // the skin hides them all, restoring shows them again; activated from another app they come up together.
    // A layout window's owner: none for noparent=1, the window of its owner= layout (Layout::getCustomOwner), else the
    // app window.
    HWND owner_wnd(const Layout& l) {
        if (l.no_parent) return nullptr;
        if (const Layout* o = m_engine ? m_engine->owner_of(l) : nullptr)
            if (const auto it = m_windows.find(const_cast<Layout*>(o)); it != m_windows.end() && it->second->wnd) return it->second->wnd;
        return m_app;
    }
    // lockto=: a layout's screen position at its x/y inside its target (Layout::updateLockedLayouts), and the
    // layouts locked to `t` moved there
    POINT locked_pos(const Layout& l, const Layout& t) {
        return {l.lock_x == -1 ? l.screen_x : t.screen_x + px(&t, l.lock_x), l.lock_y == -1 ? l.screen_y : t.screen_y + px(&t, l.lock_y)};
    }
    void move_locked(const Layout& t) {
        if (!m_engine) return;
        for (auto& [l, w] : m_windows) {
            if (!w->wnd || !l->shown || m_engine->locked_to(*l) != &t) continue;
            const POINT p = locked_pos(*l, t);
            if (p.x != l->screen_x || p.y != l->screen_y)
                SetWindowPos(w->wnd, nullptr, p.x, p.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    void update_owners() {
        for (const auto& [l, w] : m_windows) {
            if (!w->wnd) continue;
            HWND owner = owner_wnd(*l);
            if (reinterpret_cast<HWND>(GetWindowLongPtrW(w->wnd, GWLP_HWNDPARENT)) != owner)
                SetWindowLongPtrW(w->wnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
        }
    }

    // The app window's title (the taskbar button, Alt+Tab), as the classic skins' main window (and Default UI): the
    // playing track's "[%artist% - ]%title% - foobar2000", else "foobar2000" (not the skin's main window's name,
    // "Main Window" in many skins)
    void update_app_title() {
        if (!m_app) return;
        auto pc = playback_control::get();
        pfc::string8 title = "foobar2000";
        if (metadb_handle_ptr track; pc->get_now_playing(track)) {
            if (!m_app_title_script.is_valid())
                titleformat_compiler::get()->compile_safe(m_app_title_script, "[%artist% - ]%title%");
            pfc::string8 t;
            pc->playback_format_title(nullptr, t, m_app_title_script, nullptr, playback_control::display_level_titles);
            title = pfc::format(t, " - foobar2000");
        }
        uSetWindowText(m_app, title);
    }

    // The app window with the taskbar button while a skin is shown: titled as the main window, at its place and
    // size (the minimize animation; the taskbar's thumbnail takes its shape from it: fit_app_window), transparent
    // and click-through; hidden while no skin is (the placeholder has its own button).
    void show_app_window(bool show) {
        if (!m_app) return;
        if (!show) {
            ShowWindow(m_app, SW_HIDE);
            return;
        }
        update_app_title();
        for (const auto& [l, w] : m_windows)
            if (l->shown && w->wnd && l->container && iequals(l->container->id, "main")) {
                RECT r{};
                GetWindowRect(w->wnd, &r);
                SetWindowPos(m_app, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
                break;
            }
        ShowWindow(m_app, SW_SHOWNA);
    }

    // The main window as shown (its window pixels, premultiplied) with its popups (an embedded playlist, element,
    // their bars, edits: PrintWindow, opaque) and its screen position: the app window's thumbnail and peek.
    bool main_image(Surface& out, POINT& at) {
        LayoutWindow* mw = nullptr;
        for (auto& [l, w] : m_windows)
            if (l->shown && w->wnd && l->container && iequals(l->container->id, "main")) mw = w.get();
        if (!mw || !mw->surface.width()) return false;
        const Surface& src = mw->scaled.width() ? mw->scaled : mw->surface;
        RECT wr{};
        GetWindowRect(mw->wnd, &wr);
        at = {wr.left, wr.top};
        out.resize(src.width(), src.height());
        std::copy(src.data(), src.data() + size_t(src.width()) * src.height(), out.data());
        std::vector<HWND> popups;
        for (auto& e : mw->embedded) {
            if (e.wnd && e.shown) popups.push_back(e.wnd);
            if (e.bar && e.bar_shown) popups.push_back(e.bar);
            if (e.sb && e.sb_shown) popups.push_back(e.sb);
        }
        for (auto& e : mw->edits)
            if (e->host && e->shown) popups.push_back(e->host);
        for (HWND h : popups) {
            RECT r{};
            if (!IsWindowVisible(h) || !GetWindowRect(h, &r)) continue;
            const int pw = r.right - r.left, ph = r.bottom - r.top;
            if (pw <= 0 || ph <= 0) continue;
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = pw;
            bi.bmiHeader.biHeight = -ph;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HDC dc = CreateCompatibleDC(nullptr);
            HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (dib && bits) {
                HGDIOBJ old = SelectObject(dc, dib);
                PrintWindow(h, dc, PW_RENDERFULLCONTENT);
                GdiFlush();
                const uint32_t* px = static_cast<const uint32_t*>(bits);
                for (int y = 0; y < ph; ++y) {
                    const int oy = r.top - wr.top + y;
                    if (oy < 0 || oy >= out.height()) continue;
                    for (int x = 0; x < pw; ++x) {
                        const int ox = r.left - wr.left + x;
                        if (ox >= 0 && ox < out.width()) out.data()[size_t(oy) * out.width() + ox] = px[size_t(y) * pw + x] | 0xFF000000u;
                    }
                }
                SelectObject(dc, old);
            }
            if (dib) DeleteObject(dib);
            DeleteDC(dc);
        }
        return true;
    }

    // The app window at the main window's size (the taskbar thumbnail's shape), when that changes.
    void fit_app_window(LayoutWindow& main) {
        if (!m_app || !IsWindowVisible(m_app) || IsIconic(m_app) || !main.wnd) return;
        RECT a{}, m{};
        GetWindowRect(m_app, &a);
        GetWindowRect(main.wnd, &m);
        if (a.right - a.left != m.right - m.left || a.bottom - a.top != m.bottom - m.top)
            SetWindowPos(m_app, nullptr, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // A 32-bit top-down DIB of a surface (premultiplied alpha, as DWM's iconic bitmaps take it).
    static HBITMAP dib_of(const Surface& s) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = s.width();
        bi.bmiHeader.biHeight = -s.height();
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP b = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (b && bits) std::copy(s.data(), s.data() + size_t(s.width()) * s.height(), static_cast<uint32_t*>(bits));
        return b;
    }

    // A window's popups (its playlists' and elements' hosts, bars, scrollbars, edits) hidden, so sync_embedded
    // places and shows them again with it (Windows hides them with their window when the app is minimized, behind
    // our back: shown still set, never shown again).
    void hide_popups(LayoutWindow& w) {
        auto hide = [](HWND h, bool& shown) {
            if (h) ShowWindow(h, SW_HIDE);
            shown = false;
        };
        for (auto& e : w.embedded) {
            hide(e.wnd, e.shown);
            hide(e.bar, e.bar_shown);
            hide(e.sb, e.sb_shown);
        }
        for (auto& e : w.edits) hide(e->host, e->shown);
    }

    void hide_layout(Layout* l) override {
        auto it = m_windows.find(l);
        if (it == m_windows.end()) return;
        save_pos(*it->second);
        ShowWindow(it->second->wnd, SW_HIDE);
        if (element_of(l->container) != pfc::guid_null) save_elements(); // closed by its frame
        update_owners();
        sync_embedded(*it->second);
        sync_toggle_buttons();
    }

    void focus_layout(Layout& l) override {
        auto it = m_windows.find(&l);
        if (it != m_windows.end() && it->second->wnd && IsWindowVisible(it->second->wnd)) SetFocus(it->second->wnd);
    }

    void forget_layout(Layout* l) override {
        auto it = m_windows.find(l);
        if (it == m_windows.end()) return;
        if (m_last_active == it->second->wnd) m_last_active = nullptr;
        destroy_embedded(*it->second);
        if (it->second->wnd) DestroyWindow(it->second->wnd);
        m_redock.erase({it->first, false});
        m_redock.erase({it->first, true});
        m_windows.erase(it);
        update_owners();
    }

    // Its window active, or a window it owns (our playlist's list and edits sit in owned popups: clicking
    // the list is clicking the window in Winamp).
    bool layout_active(const Layout& l) override {
        auto it = m_windows.find(const_cast<Layout*>(&l));
        const HWND wnd = it != m_windows.end() ? it->second->wnd : nullptr;
        const HWND a = GetActiveWindow();
        return wnd && a && (a == wnd || GetWindow(a, GW_OWNER) == wnd);
    }

    void invalidate(Layout* l) override {
        auto it = m_windows.find(l);
        if (it != m_windows.end()) it->second->dirty = true;
    }
    void invalidate_area(Layout* l, const RECT& r) override {
        auto it = m_windows.find(l);
        if (it == m_windows.end() || r.right <= r.left || r.bottom <= r.top) return;
        LayoutWindow& w = *it->second;
        if (w.dirty) return; // drawn whole anyway
        if (!w.area_dirty) w.area = r;
        else UnionRect(&w.area, &w.area, &r);
        w.area_dirty = true;
    }

    // Our windows over the skin: the playlist bar and scrollbar copy its (now recolored) art, the list
    // takes its colors from it.
    void color_theme_changed() override {
        clear_cursors(); // rebuilt with the new gamma
        const ListColors colors = list_colors();
        for (auto& [l, w] : m_windows) {
            if (l->shown && w->wnd) {
                w->dirty = true;
                present(*w); // the art the bar and scrollbar copy
            }
            for (auto& e : w->embedded) {
                if (e.list) e.list->set_colors(colors);
                if (e.element) style_element(*e.element, e.playlist);
                if (e.bar) InvalidateRect(e.bar, nullptr, FALSE);
                if (e.sb) InvalidateRect(e.sb, nullptr, FALSE);
            }
        }
    }

    void layout_geometry_changed(Layout* l) override {
        auto it = m_windows.find(l);
        if (it == m_windows.end()) return;
        LayoutWindow& w = *it->second;
        // Moved only (a script putting its window back while it's dragged): no redraw of the whole window.
        if (!w.dirty && w.wnd && !IsIconic(w.wnd) && w.surface.width() == l->width() && w.surface.height() == l->height() &&
            w.shown().width() == std::max(1, px(l, l->width()))) {
            RECT r;
            GetWindowRect(w.wnd, &r);
            if (r.left != l->screen_x || r.top != l->screen_y) {
                // its hosted windows too (WM_WINDOWPOSCHANGED finds the layout there already: Ebonite's frame moving
                // its playlist), first as present() does
                sync_embedded(w);
                SetWindowPos(w.wnd, nullptr, l->screen_x, l->screen_y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return;
        }
        w.dirty = true;
        present(w);
    }

    void save_pos(LayoutWindow& w) {
        Layout* l = w.layout;
        wchar_t buf[64];
        if (w.user_sized || l->sized_by_script) swprintf_s(buf, L"%d,%d,%d,%d", l->screen_x, l->screen_y, l->width(), l->height());
        else swprintf_s(buf, L"%d,%d,-1,-1", l->screen_x, l->screen_y);
        m_store.set(pos_key(l), buf);
    }

    void destroy_embedded(LayoutWindow& w) {
        for (auto& e : w.edits) destroy_edit(*e);
        w.edits.clear();
        for (auto& e : w.embedded) {
            if (e.element) {
                const auto& cfg = e.element->config();
                m_store.set(e.playlist ? std::wstring(L"plview") : element_key(e.guid), hex(cfg));
                e.element->release();
            }
            e.list.reset();
            if (e.bar) DestroyWindow(e.bar);
            if (e.sb) DestroyWindow(e.sb);
            if (e.wnd) DestroyWindow(e.wnd);
        }
        w.embedded.clear();
        w.art_synced = false;
    }

    // fb2k::inMainThread for this UI: skipped once it's gone (a skin switch or the UI's stop between the post and the
    // run freed it: a playback status posted then crashed on it)
    std::shared_ptr<char> m_alive = std::make_shared<char>();
    template <class F> void in_main_thread(F f) {
        fb2k::inMainThread([alive = std::weak_ptr<char>(m_alive), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }
    void create_elements_later() {
        if (m_create_posted) return;
        m_create_posted = true;
        in_main_thread([this] {
            if (g_ui != this) return;
            m_create_posted = false;
            m_create_elements = true;
            for (auto& [l, w] : m_windows) sync_embedded(*w);
            m_create_elements = false;
        });
    }

    // Prefs: another element for the album art; the shown windows' <albumart> objects take it.
    void album_art_changed() {
        for (auto& [l, w] : m_windows) {
            auto& v = w->embedded;
            for (auto& e : v)
                if (e.art) {
                    if (e.element) {
                        m_store.set(element_key(e.guid), hex(e.element->config()));
                        e.element->release();
                    }
                    if (e.wnd) DestroyWindow(e.wnd);
                }
            v.erase(std::remove_if(v.begin(), v.end(), [](const LayoutWindow::Embedded& e) { return e.art; }), v.end());
            w->art_synced = false;
            sync_embedded(*w);
        }
    }

    // A hosted window's opacity: its layout's alpha, layered only while below 255 (redrawn when it stops being)
    static void set_host_alpha(HWND h, BYTE a) {
        if (!h) return;
        const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (a == 255) {
            if (!(ex & WS_EX_LAYERED)) return;
            SetWindowLongPtrW(h, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
            RedrawWindow(h, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
            return;
        }
        if (!(ex & WS_EX_LAYERED)) SetWindowLongPtrW(h, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        BYTE cur = 0;
        DWORD flags = 0;
        if ((ex & WS_EX_LAYERED) && GetLayeredWindowAttributes(h, nullptr, &cur, &flags) && (flags & LWA_ALPHA) && cur == a) return;
        SetLayeredWindowAttributes(h, 0, a, LWA_ALPHA);
    }

    // The skin's album art (Wasabi's AlbumArt, <albumart>): the element chosen in Options (Default UI's Album
    // Art by default) over each object, as an element window's content. Not in skintest's foobar2000 captures
    // (g_test_clock), compared with Winamp's.
    void sync_album_art(LayoutWindow& w) {
        Layout* l = w.layout;
        if (w.art_synced || !l->shown || m_unloading || g_test_clock >= 0) return;
        w.art_synced = true;
        const GUID g = window_element("albumart");
        if (g == pfc::guid_null) return;
        std::vector<GuiObject*> arts;
        find_album_art(*l, arts);
        for (GuiObject* h : arts) {
            LayoutWindow::Embedded e;
            e.holder = h;
            e.playlist = false;
            e.art = true;
            e.guid = g;
            e.wnd = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, w.wnd, nullptr,
                                    core_api::get_my_instance(), nullptr);
            e.element = std::make_unique<HostedElement>(g, unhex(m_store.get(element_key(g), L"")));
            style_element(*e.element, false);
            w.embedded.push_back(std::move(e));
        }
    }

    static std::wstring hex(const std::vector<uint8_t>& v) {
        static const wchar_t d[] = L"0123456789abcdef";
        std::wstring s;
        for (uint8_t b : v) {
            s += d[b >> 4];
            s += d[b & 15];
        }
        return s;
    }
    static std::vector<uint8_t> unhex(const std::wstring& s) {
        std::vector<uint8_t> v;
        auto n = [](wchar_t c) { return c <= L'9' ? c - L'0' : c - L'a' + 10; };
        for (size_t i = 0; i + 1 < s.size(); i += 2) v.push_back(uint8_t(n(s[i]) * 16 + n(s[i + 1])));
        return v;
    }

    // Creates the playlist popups on first show and keeps them over their placeholders.
    static void collect_edits(Group& g, std::vector<EditBox*>& out) {
        for (const auto& c : g.children) {
            if (auto* e = dynamic_cast<EditBox*>(c.get())) out.push_back(e);
            else if (auto* sub = dynamic_cast<Group*>(c.get())) collect_edits(*sub, out);
        }
    }

    static void destroy_edit(LayoutWindow::EditHost& e) {
        if (e.host && IsWindow(e.host)) DestroyWindow(e.host); // its EDIT with it
        if (e.brush) DeleteObject(e.brush);
        e.host = e.edit = nullptr;
        e.brush = nullptr;
    }

    static DWORD edit_style(const EditBox& b) {
        // EditWnd::onInit
        return WS_CHILD | WS_VISIBLE | (b.autohscroll ? ES_AUTOHSCROLL : 0) | (b.multiline ? ES_MULTILINE | ES_AUTOVSCROLL : 0) |
               (b.password ? ES_PASSWORD : 0) | (b.vscroll ? WS_VSCROLL : 0);
    }

    void sync_edits(LayoutWindow& w) {
        Layout* l = w.layout;
        std::vector<EditBox*> found;
        if (l->shown && !m_unloading) collect_edits(*l, found);
        auto& v = w.edits;
        for (auto it = v.begin(); it != v.end();) {
            EditBox* b = (*it)->box();
            if (b && std::find(found.begin(), found.end(), b) != found.end() && (*it)->style == edit_style(*b)) {
                ++it;
                continue;
            }
            destroy_edit(**it);
            it = v.erase(it);
        }
        for (EditBox* b : found) {
            if (std::any_of(v.begin(), v.end(), [&](const auto& e) { return e->box() == b; })) continue;
            auto e = std::make_unique<LayoutWindow::EditHost>();
            e->obj = b;
            e->style = edit_style(*b);
            e->host = CreateWindowExW(WS_EX_TOOLWINDOW, edit_host_class, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, w.wnd,
                                      nullptr, core_api::get_my_instance(), nullptr);
            if (!e->host) continue;
            e->edit = CreateWindowExW(0, L"EDIT", L"", e->style, 0, 0, 1, 1, e->host, HMENU(1), core_api::get_my_instance(), nullptr);
            if (!e->edit) {
                destroy_edit(*e);
                continue;
            }
            SetWindowLongPtrW(e->host, GWLP_USERDATA, LONG_PTR(e.get()));
            SetWindowLongPtrW(e->edit, GWLP_USERDATA, LONG_PTR(e.get()));
            e->prev = WNDPROC(SetWindowLongPtrW(e->edit, GWLP_WNDPROC, LONG_PTR(s_edit_proc)));
            SendMessageW(e->edit, WM_SETFONT, WPARAM(GetStockObject(ANSI_VAR_FONT)), FALSE);
            SendMessageW(e->edit, EM_LIMITTEXT, 0x7ffe - 2, 0);
            v.push_back(std::move(e));
        }
        for (auto& e : v) {
            EditBox* b = e->box();
            if (!b) continue;
            if (e->rev != b->text_rev) {
                e->rev = b->text_rev;
                SetWindowTextW(e->edit, b->text.c_str());
            }
            if (b->select_all) {
                b->select_all = false;
                PostMessageW(e->edit, EM_SETSEL, 0, -1);
            }
            if (const COLORREF bg = b->background(); bg != e->brush_color) {
                if (e->brush) DeleteObject(e->brush);
                e->brush = CreateSolidBrush(bg);
                e->brush_color = bg;
                InvalidateRect(e->host, nullptr, TRUE);
                InvalidateRect(e->edit, nullptr, TRUE);
            }
            const RECT r = b->box_rect();
            const bool show = l->shown && IsWindowVisible(w.wnd) && !IsIconic(w.wnd) && b->is_visible() && r.right > r.left &&
                              r.bottom > r.top;
            if (!show) {
                b->take_focus = false;
                if (e->shown) ShowWindow(e->host, SW_HIDE);
                e->shown = false;
                continue;
            }
            // posted: an edit losing the focus can run a script (autoenter), which can remove edits
            if (std::exchange(b->take_focus, false)) PostMessageW(e->host, edit_focus_msg, 0, 0);
            const RECT target = to_screen(*l, r);
            if (e->shown && EqualRect(&target, &e->placed)) continue;
            SetWindowPos(e->host, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            // EditWnd::onResize: the control 1 px inside its window on every side, the border filled with the
            // background (EditWnd::onPaint; WM_ERASEBKGND here): -MfS3-'s address text 1 px right and down
            MoveWindow(e->edit, 1, 1, std::max(0, int(target.right - target.left) - 2), std::max(0, int(target.bottom - target.top) - 2), TRUE);
            e->placed = target;
            e->shown = true;
        }
    }

    static LayoutWindow::EditHost* edit_host_of(HWND wnd) {
        return reinterpret_cast<LayoutWindow::EditHost*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
    }

    // EditWnd::wndProc: colors and the control's notifications.
    static LRESULT CALLBACK s_edit_host_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_ACTIVATE)
            if (HWND owner = GetWindow(wnd, GW_OWNER)) PostMessageW(owner, active_changed_msg, 0, 0);
        LayoutWindow::EditHost* e = edit_host_of(wnd);
        EditBox* b = e ? e->box() : nullptr;
        if (!b) return DefWindowProcW(wnd, msg, wp, lp);
        switch (msg) {
        case edit_focus_msg:
            if (e->shown) SetFocus(e->edit);
            return 0;
        case WM_ERASEBKGND: {
            RECT r{};
            GetClientRect(wnd, &r);
            FillRect(HDC(wp), &r, e->brush ? e->brush : HBRUSH(GetStockObject(BLACK_BRUSH)));
            return 1;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            HDC dc = HDC(wp);
            SetTextColor(dc, b->foreground());
            SetBkColor(dc, b->background());
            return LRESULT(e->brush ? e->brush : GetStockObject(BLACK_BRUSH));
        }
        case WM_COMMAND:
            if (HWND(lp) != e->edit) break;
            switch (HIWORD(wp)) {
            case EN_CHANGE: {
                Ref<GuiObject> keep(e->obj);
                const int n = GetWindowTextLengthW(e->edit);
                std::wstring t(size_t(n) + 1, L'\0');
                t.resize(size_t(GetWindowTextW(e->edit, t.data(), n + 1)));
                SetTimer(wnd, 1, 350, nullptr); // EditWnd's IDLETIME
                b->edited(t);
                return 0;
            }
            case EN_SETFOCUS:
                if (b->autoselect) SendMessageW(e->edit, EM_SETSEL, 0, -1);
                return 0;
            case EN_KILLFOCUS: // EditWnd::onLoseFocus: autoenter fakes an Enter
                if (b->autoenter) {
                    Ref<GuiObject> keep(e->obj);
                    b->enter();
                }
                return 0;
            }
            break;
        case WM_TIMER:
            if (wp == 1) {
                KillTimer(wnd, 1);
                Ref<GuiObject> keep(e->obj);
                b->idle();
                return 0;
            }
            break;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    // EditWnd::editWndProc: Enter and Escape.
    static LRESULT CALLBACK s_edit_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        LayoutWindow::EditHost* e = edit_host_of(wnd);
        if (!e || !e->prev) return DefWindowProcW(wnd, msg, wp, lp);
        const WNDPROC prev = e->prev;
        if (msg == WM_CHAR) {
            EditBox* b = e->box();
            if (wp == VK_RETURN) {
                if (b) {
                    Ref<GuiObject> keep(e->obj);
                    b->enter();
                }
                return 0;
            }
            if (wp == VK_ESCAPE && b) {
                Ref<GuiObject> keep(e->obj);
                b->abort();
            } else if (wp == VK_TAB && b && b->multiline) {
                return 0;
            }
        }
        return CallWindowProcW(prev, wnd, msg, wp, lp);
    }

    void sync_embedded(LayoutWindow& w) {
        Layout* l = w.layout;
        sync_edits(w);
        // the window's content (an element, playlists), made once: not counting the album art's
        const auto no_content = [&w] {
            return std::none_of(w.embedded.begin(), w.embedded.end(), [](const LayoutWindow::Embedded& e) { return !e.art; });
        };
        if (no_content() && l->shown && !m_unloading)
            if (GuiObject* h = find_window_holder(*l))
                if (const GUID g = holder_element(m_engine.get(), *l, *h); g != pfc::guid_null) {
                    LayoutWindow::Embedded e;
                    e.holder = h;
                    e.playlist = false;
                    e.guid = g;
                    e.wnd = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, w.wnd, nullptr,
                                            core_api::get_my_instance(), nullptr);
                    // created once its window is shown at its size (below), as in the classic skin's
                    // element windows: the Console didn't lay out its controls when created hidden
                    e.element = std::make_unique<HostedElement>(g, unhex(m_store.get(element_key(g), L"")));
                    style_element(*e.element, false);
                    w.embedded.push_back(std::move(e));
                }
        if (no_content() && l->shown && !m_unloading) {
            std::vector<GuiObject*> holders;
            find_playlist_holders(*l, holders);
            const GUID view = hosted_view();
            for (GuiObject* h : holders) {
                LayoutWindow::Embedded e;
                e.holder = h;
                e.wnd = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, w.wnd, nullptr,
                                        core_api::get_my_instance(), nullptr);
                if (view != pfc::guid_null) {
                    e.element = std::make_unique<HostedElement>(view, unhex(m_store.get(L"plview", L"")));
                    style_element(*e.element, true);
                    if (!e.element->create(e.wnd)) e.element.reset();
                } else {
                    e.list = std::make_unique<PlaylistList>();
                    e.list->set_colors(list_colors());
                    e.list->on_menu = [this, l](POINT pt) { show_menu(pt, l); };
                    if (h->tag == "playlisteditor") {
                        // a Wasabi ListWnd: its background bitmap over the skin under it; its scrollbar only when needed
                        LayoutWindow* wp = &w;
                        const HWND host = e.wnd;
                        e.list->paint_backdrop = [this, wp, host](HDC dc, int pw, int ph) {
                            for (const auto& x : wp->embedded) {
                                if (x.wnd != host) continue;
                                const RECT& r = x.list_layout;
                                Surface sf;
                                copy_layout(wp, r, std::max<int>(1, r.right - r.left), std::max<int>(1, r.bottom - r.top), sf);
                                // ScrlBkgWnd::drawBackground: the list background bitmap tiled (Shark_by_HH's
                                // studio.list.background); a skin without one gets Winamp's system element, a tile of
                                // opaque black in Display Backgrounds (StripAmp's box is black in Winamp)
                                if (m_engine) {
                                    BitmapRef lb = m_engine->skin().bitmap("wasabi.list.background");
                                    if (!lb) lb = m_engine->skin().bitmap("studio.list.background");
                                    if (lb) {
                                        sf.tile(lb, RECT{0, 0, sf.width(), sf.height()});
                                    } else {
                                        const COLORREF k = m_engine->skin().filter_color(RGB(0, 0, 0), "display backgrounds");
                                        sf.fill(RECT{0, 0, sf.width(), sf.height()}, premul(255, GetRValue(k), GetGValue(k), GetBValue(k)));
                                    }
                                }
                                const int sw = g_ui ? g_ui->px(wp->layout, r.right) - g_ui->px(wp->layout, r.left) : sf.width();
                                const int sh = g_ui ? g_ui->px(wp->layout, r.bottom) - g_ui->px(wp->layout, r.top) : sf.height();
                                if (sw != sf.width() || sh != sf.height()) {
                                    Surface big;
                                    big.scaled_from(sf, std::max(1, sw), std::max(1, sh));
                                    blit(dc, big);
                                } else {
                                    blit(dc, sf);
                                }
                                return;
                            }
                            (void)pw;
                            (void)ph;
                        };
                        e.list->on_changed = [this, l] { invalidate(l); };
                    }
                    if (!e.list->create(e.wnd)) e.list.reset();
                }
                e.bar = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP, 0, 0, 1, 1, w.wnd, nullptr,
                                        core_api::get_my_instance(), nullptr);
                e.sb = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP, 0, 0, 1, 1, w.wnd, nullptr,
                                       core_api::get_my_instance(), nullptr);
                SetTimer(e.sb, sb_poll_timer, 100, nullptr); // follows the list's own scrolling
                // gen_ff adds the playlist's commands to its layout's status bar whatever noshowcmdbar says
                // (Wasabi stores it but never reads it).
                e.no_bar = h->tag == "playlisteditor";
                if (!e.no_bar) e.status = find_layout_status(*l);
                if (e.status) e.status->invalidate(); // its background now leaves room for the buttons
                w.embedded.push_back(std::move(e));
            }
            for (auto& e : w.embedded) { // for painting the bar and the scrollbar
                SetWindowLongPtrW(e.bar, GWLP_USERDATA, LONG_PTR(&w));
                SetWindowLongPtrW(e.sb, GWLP_USERDATA, LONG_PTR(&w));
            }
        }
        // Video, Media Library and AVS holders in any window (Winamp_Modern's video drawer, in its static main window;
        // Bento's Media Library and Visualization tabs) and <PlaylistDirectory> objects (Bento's Stored Playlists): the
        // element chosen in Preferences, shown and hidden with the holder (made when it first shows)
        if (l->shown && !m_unloading)
            for (const char* alias : {"video", "library", "vis", "playlists"}) {
                std::vector<GuiObject*> holders;
                find_alias_holders(*l, alias, holders);
                for (GuiObject* h : holders) {
                    if (std::any_of(w.embedded.begin(), w.embedded.end(), [h](const LayoutWindow::Embedded& x) { return x.holder.get() == h; }))
                        continue;
                    const GUID g = window_element(alias);
                    if (g == pfc::guid_null) break;
                    LayoutWindow::Embedded e;
                    e.holder = h;
                    e.playlist = false;
                    e.guid = g;
                    e.wnd = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, w.wnd, nullptr,
                                            core_api::get_my_instance(), nullptr);
                    e.element = std::make_unique<HostedElement>(g, unhex(m_store.get(element_key(g), L"")));
                    style_element(*e.element, false);
                    w.embedded.push_back(std::move(e));
                }
        }
        sync_album_art(w);
        const SbArt art = sb_art();
        for (auto& e : w.embedded) {
            GuiObject* h = e.holder.get();
            bool show = l->shown && IsWindowVisible(w.wnd) && !IsIconic(w.wnd) && h->alive() && h->is_visible() &&
                        h->width() > 0 && h->height() > 0;
            // album art faded out by the skin (Ebonite's SC-Cover fades between two): the element can't fade, it hides
            if (e.art && show)
                for (const GuiObject* o = h; o; o = o->parent())
                    if (o->alpha <= 0) {
                        show = false;
                        break;
                    }
            RECT list = h->rect();
            // Only real changes: repositioning on every skin redraw made the list blink.
            auto place = [&](HWND wnd, const RECT& r, RECT& placed, bool& shown, bool want) {
                if (!want || r.right <= r.left || r.bottom <= r.top) {
                    if (shown) ShowWindow(wnd, SW_HIDE);
                    shown = false;
                    return false;
                }
                const RECT target = to_screen(*l, r);
                if (shown && EqualRect(&target, &placed)) return false;
                const bool resized = (target.right - target.left) != (placed.right - placed.left) ||
                                     (target.bottom - target.top) != (placed.bottom - placed.top);
                SetWindowPos(wnd, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                placed = target;
                shown = true;
                return resized;
            };
            if (!e.playlist) { // an element window: the element fills the holder
                const bool resized = place(e.wnd, list, e.placed, e.shown, show);
                if (e.shown) clip_popup(w, e.wnd, list, e.clip);
                bool created = false;
                if (e.element && e.shown && !e.element->hwnd()) {
                    if (m_create_elements) {
                        created = e.element->create(e.wnd);
                        if (!created) e.element.reset();
                    } else {
                        create_elements_later();
                    }
                }
                if ((resized || created) && e.element) {
                    e.element->set_rect(RECT{0, 0, px(w.layout, list.right) - px(w.layout, list.left), px(w.layout, list.bottom) - px(w.layout, list.top)});
                    RedrawWindow(e.wnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN); // in step with the skin
                }
                continue;
            }
            GuiObject* st = e.status.get();
            const bool in_status = st && st->alive() && st->is_visible() && st->width() > 0 && st->height() > 0;
            // Winamp's buttons are commands in the frame's status bar only (gen_ff hosts its playlist window with
            // its own button bar cut off, wa2wndembed.cpp): without a status bar there are none, the list fills
            // the holder.
            const bool has_bar = !e.no_bar && in_status;
            const RECT bar = has_bar ? st->rect() : RECT{list.left, list.bottom, list.right, list.bottom};
            e.bar_layout = bar;
            RECT sb = list;
            sb.right = list.right - art.margin;
            sb.left = std::max(list.left, sb.right - art.width);
            const bool want_sb = !e.no_bar || (e.list && e.list->overflows());
            if (want_sb) list.right = std::max(list.left, sb.left - art.gap);
            e.sb_layout = sb;
            e.list_layout = list;
            if (place(e.wnd, list, e.placed, e.shown, show)) {
                // wider than the popup: the list's own scrollbar is clipped off
                const RECT r{0, 0, px(w.layout, list.right) - px(w.layout, list.left) + GetSystemMetrics(SM_CXVSCROLL), px(w.layout, list.bottom) - px(w.layout, list.top)};
                if (e.element) e.element->set_rect(r);
                if (e.list) e.list->set_rect(r);
                RedrawWindow(e.wnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
            }
            if (place(e.bar, bar, e.bar_placed, e.bar_shown, show && has_bar)) InvalidateRect(e.bar, nullptr, FALSE);
            if (place(e.sb, sb, e.sb_placed, e.sb_shown, show && want_sb)) InvalidateRect(e.sb, nullptr, FALSE);
            if (e.shown) clip_popup(w, e.wnd, list, e.clip);
            if (e.bar_shown) clip_popup(w, e.bar, bar, e.bar_clip);
            if (e.sb_shown) clip_popup(w, e.sb, sb, e.sb_clip);
            // A holder can overlap its status bar (Pink_Alicia_Moore, The_Ninja_Star): the list and its scrollbar are on top
            // there, as Winamp's playlist window is over the status bar's buttons. Set, not left to the popups' creation
            // and activation order.
            for (HWND over : {e.wnd, e.sb})
                if (e.bar_shown && IsWindowVisible(over) && is_above(e.bar, over))
                    SetWindowPos(e.bar, over, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    // Whether window a is above window b in z-order.
    static bool is_above(HWND a, HWND b) {
        for (HWND h = GetWindow(b, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV))
            if (h == a) return true;
        return false;
    }

    // The frame's status bar (LayoutStatus) in the layout, if any; not one for the system buttons only
    // (includeonly="{system}", e.g. a frame's sysmenu).
    static GuiObject* find_layout_status(Group& g) {
        for (const auto& c : g.children) {
            if (c->is_a(cls::LayoutStatus) && to_lower(c->get_param("includeonly")).find("{system}") == std::string::npos) return c.get();
            if (auto* sub = dynamic_cast<Group*>(c.get()))
                if (GuiObject* o = find_layout_status(*sub)) return o;
        }
        return nullptr;
    }

    // Whether the surface's pixels in r (and r itself) differ from what `hash` was taken of; updates it.
    static bool art_changed(const Surface& sf, const RECT& r, uint64_t& hash) {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        mix(uint64_t(uint32_t(r.left)) << 32 | uint32_t(r.top));
        mix(uint64_t(uint32_t(r.right)) << 32 | uint32_t(r.bottom));
        const int x0 = std::max<int>(r.left, 0), x1 = std::min<int>(r.right, sf.width());
        for (int y = std::max<int>(r.top, 0); y < std::min<int>(r.bottom, sf.height()); ++y)
            for (int x = x0; x < x1; ++x) mix(sf.at(x, y));
        const bool changed = h != hash;
        hash = h;
        return changed;
    }

    // area_only: only w.area drawn again (tick, when nothing asked for the whole window)
    void present(LayoutWindow& w, bool area_only = false) {
        if (!m_engine || !w.wnd) return;
        // Redrawing moves the window (UpdateLayeredWindow takes the position): a minimized one would pop
        // back on screen. It's redrawn on restore.
        if (IsIconic(w.wnd)) {
            w.dirty = true;
            return;
        }
        Layout* l = w.layout;
        const RECT area = w.area;
        const bool partial = area_only && w.area_dirty && m_engine->render_area(*l, w.surface, area);
        if (!partial) m_engine->render(*l, w.surface);
        w.dirty = false;
        w.area_dirty = false;
        if (partial) update_shape(w, area);
        else update_shape(w);
        paint_playlist_area(w);
        // Scaled (the skin's scale times Windows' display scaling): the window's own pixels.
        if (std::abs(factor(w.layout) - 1.0) > 1e-6) w.scaled.scaled_from(w.surface, std::max(1, px(w.layout, w.surface.width())), std::max(1, px(w.layout, w.surface.height())));
        else w.scaled.resize(0, 0);
        const Surface& out = w.shown();
        const int sw = out.width(), sh = out.height();
        HDC screen = GetDC(nullptr);
        // only the area's pixels changed: copied and shown alone (unscaled, into the bitmap of the last present)
        const bool area_upload = partial && !w.scaled.width() && w.dib && w.dib_w == sw && w.dib_h == sh;
        if (!area_upload && (!w.dib || w.dib_w != sw || w.dib_h != sh)) {
            w.free_dib();
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = sw;
            bi.bmiHeader.biHeight = -sh;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            w.dib_dc = CreateCompatibleDC(screen);
            w.dib = CreateDIBSection(w.dib_dc, &bi, DIB_RGB_COLORS, &w.dib_bits, nullptr, 0);
            if (w.dib) {
                w.dib_old = SelectObject(w.dib_dc, w.dib);
                w.dib_w = sw;
                w.dib_h = sh;
            }
        }
        const RECT up{std::max<LONG>(area.left, 0), std::max<LONG>(area.top, 0), std::min<LONG>(area.right, sw), std::min<LONG>(area.bottom, sh)};
        if (w.dib) {
            if (area_upload) {
                // an area wholly outside the layout (an object beyond a shrunk or shaded one) copies nothing
                if (up.right > up.left)
                    for (int y = up.top; y < up.bottom; ++y)
                        memcpy(static_cast<uint32_t*>(w.dib_bits) + size_t(y) * sw + up.left, out.data() + size_t(y) * sw + up.left, size_t(up.right - up.left) * 4);
            } else {
                memcpy(w.dib_bits, out.data(), size_t(sw) * sh * 4);
            }
            POINT src{0, 0}, dst{l->screen_x, l->screen_y};
            SIZE size{sw, sh};
            BLENDFUNCTION bf{AC_SRC_OVER, 0, BYTE(std::clamp(m_engine->opacity(l), 0, 255)), AC_SRC_ALPHA};
            if (!partial) {
                // The hosted windows first: Windows shows a layered window's update at once and moved
                // windows a frame later, so placing them after the skin left them a frame behind.
                // (Not for an area drawn again: nothing moved, showed or hid - that redraws the whole window.)
                sync_embedded(w);
                // ...and faded with the layout (Ebonite's notifier fading out with its cover)
                for (auto& e : w.embedded)
                    for (HWND h : {e.wnd, e.bar, e.sb}) set_host_alpha(h, bf.SourceConstantAlpha);
                for (auto& e : w.edits) set_host_alpha(e->host, bf.SourceConstantAlpha);
            }
            // The bar and scrollbar copy the skin under them: repainted when it changed (a status bar's
            // background drawn anew once the playlist's buttons are in it, a script's change).
            RECT ir;
            const auto touched = [&](const RECT& r) { return !partial || IntersectRect(&ir, &r, &up); };
            for (auto& e : w.embedded) {
                if (e.bar && e.bar_shown && touched(e.bar_layout) && art_changed(w.surface, e.bar_layout, e.bar_art)) InvalidateRect(e.bar, nullptr, FALSE);
                if (e.sb && e.sb_shown && touched(e.sb_layout) && art_changed(w.surface, e.sb_layout, e.sb_art)) InvalidateRect(e.sb, nullptr, FALSE);
                if (e.list && e.list->paint_backdrop && e.shown && touched(e.list_layout) && art_changed(w.surface, e.list_layout, e.list_art))
                    InvalidateRect(e.list->hwnd(), nullptr, FALSE);
            }
            UPDATELAYEREDWINDOWINFO info{sizeof(info)};
            info.hdcDst = screen;
            info.pptDst = &dst;
            info.psize = &size;
            info.hdcSrc = w.dib_dc;
            info.pptSrc = &src;
            info.pblend = &bf;
            info.dwFlags = ULW_ALPHA;
            info.prcDirty = area_upload ? &up : nullptr;
            UpdateLayeredWindowIndirect(w.wnd, &info);
            // the app window's thumbnail is the main window's (main_image): asked again, at most once a second
            if (m_app && l->container && iequals(l->container->id, "main")) {
                fit_app_window(w);
                const ULONGLONG now = GetTickCount64();
                if (now - m_thumb_invalidated >= 1000) {
                    m_thumb_invalidated = now;
                    DwmInvalidateIconicBitmaps(m_app);
                }
            }
        }
        ReleaseDC(nullptr, screen);
    }

    // As Winamp's playlist, which fills its whole area: the window holder's rect, down to the frame's
    // status bar, in the list's background, under our list, scrollbar and button bar (the gaps between
    // them would otherwise show the desktop where the frame has no art).
    void paint_playlist_area(LayoutWindow& w) { paint_playlist_area(w, w.surface); }
    void paint_playlist_area(LayoutWindow& w, Surface& surface) {
        bool any = false;
        for (const auto& e : w.embedded) any |= e.playlist;
        if (!any) return;
        const COLORREF bg = list_colors().background;
        const uint32_t fill = premul(255, GetRValue(bg), GetGValue(bg), GetBValue(bg));
        for (const auto& e : w.embedded) {
            GuiObject* h = e.holder.get();
            // not a PlaylistEditor: a Wasabi ListWnd, its own background (paint_backdrop)
            if (!e.playlist || e.no_bar || !h || !h->alive() || !h->is_visible()) continue;
            const RECT r = h->rect();
            GuiObject* st = e.status.get();
            const bool in_status = st && st->alive() && st->is_visible() && st->width() > 0 && st->height() > 0;
            fill_shown(w, surface, r, fill);
            // Down to the status bar only behind the skin: its art stays (Nokia's panel edge), its holes
            // don't show the desktop (Alyson). Only where the window is: without desktop alpha not outside its
            // region (Tuneup_v1's gap above its buttons, outside its sysregion layers: transparent in Winamp).
            if (in_status && st->rect().top > r.bottom) {
                const RECT gap{r.left, r.bottom, r.right, st->rect().top};
                if (w.shape.size() != size_t(surface.width()) * surface.height()) {
                    surface.fill_under(gap, fill);
                } else {
                    for (int y = std::max<int>(gap.top, 0); y < std::min<int>(gap.bottom, surface.height()); ++y)
                        for (int x = std::max<int>(gap.left, 0); x < std::min<int>(gap.right, surface.width()); ++x)
                            if (w.shape[size_t(y) * surface.width() + x]) surface.fill_under(RECT{x, y, x + 1, y + 1}, fill);
                }
            }
        }
    }

    // The window's shape: without desktop alpha Wasabi gives it a region (the rendered pixels that aren't transparent);
    // with it, the whole rect (per-pixel alpha doesn't clip child windows).
    void update_shape(LayoutWindow& w) {
        const Surface& s = w.surface;
        w.shape.assign(size_t(s.width()) * s.height(), 1);
        if (w.layout->desktop_alpha_on()) return;
        for (size_t i = 0; i < w.shape.size(); ++i) w.shape[i] = (s.data()[i] >> 24) ? 1 : 0;
    }
    // ...of an area drawn again (Engine::render_area)
    void update_shape(LayoutWindow& w, const RECT& r) {
        const Surface& s = w.surface;
        if (w.shape.size() != size_t(s.width()) * s.height()) return update_shape(w);
        if (w.layout->desktop_alpha_on()) return;
        for (int y = std::max<int>(r.top, 0); y < std::min<int>(r.bottom, s.height()); ++y)
            for (int x = std::max<int>(r.left, 0); x < std::min<int>(r.right, s.width()); ++x)
                w.shape[size_t(y) * s.width() + x] = (s.data()[size_t(y) * s.width() + x] >> 24) ? 1 : 0;
    }
    static void fill_shown(const LayoutWindow& w, Surface& s, const RECT& r, uint32_t fill) {
        if (w.shape.size() != size_t(s.width()) * s.height()) {
            s.fill(r, fill);
            return;
        }
        for (int y = std::max<int>(r.top, 0); y < std::min<int>(r.bottom, s.height()); ++y)
            for (int x = std::max<int>(r.left, 0); x < std::min<int>(r.right, s.width()); ++x)
                if (w.shape[size_t(y) * s.width() + x]) s.data()[size_t(y) * s.width() + x] = fill;
    }
    // A popup over the skin (layout rect lr) shows only where the layout's window does: inside its rect and, without
    // desktop alpha, its region - as Windows clips the child windows Winamp hosts there (a drawer sliding out from
    // under Shark's shade bar). Applied when the shape under it changed.
    void clip_popup(const LayoutWindow& w, HWND wnd, const RECT& lr, uint64_t& last) {
        if (!wnd) return;
        const int sw = w.surface.width(), sh = w.surface.height();
        const bool have = w.shape.size() == size_t(sw) * sh;
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        mix(uint64_t(uint32_t(lr.left)) << 32 | uint32_t(lr.top));
        mix(uint64_t(uint32_t(lr.right)) << 32 | uint32_t(lr.bottom));
        mix(uint64_t(std::llround(factor(w.layout) * 1000)));
        bool full = true;
        for (int y = lr.top; y < lr.bottom; ++y)
            for (int x = lr.left; x < lr.right; ++x) {
                const bool in = x >= 0 && y >= 0 && x < sw && y < sh && (!have || w.shape[size_t(y) * sw + x]);
                full &= in;
                mix(in);
            }
        if (h == last) return;
        last = h;
        if (full) {
            SetWindowRgn(wnd, nullptr, TRUE);
            return;
        }
        // Row runs, in the popup's own pixels.
        const int ox = px(w.layout, lr.left), oy = px(w.layout, lr.top);
        HRGN rgn = CreateRectRgn(0, 0, 0, 0);
        for (int y = std::max<int>(lr.top, 0); y < std::min<int>(lr.bottom, sh); ++y)
            for (int x = std::max<int>(lr.left, 0); x < std::min<int>(lr.right, sw);) {
                if (have && !w.shape[size_t(y) * sw + x]) { ++x; continue; }
                int e = x;
                while (e < std::min<int>(lr.right, sw) && (!have || w.shape[size_t(y) * sw + e])) ++e;
                HRGN run = CreateRectRgn(px(w.layout, x) - ox, px(w.layout, y) - oy, px(w.layout, e) - ox, px(w.layout, y + 1) - oy);
                CombineRgn(rgn, rgn, run, RGN_OR);
                DeleteObject(run);
                x = e;
            }
        SetWindowRgn(wnd, rgn, TRUE); // the window owns it now
    }

    // Windows' display scaling (system DPI: foobar2000 is system DPI aware). 1 for the skin tests (fb2k_capture
    // passes the test clock): their captures are compared with Winamp's at 100%.
    double dpi_scale() override { return g_test_clock >= 0 ? 1.0 : dpi::window_dpi(nullptr) / 96.0; }
    bool scale_linked() override { return config::modern_scale_link.get(); }
    bool alt_fonts() override { return config::modern_alt_fonts.get(); }
    bool alt_fonts_keep_7bit() override { return config::modern_alt_fonts_keep_7bit.get(); }
    double linked_scale() override { return config::modern_scale.get() / 1000.0; }
    bool opacity_linked() override { return config::modern_opacity_link.get(); }
    int linked_opacity() override { return int(config::modern_opacity.get()); }
    void set_linked_opacity(int v) override { config::modern_opacity = v; }
    void opacity_changed() override {
        for (auto& [l, w] : m_windows)
            if (w->wnd && l->shown) present(*w);
    }
    void set_linked_scale(double s) override { config::modern_scale = int(std::lround(s * 1000)); }
    // A window's pixels per layout pixel: its scale (Engine::scale; null: the linked one) times Windows' display scaling.
    double factor(const Layout* l) { return (m_engine ? m_engine->scale(l) : 1.0) * dpi_scale(); }
    int px(const Layout* l, int v) { return int(std::lround(v * factor(l))); }
    POINT to_layout(POINT p, const Layout* l) {
        const double f = factor(l);
        return {LONG(std::floor(p.x / f)), LONG(std::floor(p.y / f))};
    }
    RECT to_screen(const Layout& l, const RECT& r) {
        return {l.screen_x + px(&l, r.left), l.screen_y + px(&l, r.top), l.screen_x + px(&l, r.right), l.screen_y + px(&l, r.bottom)};
    }
    void set_snap_points(LayoutWindow& w) {
        std::vector<docking::SnapPoint> points;
        for (const auto& sp : w.layout->snap_points) points.push_back({sp.id, px(w.layout, sp.x), px(w.layout, sp.y), sp.from_left, sp.from_top});
        docking::set_snap_points(w.wnd, std::move(points));
        const RECT& a = w.layout->snap_adjust;
        docking::set_snap_adjust(w.wnd, {px(w.layout, a.left), px(w.layout, a.top), px(w.layout, a.right), px(w.layout, a.bottom)});
    }
    void snap_adjust_changed(Layout& l) override {
        if (const auto it = m_windows.find(&l); it != m_windows.end() && it->second->wnd) set_snap_points(*it->second);
    }
    // Wasabi keeps one record per layout (Layout::redock): redock without beforeRedock does nothing
    void before_redock(Layout& l, bool target) override {
        if (const auto it = m_windows.find(&l); it != m_windows.end() && it->second->wnd && l.shown)
            m_redock[{&l, target}] = docking::before_redock(it->second->wnd);
    }
    void redock(Layout& l, bool target) override {
        const auto rec = m_redock.find({&l, target});
        if (rec == m_redock.end()) return;
        const RECT original = rec->second;
        m_redock.erase(rec);
        const auto it = m_windows.find(&l);
        if (it == m_windows.end() || !it->second->wnd) return;
        for (HWND moved : docking::after_redock(it->second->wnd, original))
            for (auto& [ml, mw] : m_windows)
                if (mw->wnd == moved && ml->shown) save_pos(*mw);
    }
    std::map<std::pair<const Layout*, bool>, RECT> m_redock;
    // Where a layout's window is (or is to be), snap-adjusted: its screen position and size with its snap adjust
    RECT snap_rect(const Layout& l) {
        RECT r{l.screen_x, l.screen_y, l.screen_x + px(&l, l.width()), l.screen_y + px(&l, l.height())};
        const RECT& a = l.snap_adjust;
        r.left += px(&l, a.left);
        r.top += px(&l, a.top);
        r.right -= px(&l, a.right);
        r.bottom -= px(&l, a.bottom);
        return r;
    }
    void layout_switched(Layout& old, Layout& now) override {
        const auto o = m_windows.find(&old), n = m_windows.find(&now);
        if (o == m_windows.end() || n == m_windows.end() || !o->second->wnd || !n->second->wnd || old.unlinked || now.unlinked) return;
        const RECT now_rect = snap_rect(now);
        for (HWND moved : docking::after_redock(n->second->wnd, snap_rect(old), &now_rect))
            for (auto& [ml, mw] : m_windows)
                if (mw->wnd == moved && ml->shown) save_pos(*mw);
    }
    void scale_changed(Container* only) override {
        if (only) { // one window's own scale (unlinked)
            for (auto& [l, w] : m_windows) {
                if (!w->wnd || l->container != only) continue;
                set_snap_points(*w);
                w->dirty = true;
                if (l->shown) {
                    present(*w);
                    save_pos(*w);
                }
                sync_embedded(*w);
            }
            return;
        }
        // Windows docked to the main one stay docked: each goes back against the window it was attached to, its
        // offset along that edge scaled with the rest.
        const double nf = factor(nullptr), of = m_shown_factor > 0 ? m_shown_factor : nf;
        m_shown_factor = nf;
        HWND root = main_window();
        if (root) docking::begin_relayout(root);
        for (auto& [l, w] : m_windows) {
            if (!w->wnd) continue;
            set_snap_points(*w);
            w->dirty = true;
            if (l->shown) present(*w);
            sync_embedded(*w);
        }
        if (root) {
            docking::end_relayout(nf / of);
            for (auto& [l, w] : m_windows)
                if (w->wnd && l->shown) save_pos(*w);
        }
    }
    double m_shown_factor = 0; // the linked factor the windows were last drawn at (0: none yet)

    POINT cursor_pos() override {
        POINT p;
        GetCursorPos(&p);
        return p;
    }
    RECT viewport() override {
        RECT r{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &r, 0);
        return r;
    }
    RECT viewport_at(POINT p) override {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi)) return mi.rcWork;
        return viewport();
    }
    RECT monitor_at(POINT p) override {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi)) return mi.rcMonitor;
        return viewport();
    }
    // The monitor of the layout's window (nearest), else of its place before its window opened; no layout: at 0,0
    RECT screen_of(const Layout* l, bool full) override {
        HMONITOR m = nullptr;
        if (l) {
            if (const auto it = m_windows.find(const_cast<Layout*>(l)); it != m_windows.end() && it->second->wnd)
                m = MonitorFromWindow(it->second->wnd, MONITOR_DEFAULTTONEAREST);
            else m = MonitorFromPoint(POINT{l->screen_x, l->screen_y}, MONITOR_DEFAULTTONEAREST);
        } else m = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(m, &mi)) return viewport();
        return full ? mi.rcMonitor : mi.rcWork;
    }
    void navigate_url(const std::wstring& url) override {
        if (url.rfind(L"http://", 0) == 0 || url.rfind(L"https://", 0) == 0)
            ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    void set_clipboard_text(const std::wstring& text) override {
        if (!OpenClipboard(m_app)) return;
        EmptyClipboard();
        if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
            if (void* p = GlobalLock(g)) {
                memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
                GlobalUnlock(g);
                if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
            } else GlobalFree(g);
        }
        CloseClipboard();
    }
    void play_file(const std::wstring& location) override {
        player::play_location(pfc::stringcvt::string_utf8_from_wide(location.c_str()).get_ptr(), m_app);
    }
    // Written to %TEMP%\foo_winamp_skins\<skin>\ (Winamp plays it from the skin's unpacked folder).
    void play_skin_file(const std::string& rel, const std::vector<uint8_t>& data) override {
        if (const std::wstring p = skin_file_on_disk(rel, data); !p.empty()) play_file(p);
    }
    void enqueue_skin_file(const std::string& rel, const std::vector<uint8_t>& data) override {
        if (const std::wstring p = skin_file_on_disk(rel, data); !p.empty()) pledit_enqueue(p);
    }
    // a file of the skin written out to the temp folder (kept while its size matches), for foobar2000 to play
    std::wstring skin_file_on_disk(const std::string& rel, const std::vector<uint8_t>& data) {
        if (!m_engine) return {};
        wchar_t tmp[MAX_PATH];
        if (!GetTempPathW(MAX_PATH, tmp)) return {};
        std::filesystem::path p = std::filesystem::path(tmp) / L"foo_winamp_skins" / m_engine->skin().file_name() / wide(rel.c_str());
        p = p.lexically_normal();
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        if (std::filesystem::file_size(p, ec) != data.size()) {
            FILE* fp = _wfopen(p.c_str(), L"wb");
            if (!fp) return {};
            const bool ok = fwrite(data.data(), 1, data.size(), fp) == data.size();
            fclose(fp);
            if (!ok) return {};
        }
        return p.wstring();
    }
    // --- Thinger (ComponentBucket) ----------------------------------------------------------------
    // Winamp's Playlist Editor, Library and Visualizations buttons: the skin's playlist window, and the
    // elements chosen in Options for Winamp's library and visualization windows (window_element).
    struct BucketElement {
        GUID guid = pfc::guid_null;
        std::wstring name;
    };
    static BucketElement bucket_element(const char* which) {
        BucketElement e{window_element(which), {}};
        pfc::string8 name;
        if (e.guid != pfc::guid_null && element_name(e.guid, name)) e.name = wide(name);
        else e.guid = pfc::guid_null;
        return e;
    }
    static BucketElement library_element() { return bucket_element("library"); }
    static BucketElement vis_element() { return bucket_element("vis"); }
    bool element_open(const GUID& g) const {
        const Container* c = m_engine ? m_engine->find_container(element_container_id(g)) : nullptr;
        return c && c->visible;
    }
    std::vector<BucketItem> bucket_items() override {
        std::vector<BucketItem> v;
        if (Container* pl = find_toggle_target("pl")) v.push_back({"pledit", L"Playlist Editor", pl->visible});
        if (const auto e = library_element(); e.guid != pfc::guid_null) v.push_back({"library", e.name, element_open(e.guid)});
        if (const auto e = vis_element(); e.guid != pfc::guid_null) v.push_back({"vis", e.name, element_open(e.guid)});
        return v;
    }
    void bucket_click(const std::string& id) override {
        if (id == "pledit") toggle_container("pl");
        else if (id == "library" || id == "vis" || id == "video") {
            if (scripts_took_toggle(id, element_open(bucket_element(id.c_str()).guid))) return;
            open_bucket(id);
        }
    }
    // The element chosen in Options for one of Winamp's windows, toggled in its generic window.
    void open_bucket(const std::string& id) {
        {
            const GUID g = bucket_element(id.c_str()).guid;
            if (g == pfc::guid_null) return;
            in_main_thread([this, g] { // opens windows: not from inside a mouse handler
                toggle_element(g);
                sync_toggle_buttons(); // e.g. a skin's TOGGLE guid:ml button
            });
        }
    }

    // foobar2000's own message box (popup_message_v3): its OK, Cancel, Yes and No have Wasabi's MSGBOX_* values;
    // All, Next and Previous it has not (only OK when the skin asks for none of the four). Tests
    // (/winamp_skin_msgbox:off): the console only, MSGBOX_ABORTED.
    int message_box(const std::wstring& text, const std::wstring& title, int flags, bool ask_not_anymore,
                    bool& not_anymore) override {
        const pfc::string8 t = pfc::stringcvt::string_utf8_from_wide(title.c_str()).get_ptr();
        const pfc::string8 m = pfc::stringcvt::string_utf8_from_wide(text.c_str()).get_ptr();
        if (g_test_msgbox_off || !core_api::is_main_thread()) {
            FB2K_console_formatter() << "foo_winamp_skins (modern) message: " << t << ": " << m;
            return 0;
        }
        constexpr uint32_t known = popup_message_v3::buttonOK | popup_message_v3::buttonCancel |
                                   popup_message_v3::buttonYes | popup_message_v3::buttonNo;
        popup_message_v3::query_t q;
        q.title = t;
        q.msg = m;
        q.buttons = uint32_t(flags) & known;
        if (!q.buttons) q.buttons = popup_message_v3::buttonOK;
        q.wndParent = main_window();
        if (ask_not_anymore) q.msgDoNotAskAgain = "Do not show this message anymore";
        const uint32_t status = popup_message_v3::get()->show_query_modal(q);
        not_anymore = (status & popup_message_v3::flagDoNotAskAgain) != 0;
        return int(status & known);
    }
    bool autoscroll_title() override { return config::autoscroll.get(); }
    int balance_snap() override { return balance::enabled() ? int(config::balance_snap.get()) : 0; }
    // Ebonite's notifier, clicked: the player back from minimized, then in front with focus
    void restore_application() override {
        if (m_app && IsIconic(m_app)) ShowWindow(m_app, SW_RESTORE);
        for (auto& [l, w] : m_windows)
            if (IsIconic(w->wnd)) ShowWindow(w->wnd, SW_RESTORE);
    }
    void activate_application() override {
        if (HWND m = main_window()) SetForegroundWindow(m);
    }
    void minimize_application() override { minimize(); }
    bool is_minimized() override {
        if (m_app && IsIconic(m_app)) return true;
        HWND m = main_window();
        return m && IsIconic(m);
    }
    bool is_app_active() override {
        HWND f = GetForegroundWindow();
        if (!f) return false;
        if (f == m_app) return true;
        // a layout or a window over it (an edit with the focus, the playlist's bar): in Winamp those are its children
        const HWND owner = GetWindow(f, GW_OWNER);
        for (auto& [l, w] : m_windows)
            if (w->wnd && (w->wnd == f || w->wnd == owner)) return true;
        return false;
    }
    void log(const std::string& msg) override { FB2K_console_formatter() << "foo_winamp_skins (modern): " << msg.c_str(); }
    // Host::log_debug: a debug build's console only
    void log_debug([[maybe_unused]] const std::string& msg) override {
#ifdef _DEBUG
        FB2K_console_formatter() << "foo_winamp_skins (modern, debug): " << msg.c_str();
#endif
    }

    std::wstring get_private(const std::wstring& section, const std::wstring& key, const std::wstring& def) override {
        return m_store.get(skin_key() + section + L"/" + key, def);
    }
    void set_private(const std::wstring& section, const std::wstring& key, const std::wstring& value) override {
        m_store.set(skin_key() + section + L"/" + key, value);
    }
    std::wstring skin_key() const { return m_engine ? m_engine->skin().file_name() + L":" : std::wstring(); }

    // --- Host: player ----------------------------------------------------------------------------

    int play_status() override {
        auto pc = playback_control::get();
        if (!pc->is_playing()) return 0;
        return pc->is_paused() ? -1 : 1;
    }
    // foobar2000's position settles back a little on pause (and resumes from there): the time and seek
    // thumb don't step back by less than a second; seeks and new tracks start over.
    int position_ms() override {
        const int pos = int(playback_control::get()->playback_get_position() * 1000);
        if (m_shown_pos >= pos && m_shown_pos - pos < 1000) return m_shown_pos;
        m_shown_pos = pos;
        return pos;
    }
    int m_shown_pos = -1;
    // As gen_ff (Winamp2FrontEnd::getLength): Wasabi gets whole seconds (IPC_GETOUTPUTTIME 1, GetLength() / 1000)
    // and multiplies them by 1000, for the seek bar, getPlayItemLength, time remaining...
    int length_ms() override {
        auto pc = playback_control::get();
        // stopped: the current entry's, as Winamp's (LG_Free's stopped System.onTitleChange shows it)
        double len = pc->is_playing() ? pc->playback_get_length() : -1;
        if (!pc->is_playing())
            if (const metadb_handle_ptr h = current_item(); h.is_valid()) len = h->get_length();
        return len > 0 ? int(len) * 1000 : -1;
    }
    std::wstring format(const char* script) {
        pfc::string8 out;
        titleformat_object::ptr obj;
        titleformat_compiler::get()->compile_safe(obj, script);
        playback_control::get()->playback_format_title(nullptr, out, obj, nullptr, playback_control::display_level_all);
        return wide(out);
    }
    // The playing track; when stopped, the playlist's focused one (as the classic main window), else the
    // last played one (Winamp keeps showing its current entry).
    std::wstring title() override {
        auto pc = playback_control::get();
        pfc::string8 out;
        if (pc->is_playing()) {
            player::format_playing_title(out, m_title_script);
            metadb_handle_ptr now;
            if (pc->get_now_playing(now)) m_last_played = now;
        } else {
            auto pm = playlist_manager::get();
            const size_t focus = pm->activeplaylist_get_focus_item();
            if (focus < pm->activeplaylist_get_item_count())
                pm->activeplaylist_item_format_title(focus, nullptr, out, m_title_script, nullptr, playback_control::display_level_all);
            else if (m_last_played.is_valid())
                m_last_played->format_title(nullptr, out, m_title_script, nullptr);
        }
        return wide(out);
    }
    // the playing track, else (stopped) the playlist's focused item, as title() picks it (Winamp's current entry)
    metadb_handle_ptr current_item() {
        metadb_handle_ptr h;
        if (!playback_control::get()->get_now_playing(h)) {
            auto pm = playlist_manager::get();
            const size_t focus = pm->activeplaylist_get_focus_item();
            if (focus < pm->activeplaylist_get_item_count()) h = pm->activeplaylist_get_item_handle(focus);
            else h = m_last_played;
        }
        return h;
    }
    // Ratings: those of foobar2000's Playback Statistics component (foo_playcount, %rating% 1-5, set from its context
    // menu). Without it there are none: 0, and setting one does nothing (a RATING tag isn't read or written).
    static bool playback_statistics() {
        static const bool has = [] {
            for (auto cv : componentversion::enumerate()) {
                pfc::string8 n;
                cv->get_file_name(n);
                if (!stricmp_utf8(n, "foo_playcount.dll") || !stricmp_utf8(n, "foo_playcount")) return true;
            }
            return false;
        }();
        return has;
    }
    int track_rating() override {
        if (!playback_statistics()) return 0;
        const metadb_handle_ptr h = current_item();
        if (h.is_empty()) return 0;
        titleformat_object::ptr obj;
        titleformat_compiler::get()->compile_safe(obj, "%rating%");
        pfc::string8 out;
        h->format_title(nullptr, out, obj, nullptr);
        const int r = atoi(out);
        return r >= 1 && r <= 5 ? r : 0;
    }
    void set_track_rating(int r) override {
        if (!playback_statistics()) return;
        const metadb_handle_ptr h = current_item();
        if (h.is_empty()) return;
        // its context menu's Playback Statistics > Rating > 1..5 / <not set>
        auto cm = contextmenu_manager::g_create();
        cm->init_context(pfc::list_single_ref_t<metadb_handle_ptr>(h), contextmenu_manager::flag_view_full);
        auto same = [](const char* a, const char* b) {
            pfc::string8 x;
            for (const char* p = a; *p; ++p)
                if (*p != '&') x.add_byte(*p);
            return !stricmp_utf8(x, b);
        };
        contextmenu_node* node = cm->get_root();
        for (const char* part : {"Playback Statistics", "Rating", r ? nullptr : "<not set>"}) {
            const std::string want = part ? part : std::to_string(r);
            contextmenu_node* next = nullptr;
            for (size_t i = 0; node && i < node->get_num_children(); ++i)
                if (contextmenu_node* c = node->get_child(i); c && c->get_name() && same(c->get_name(), want.c_str())) next = c;
            node = next;
            if (!node) return;
        }
        if (node->get_type() == contextmenu_item_node::type_command) node->execute();
    }
    // As Winamp's CanPlay("hi.<arg>"): the first enabled decoder, in the user's decoder priority order (Preferences >
    // Playback > Decoding), that takes that name; its name as listed there
    std::wstring decoder_name(const std::wstring& arg) override {
        const pfc::string8 path = pfc::stringcvt::string_utf8_from_wide((L"hi." + arg).c_str()).get_ptr();
        const pfc::string8 ext = pfc::string_extension(path);
        pfc::list_t<input_entry::ptr> inputs;
        if (auto im = input_manager_v3::tryGet(); im.is_valid()) im->get_enabled_inputs(inputs);
        else for (auto e : input_entry::enumerate()) inputs.add_item(e);
        for (size_t i = 0; i < inputs.get_count(); ++i) {
            try {
                if (!inputs[i]->is_our_path(path, ext)) continue;
                input_entry_v2::ptr v2;
                if (!(v2 &= inputs[i])) continue; // a legacy decoder has no name
                return wide(v2->get_name());
            } catch (const std::exception&) {
            }
        }
        return {};
    }
    std::wstring play_item_string() override {
        const metadb_handle_ptr h = current_item();
        if (!h.is_valid()) return {};
        pfc::string8 path;
        filesystem::g_get_display_path(h->get_path(), path);
        return wide(path.c_str());
    }
    std::wstring version_string() override {
        return wide(core_version_info::g_get_version_string()); // "foobar2000 v2.26.2"
    }
    // As Winamp's IPC_SETSKINW: the skin named so in the skins folder (a folder, or a file without its extension),
    // else one named with its spaces as underscores (Bento's "Big Bento" found as Big_Bento.wal); loaded once the
    // script calling it has returned
    void switch_skin_named(const std::wstring& name) override {
        if (name.empty()) return;
        std::wstring underscored = name;
        std::replace(underscored.begin(), underscored.end(), L' ', L'_');
        const auto skins = skins_folder::list();
        for (const std::wstring& want : {name, underscored})
            for (const auto& s : skins)
                if (_wcsicmp(s.name.c_str(), want.c_str()) == 0) {
                    const std::wstring path = s.path;
                    fb2k::inMainThread([path] { ui_host::select_skin(path); });
                    return;
                }
        console::print(("Winamp Skins: switchSkin: no skin named \"" + narrow(name) + "\" in the skins folder").c_str());
    }
    std::wstring song_info() override {
        if (!playback_control::get()->is_playing()) return {};
        // gen_ff's Core::getSongInfoText: "<br>kbps", " mono" / " stereo" / " <n> Channels", " <sr/1000, 1 decimal>kHz";
        // nothing while neither rate is known.
        const int sr = samplerate(), br = bitrate(), ch = channels();
        if (sr == 0 && br == 0) return {};
        std::wstring t = std::to_wstring(br) + L"kbps";
        if (ch == 1) t += L" mono";
        else if (ch == 2) t += L" stereo";
        else if (ch > 2) t += L" " + std::to_wstring(ch) + L" Channels";
        wchar_t khz[32];
        swprintf(khz, 32, L" %.1fkHz", float(sr) / 1000.0f);
        return t + khz;
    }
    // As the classic UI (MainWindow::on_dynamic_info): Winamp shows a frame header's bitrate, so a CBR track's
    // (codec_profile "CBR...") is its file info; foobar2000's dynamic one (bytes over time: 335 for a 320 kbps
    // file) only for VBR.
    int bitrate() override {
        metadb_handle_ptr track;
        metadb_info_container::ptr info;
        if (playback_control::get()->get_now_playing(track) && track->get_info_ref(info)) {
            const char* p = info->info().info_get("codec_profile");
            const t_int64 br = info->info().info_get_int("bitrate");
            if (p && strncmp(p, "CBR", 3) == 0 && br > 0) return static_cast<int>(br);
        }
        return _wtoi(format("%bitrate%").c_str());
    }
    int samplerate() override { return _wtoi(format("%samplerate%").c_str()); }
    int channels() override { return _wtoi(format("$info(channels)").c_str()); } // %channels% is "stereo"/"mono" text
    // System.getPlayItemMetaDataString: gen_ff asks Winamp for the playing file's extended info
    // (getCustomMetaData -> IPC_GET_EXTENDED_FILE_INFOW): its tags by name, "length" in ms, "bitrate" in
    // kbps, "vbr" and "stereo" as "1"/"0", "filename" the path. From the now playing track's info: a track
    // started paused has nothing to format with playback_format_title yet.
    // Winamp's playlist info text (draw_pe.cpp draw_pl2): selected and total length in whole seconds, "m:ss" or
    // "h:mm:ss"; "+" when some of them are unknown, "?" when all are; "0:00" for none.
    std::wstring playlist_info() override {
        if (!m_pl_info_dirty) return m_pl_info;
        m_pl_info_dirty = false;
        auto pm = playlist_manager::get();
        const size_t n = pm->activeplaylist_get_item_count();
        pfc::bit_array_bittable sel(n);
        pm->activeplaylist_get_selection_mask(sel);
        // the exact lengths added, rounded once to the nearest second (as foobar2000's own playlist totals)
        double sel_exact = 0, total_exact = 0;
        bool sel_unknown = false, any_unknown = false;
        for (size_t i = 0; i < n; ++i) {
            const double l = pm->activeplaylist_get_item_handle(i)->get_length();
            if (sel.get(i)) {
                if (l <= 0) sel_unknown = true;
                else sel_exact += l;
            }
            if (l <= 0) any_unknown = true;
            else total_exact += l;
        }
        const int64_t sel_len = pfc::rint64(sel_exact), total = pfc::rint64(total_exact);
        auto fmt = [](int64_t t, bool unknown) {
            if (!t && !unknown) return std::wstring(L"0:00");
            if (!t) return std::wstring(L"?");
            wchar_t b[32];
            if (t < 3600) swprintf(b, 32, L"%d:%02d", int(t / 60), int(t % 60));
            else swprintf(b, 32, L"%d:%02d:%02d", int(t / 3600), int(t / 60 % 60), int(t % 60));
            return std::wstring(b) + (unknown ? L"+" : L"");
        };
        m_pl_info = fmt(sel_len, sel_unknown) + L"/" + fmt(total, any_unknown);
        return m_pl_info;
    }
    bool m_pl_info_dirty = true;
    std::wstring m_pl_info;

    std::wstring metadata(const std::wstring& field) override {
        // stopped too: gen_ff reads the current entry's file (Wurlitzer's tags in its stopped System.onTitleChange)
        return handle_metadata(current_item(), field);
    }
    std::wstring pledit_metadata(int i, const std::wstring& field) override {
        size_t pl;
        metadb_handle_ptr h;
        if (!pledit_item(i, pl) || !playlist_manager::get()->playlist_get_item_handle(h, pl, size_t(i))) return {};
        return handle_metadata(h, field);
    }
    // Winamp's getMetaData fields of a file: its tags, "length" in ms, "vbr"/"stereo" as "1"/"0"
    static std::wstring handle_metadata(const metadb_handle_ptr& h, const std::wstring& field) {
        if (!h.is_valid()) return {};
        std::string f = pfc::stringcvt::string_utf8_from_wide(field.c_str()).get_ptr();
        for (char& c : f) {
            if (!(isalnum((unsigned char)c) || c == '_' || c == ' ')) c = '_';
            c = char(tolower((unsigned char)c));
        }
        auto tf = [&](const char* script) {
            pfc::string8 out;
            titleformat_object::ptr obj;
            titleformat_compiler::get()->compile_safe(obj, script);
            h->format_title(nullptr, out, obj, nullptr);
            return out;
        };
        if (f == "filename") {
            pfc::string8 path;
            filesystem::g_get_display_path(h->get_path(), path);
            return wide(path.c_str());
        }
        if (f == "length") {
            const double len = h->get_length();
            return len > 0 ? std::to_wstring(int64_t(len * 1000)) : std::wstring();
        }
        if (f == "vbr") return strncmp(tf("[%codec_profile%]").c_str(), "VBR", 3) == 0 ? L"1" : L"0";
        if (f == "stereo") return atoi(tf("[%__channels%]").c_str()) >= 2 ? L"1" : L"0";
        return wide(tf(("[%" + f + "%]").c_str()).c_str());
    }
    int volume() override { return int(std::lround(player::db_to_slider(playback_control::get()->get_volume()) * 255)); }
    // foobar2000 bug-checks a volume set from inside its on_volume_change: one there (a script's onVolumeChanged
    // moving its slider, whose onSetPosition sets the volume: X-Theme) runs from the main loop after it; the
    // volume it already has isn't set again
    void set_volume(int v) override {
        const float db = float(player::slider_to_db(std::clamp(v, 0, 255) / 255.0));
        auto pc = playback_control::get();
        if (pc->get_volume() == db) return;
        if (m_in_volume_change) {
            in_main_thread([db] {
                auto p = playback_control::get();
                if (p->get_volume() != db) p->set_volume(db);
            });
            return;
        }
        pc->set_volume(db);
    }
    bool m_in_volume_change = false;
    int balance() override { return int(std::lround(balance::get() * 127)); }
    void set_balance(int v) override {
        balance::set(std::clamp(v, -127, 127) / 127.0);
        if (v) balance::ensure_dsp();
    }
    // A seek while the track is still opening (foobar2000 starts it asynchronously; Winamp's play has opened it when
    // the script goes on: Quinto_5.4's bookmarks play a track and seek to its time at once) is made once it plays
    int m_pending_seek_ms = -1;
    bool m_track_starting = false; // PlEdit.playTrack asked for a track that hasn't started yet
    bool m_in_new_track = false; // inside on_playback_new_track (the scripts' onTitleChange etc. run there)
    void seek_ms(int ms) override {
        if (m_track_starting) {
            m_pending_seek_ms = ms;
            return;
        }
        // seeking from inside on_playback_new_track is a bug check of the core (a crash): Quinto_5.4's Intro Mix
        // seeks to its start time in System.onTitleChange. Made right after the callback.
        if (m_in_new_track) {
            in_main_thread([ms] {
                auto pc = playback_control::get();
                if (pc->is_playing()) pc->playback_seek(ms / 1000.0);
            });
            return;
        }
        playback_control::get()->playback_seek(ms / 1000.0);
    }
    // cfgattrib items, as foobar2000's own options (View > Always on top).
    bool cfg_attrib(const std::string& key, int& value) override {
        if (key == cfg_always_on_top) value = always_on_top() ? 1 : 0;
        else if (key == cfg_sa_mode) value = _wtoi(m_store.get(L"sa_mode", L"1").c_str()); // Wasabi's default 1
        else if (key == cfg_shuffle) value = player::order_state().shuffle ? 1 : 0;
        else if (key == cfg_tooltips) value = config::tooltips.get() ? 1 : 0;
        else if (key == cfg_docking) value = config::snap.get() ? 1 : 0;
        else if (key == cfg_repeat) {
            const pfc::string8 o = player::active_order();
            value = !player::order_state().repeat ? 0 : strstr(o.c_str(), "track") ? -1 : 1;
        } else return false;
        return true;
    }
    // Repeat/shuffle as foobar2000's playback order (as the repeat/shuffle actions): off goes back to
    // Default only from an order of that kind.
    void set_cfg_attrib(const std::string& key, int value) override {
        int cur = 0;
        if (!cfg_attrib(key, cur) || cur == value) return;
        if (key == cfg_always_on_top)
            config_object::g_set_data_bool(standard_config_objects::bool_ui_always_on_top, value != 0);
        else if (key == cfg_sa_mode) {
            m_store.set(L"sa_mode", std::to_wstring(value)); // foobar2000 has no such setting
            if (m_engine) m_engine->sync_cfg_objects();
        }
        else if (key == cfg_shuffle) player::set_order(value ? "Shuffle (tracks)" : "Default");
        else if (key == cfg_tooltips) config::tooltips = value != 0; // read when a tooltip is shown
        else if (key == cfg_docking) config::snap = value != 0;       // read when a window is dragged
        else if (key == cfg_repeat) player::set_order(value == 0 ? "Default" : value < 0 ? "Repeat (track)" : "Repeat (playlist)");
    }
    static bool always_on_top() {
        return config_object::g_get_data_bool_simple(standard_config_objects::bool_ui_always_on_top, false);
    }
    // The skin's windows follow View > Always on top (applied on show and on change).
    // noparent= layouts: their own ontop= (Ebonite's notifier); the others View > Always on top
    static bool wants_top(const Layout& l) { return l.no_parent ? l.on_top : always_on_top(); }
    void apply_always_on_top() {
        for (const auto& [l, w] : m_windows)
            if (w->wnd)
                SetWindowPos(w->wnd, wants_top(*l) ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
public:
    void on_always_on_top_changed() {
        apply_always_on_top();
        sync_toggle_buttons();
    }
private:
    bool shuffle() override { return player::order_state().shuffle; }
    int repeat() override { return player::order_state().repeat ? 1 : 0; }
    // As classic: while a slider (ours or a script's) is dragged, the EQ is edited live and pushes
    // are coalesced; ended on mouse up / lost capture.
    static void begin_eq_drag() { if (GetKeyState(VK_LBUTTON) < 0) eq::begin_edit(); }
    bool eq_enabled() override { return eq::enabled(); }
    void set_eq_enabled(bool on) override { eq::set_enabled(on); }
    // Winamp scripts use -127..127 for bands; ours are 0..100.
    // As gen_ff (wa2core.cpp): Winamp keeps EQ levels 0..63 (0 = +12 dB, 31 = 0 dB) and scripts see
    // (63 - level) * 4 - 127, so 0 dB reads 1. A band reads back the exact value last set while its
    // level is unchanged; the preamp always reads the level's value. Ours (0..100, 50 = 0 dB) go
    // through Winamp's levels.
    static int wa_level(int v) { return std::clamp((100 - v) * 63 / 100, 0, 63); }
    static int from_wa_level(int l) { return 100 - (l * 100 + 62) / 63; }
    static int wa_value(int v) { return (63 - wa_level(v)) * 4 - 127; }
    static int level_of(int value) { return std::clamp(63 - (std::clamp(value, -127, 127) + 127) / 4, 0, 63); }
    int eq_band(int band) override {
        if (band < 0 || band >= eq::band_count) return 0;
        const int v = eq::get().bands[band];
        if (m_eq_set[band] != INT_MIN && level_of(m_eq_set[band]) == wa_level(v)) return m_eq_set[band];
        return wa_value(v);
    }
    void set_eq_band(int band, int value) override {
        if (band < 0 || band >= eq::band_count) return;
        value = std::clamp(value, -127, 127);
        m_eq_set[band] = value;
        auto v = eq::get();
        v.bands[band] = from_wa_level(level_of(value));
        begin_eq_drag();
        eq::set(v);
    }
    int eq_preamp() override { return wa_value(eq::get().preamp); }
    void set_eq_preamp(int value) override {
        auto v = eq::get();
        v.preamp = from_wa_level(level_of(value));
        begin_eq_drag();
        eq::set(v);
    }
    // the playing entry's position; on a new track the playlist manager's playing location may not be updated yet
    // (Ebonite's notifier read 1/N for every track): then the now-playing track found in the playing playlist.
    // Stopped: Winamp's current entry, the one Play starts (the focused: MIPOD's "3/4", written in onTitleChange as
    // the third becomes current before it plays)
    int playlist_index() override {
        auto pm = playlist_manager::get();
        metadb_handle_ptr now, at;
        const bool playing = playback_control::get()->get_now_playing(now);
        if (!playing) {
            const size_t focus = pm->activeplaylist_get_focus_item();
            return focus < pm->activeplaylist_get_item_count() ? int(focus) : 0;
        }
        size_t pl, item;
        if (pm->get_playing_item_location(&pl, &item) &&
            (!playing || (pm->playlist_get_item_handle(at, pl, item) && at == now)))
            return int(item);
        if (!playing) return 0;
        pl = pm->get_playing_playlist();
        if (pl == SIZE_MAX) pl = pm->get_active_playlist();
        if (pl != SIZE_MAX)
            if (size_t i; pm->playlist_find_item(pl, now, i)) return int(i);
        return 0;
    }
    int playlist_length() override {
        auto pm = playlist_manager::get();
        const size_t pl = pm->get_playing_playlist();
        return int(pm->playlist_get_item_count(pl == SIZE_MAX ? pm->get_active_playlist() : pl));
    }
    // the playing playlist's entry (else the active one's, as playlist_length): Winamp's file name, a local
    // file's plain path
    std::wstring playlist_item_file(int i) override {
        auto pm = playlist_manager::get();
        size_t pl = pm->get_playing_playlist();
        if (pl == SIZE_MAX) pl = pm->get_active_playlist();
        metadb_handle_ptr h;
        if (i < 0 || pl == SIZE_MAX || !pm->playlist_get_item_handle(h, pl, size_t(i))) return {};
        return native_path(h);
    }
    static std::wstring native_path(const metadb_handle_ptr& h) {
        const char* path = h->get_path();
        pfc::string8 native;
        if (filesystem::g_get_native_path(path, native)) path = native.get_ptr();
        return wide(path);
    }
    // PlEdit of a script that walks the playlist: the displayed one
    static bool pledit_item(int i, size_t& pl) {
        auto pm = playlist_manager::get();
        pl = pm->get_active_playlist();
        return pl != SIZE_MAX && i >= 0 && size_t(i) < pm->playlist_get_item_count(pl);
    }
    int pledit_count() override { return int(playlist_manager::get()->activeplaylist_get_item_count()); }
    // Winamp's current entry: the playing one, stopped the one Play starts (the focused)
    int pledit_index() override {
        auto pm = playlist_manager::get();
        const size_t active = pm->get_active_playlist();
        if (!playback_control::get()->is_playing()) {
            const size_t focus = pm->activeplaylist_get_focus_item();
            return focus < pm->activeplaylist_get_item_count() ? int(focus) : 0;
        }
        const size_t playing = pm->get_playing_playlist();
        return playing == SIZE_MAX || playing == active ? playlist_index() : -1;
    }
    // Winamp's title without the number: the scripts put their own before it (so not the playlist format of Options)
    std::wstring pledit_title(int i) override {
        size_t pl;
        if (!pledit_item(i, pl)) return {};
        if (m_pledit_script.is_empty()) titleformat_compiler::get()->compile_safe(m_pledit_script, "[%artist% - ]%title%");
        pfc::string8 out;
        playlist_manager::get()->playlist_item_format_title(pl, size_t(i), nullptr, out, m_pledit_script, nullptr, playback_control::display_level_titles);
        return wide(out);
    }
    std::wstring pledit_file(int i) override {
        size_t pl;
        metadb_handle_ptr h;
        if (!pledit_item(i, pl) || !playlist_manager::get()->playlist_get_item_handle(h, pl, size_t(i))) return {};
        return native_path(h);
    }
    void pledit_play(int i) override {
        if (size_t pl; pledit_item(i, pl)) {
            m_track_starting = true;
            m_pending_seek_ms = -1;
            playlist_manager::get()->playlist_execute_default_action(pl, size_t(i));
        }
    }
    void pledit_show(int i) override {
        if (size_t pl; !pledit_item(i, pl)) return;
        for (auto& [l, w] : m_windows)
            for (auto& e : w->embedded)
                if (e.list) e.list->show_item(size_t(i));
    }
    void pledit_remove(int i) override {
        size_t pl;
        if (!pledit_item(i, pl)) return;
        auto pm = playlist_manager::get();
        pm->playlist_undo_backup(pl);
        pm->playlist_remove_items(pl, pfc::bit_array_one(size_t(i)));
    }
    // A file path or URL as foobar2000 takes it, added at once (its info read later), not through the async filter:
    // the script plays it right after
    void pledit_enqueue(const std::wstring& location) override {
        if (location.empty()) return;
        auto pm = playlist_manager::get();
        const size_t pl = pm->get_active_playlist();
        if (pl == SIZE_MAX) return;
        pfc::string8 path = pfc::stringcvt::string_utf8_from_wide(location.c_str()).get_ptr();
        if (location.find(L"://") == std::wstring::npos) {
            pfc::string8 canonical;
            filesystem::g_get_canonical_path(path, canonical);
            if (!canonical.is_empty()) path = canonical;
        }
        metadb_handle_list items;
        items.add_item(metadb::get()->handle_create(make_playable_location(path, 0)));
        pm->playlist_undo_backup(pl);
        pm->playlist_add_items(pl, items, pfc::bit_array_false());
    }
    void clear_playlist() override {
        auto pm = playlist_manager::get();
        const size_t pl = pm->get_active_playlist();
        if (pl == SIZE_MAX || pm->playlist_get_item_count(pl) == 0) return;
        pm->playlist_undo_backup(pl); // Edit > Undo brings it back
        pm->playlist_clear(pl);
    }
    // it ends up at `to` (Winamp deletes it, then inserts it there)
    void pledit_move(int from, int to) override {
        size_t pl;
        if (from == to || !pledit_item(from, pl) || !pledit_item(to, pl)) return;
        auto pm = playlist_manager::get();
        std::vector<size_t> order(pm->playlist_get_item_count(pl));
        std::iota(order.begin(), order.end(), size_t(0));
        order.erase(order.begin() + from);
        order.insert(order.begin() + to, size_t(from));
        pm->playlist_undo_backup(pl);
        pm->playlist_reorder_items(pl, order.data(), order.size());
    }
    // foobar2000's playlists for PlDir lists (Winamp's Media Library playlists there)
    std::vector<PlaylistEntry> playlists() override {
        std::vector<PlaylistEntry> out;
        auto pm = playlist_manager::get();
        for (size_t i = 0, n = pm->get_playlist_count(); i < n; ++i) {
            PlaylistEntry e;
            pfc::string8 name;
            pm->playlist_get_name(i, name);
            e.name = pfc::stringcvt::string_wide_from_utf8(name).get_ptr();
            metadb_handle_list items;
            pm->playlist_get_all_items(i, items);
            e.items = int(items.get_count());
            e.seconds = int(items.calc_total_duration());
            out.push_back(std::move(e));
        }
        return out;
    }
    int playlists_revision() override { return m_playlists_rev; }
    int active_playlist() override {
        const size_t a = playlist_manager::get()->get_active_playlist();
        return a == SIZE_MAX ? -1 : int(a);
    }
    void activate_playlist(int i) override {
        auto pm = playlist_manager::get();
        if (i >= 0 && size_t(i) < pm->get_playlist_count()) pm->set_active_playlist(size_t(i));
    }
    // Winamp's playFile of a Media Library playlist: the current list, played from its start
    void play_playlist(int i) override {
        auto pm = playlist_manager::get();
        if (i < 0 || size_t(i) >= pm->get_playlist_count()) return;
        pm->set_active_playlist(size_t(i));
        if (pm->playlist_get_item_count(size_t(i)) > 0) pm->playlist_execute_default_action(size_t(i), 0);
    }
    // enqueueFile: its entries added to the end of the active playlist (not to itself)
    void enqueue_playlist(int i) override {
        auto pm = playlist_manager::get();
        const size_t active = pm->get_active_playlist();
        if (i < 0 || size_t(i) >= pm->get_playlist_count() || active == SIZE_MAX || active == size_t(i)) return;
        metadb_handle_list items;
        pm->playlist_get_all_items(size_t(i), items);
        if (items.get_count()) pm->playlist_add_items(active, items, pfc::bit_array_false());
    }
    void rename_playlist(int i, const std::wstring& name) override {
        auto pm = playlist_manager::get();
        if (i < 0 || size_t(i) >= pm->get_playlist_count()) return;
        const pfc::string8 n = pfc::stringcvt::string_utf8_from_wide(name.c_str()).get_ptr();
        pm->playlist_rename(size_t(i), n, n.length());
    }
    // Fetched once per analyser frame time for all Vis objects (fb2k only buffers once a stream exists).
    bool sa_data(int* spec, int* scope) override {
        m_sa.ensure_stream();
        if (!playback_control::get()->is_playing()) return false;
        const auto now = std::chrono::steady_clock::now();
        if (now - m_sa_time > std::chrono::milliseconds(10)) {
            m_sa_time = now;
            m_sa_ok = m_sa.fetch_spectrum(m_sa_spec);
            if (!m_sa_ok) m_sa_spec.fill(0);
            if (!m_sa.fetch_scope(m_sa_scope)) m_sa_scope.fill(0);
            else m_sa_ok = true;
        }
        std::copy_n(m_sa_spec.begin(), 75, spec);
        std::copy_n(m_sa_scope.begin(), 75, scope);
        spec[75] = m_sa_scope[0] & 0xFF; // Winamp's buffer: the scope follows the spectrum (read as unsigned)
        return m_sa_ok;
    }
    int vu_meter(bool right) override { return m_vu.get(right); }

    // Our playlist's command bar sits in that status bar (bar_in_status): the button of that label clicked, after
    // the script returns (its menu runs a modal loop).
    void status_command(GuiObject& status, const std::wstring& name) override {
        static const wchar_t* const names[5] = {L"Add", L"Rem", L"Sel", L"Misc", L"List"};
        int i = 0;
        while (i < 5 && _wcsicmp(names[i], name.c_str()) != 0) ++i;
        if (i == 5) return;
        for (auto& [l, w] : m_windows)
            for (auto& e : w->embedded)
                if (e.playlist && e.bar && e.status.get() == &status)
                    fb2k::inMainThread([bar = e.bar, i] {
                        if (!IsWindow(bar) || !bar_in_status(bar)) return;
                        HDC dc = GetDC(bar);
                        const RECT r = bar_button(bar, dc, i);
                        ReleaseDC(bar, dc);
                        bar_click(bar, POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2});
                    });
    }

    // Our playlist's command bar in that status bar: Add..Misc on the left, List on the right.
    std::pair<int, int> status_button_widths(const GuiObject& status) override {
        for (auto& [l, w] : m_windows)
            for (auto& e : w->embedded)
                if (e.playlist && e.bar && !e.no_bar && e.status.get() == &status && m_engine) {
                    int left = 0;
                    for (int k = 0; k < 4; ++k) left += status_button_width(*m_engine, k);
                    return {left, status_button_width(*m_engine, 4)};
                }
        return {0, 0};
    }

    void action(const std::string& action_in, const std::string& param, Layout* from) override {
        const std::string a = to_lower(action_in);
        const std::string p = to_lower(param);
        if (a == "play") {
            // a track starts unless it's only unpaused: a seek right after it waits for it (Quinto_5.4's Auto Play,
            // at the skin's start: System.play, then seekTo the kept position)
            if (!playback_control::get()->is_paused()) {
                m_track_starting = true;
                m_pending_seek_ms = -1;
            }
            player::play();
        }
        else if (a == "pause") player::pause();
        else if (a == "stop") player::stop_button();
        else if (a == "prev") player::prev_button();
        else if (a == "next") player::next_button();
        else if (a == "eject") player::open_files();
        // Load directory / Load URL (gen_ff): foobar2000's Add folder / Add location (they add to the playlist)
        else if (a == "eject_dir") standard_commands::main_add_directory();
        // gen_ff's ML_SendTo: the library's Send to menu for the current entry, at the click; foobar2000's context menu
        // of the playing track (else the focused one) there
        else if (a == "ml_sendto") {
            POINT pt{};
            GetCursorPos(&pt);
            const auto it = from ? m_windows.find(from) : m_windows.end();
            player::show_track_menu(it != m_windows.end() && it->second->wnd ? it->second->wnd : core_api::get_main_window(), pt);
        }
        else if (a == "eject_url") standard_commands::main_add_location();
        else if (a == "eq_reset") { // gen_ff: the ten bands to 0 dB, the preamp kept
            eq::Values v = eq::get();
            v.bands.fill(50);
            eq::set(v);
        }
        else if (a == "rewind_5s") standard_commands::run_main(standard_commands::guid_seek_back_5s); // gen_ff's -/+5 s
        else if (a == "ffwd_5s") standard_commands::run_main(standard_commands::guid_seek_ahead_5s);
        else if (a == "close" || a == "close_window") {
            if (!from || !from->container || iequals(from->container->id, "main")) standard_commands::main_exit();
            // Container::close: a dynamic one (System.newDynamicContainer) destroyed, as a script's close(), so the
            // script's isObjectValid on it reads false (-Graviton-'s file selector opens again)
            else if (from->container->script_made && m_engine) m_engine->destroy_container(from->container);
            else from->container->hide();
        } else if (a == "minimize") {
            minimize();
        } else if (a == "toggle") toggle_container(p);
        else if (a == "switch") {
            if (from && from->container) from->container->switch_to(from->container->get_layout(param));
        } else if (a == "menu" && p == "presets") {
            const POINT pt = cursor_pos();
            const auto it = from ? m_windows.find(from) : m_windows.end();
            HWND owner = it != m_windows.end() ? it->second->wnd : main_window();
            if (!owner) owner = m_app;
            eq::presets_menu(owner, [&](HMENU menu) {
                SetForegroundWindow(owner);
                return UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, owner, nullptr));
            });
        } else if (a == "controlmenu") {
            show_window_menu(cursor_pos(), from);
        } else if (a == "menu" || a == "sysmenu" || a == "windowmenu" || a == "main_menu" || a == "vid_misc" || a == "vis_menu") {
            // VID_Misc: Winamp's video options menu; foobar2000 plays no video, so our main menu instead
            show_menu(cursor_pos(), from);
        } else if (a == "wa5:prefs") {
            // WA5:Prefs: Winamp's Preferences at the page its param numbers (IPC_OPENPREFSTOPAGE; none: nothing).
            // 42 Playback: foobar2000's Playback page; 33 Visualization: ours that picks the vis element; any other
            // page: Preferences as they were left.
            if (p.empty()) return;
            const int page = atoi(p.c_str());
            if (page == 42) ui_control::get()->show_preferences(preferences_page::guid_playback);
            else if (page == 33) ui_control::get()->show_preferences(guids::prefs_modern_skins_page);
            else standard_commands::main_preferences();
        } else if (a == "vis_cfg") {
            // VIS_CFG: Winamp's vis plug-in settings; ours: the page that picks the element the skin's vis window holds
            ui_control::get()->show_preferences(guids::prefs_modern_skins_page);
        } else if (a == "prefs" || a == "preferences") standard_commands::main_preferences();
        else if (a == "about") standard_commands::main_about();
        else if (a == "eq_toggle") eq::set_enabled(!eq::enabled());
        else if (a == "eq_auto") {
            config::eq_auto = !config::eq_auto.get();
            sync_toggle_buttons();
        }
        else if (a == "view_file_info" || a == "trackinfo") player::show_file_info(); // trackinfo: gen_ff's ACTION_TRACKINFO
        else if (a == "show_playing") {
            for (auto& [l, w] : m_windows)
                for (auto& e : w->embedded)
                    if (e.list) e.list->show_playing();
        }
        else if (a == "toggle_always_on_top") standard_commands::run_main(standard_commands::guid_main_always_on_top);
        else if (a == "volume_up") set_volume(volume() + 8);
        else if (a == "volume_down") set_volume(volume() - 8);
        else if (a == "reload_skin") load_skin(m_skin_path);
        // toggle_shuffle / toggle_repeat: gen_ff's (on/off)
        else if (a == "shuffle" || a == "toggle_shuffle") player::set_order(player::order_state().shuffle ? "Default" : "Shuffle (tracks)");
        else if (a == "repeat" || a == "toggle_repeat") player::set_order(player::order_state().repeat ? "Default" : "Repeat (playlist)");
    }

    // The window a TOGGLE parameter names: the skin's container, else our stand-in for Winamp's window
    // (window_alias) when it's open or exists.
    Container* find_toggle_target(const std::string& p) const {
        if (!m_engine) return nullptr;
        const std::string alias = window_alias(p);
        if (alias == "pledit") {
            // not one without a layout (Mogyoro's "playlist", component="guid:pl", only bitmaps and a groupdef): no
            // window can show it; Winamp's playlist then opens in the skin's generic frame (open_fallback_playlist)
            for (const char* id : {"pledit", "pl", "playlist", "playlisteditor"})
                if (Container* c = m_engine->find_container(id); c && !c->layouts.empty() && shows_playlist(*c)) return c;
            // a container of another id for Winamp's playlist component, holding it (Barracuda_Winamp's "normal";
            // not Fiery_Gear's browser, component="guid:pl" around a web page: Winamp shows its own playlist too)
            for (const auto& c : m_engine->containers()) {
                if (c->component != "pledit") continue;
                std::vector<GuiObject*> holders;
                for (const auto& l : c->layouts) find_playlist_holders(*l, holders);
                if (!holders.empty()) return c.get();
            }
            return m_engine->find_container(fallback_playlist_id);
        }
        if (alias == "library" || alias == "vis" || alias == "video") {
            for (const char* id : alias == "library" ? std::initializer_list<const char*>{"ml", "library"}
                                  : alias == "vis"   ? std::initializer_list<const char*>{"avs", "vis"}
                                                     : std::initializer_list<const char*>{"video"})
                if (Container* c = m_engine->find_container(id)) return c;
            const GUID g = bucket_element(alias.c_str()).guid;
            return g == pfc::guid_null ? nullptr : m_engine->find_container(element_container_id(g));
        }
        if (alias == "eq") return m_engine->find_container("eq");
        std::string id = trim(p);
        if (to_lower(id).rfind("guid:", 0) == 0) id = id.substr(5);
        return m_engine->find_container(id);
    }

    // gen_ff's createPl at start (SkinEmbedder) for a skin without a playlist window of its own: the scripts have their
    // say first, as for a toggle (onGetCancelComponent / onLookForComponent: Tuneup_v1 shows its hidden playlist group,
    // whose WindowHolder then holds the playlist); with the playlist open last time, or a WindowHolder of the skin's
    // for it. Our generic frame then only when it was open and neither a script took it nor one of the skin's holders
    // came into view for it (Wasabi's getSuitableWindowHolder: a visible empty one first).
    void open_playlist_at_start() {
        if (!m_engine) return;
        const bool was_open = m_store.get(open_key(fallback_playlist_id), L"") == L"1";
        bool own = false, holder = false;
        std::vector<GuiObject*> before;
        for (const auto& c : m_engine->containers()) {
            if (c->id == fallback_playlist_id) continue;
            for (const char* id : {"pledit", "pl", "playlist", "playlisteditor"})
                if (iequals(c->id, id) && !c->layouts.empty() && shows_playlist(*c)) own = true;
            for (const auto& l : c->layouts) {
                std::vector<GuiObject*> hs;
                find_playlist_holders(*l, hs);
                if (!hs.empty() && c->component == "pledit") own = true;
                holder = holder || !hs.empty();
                for (GuiObject* h : hs)
                    if (l->shown && h->is_visible()) before.push_back(h);
            }
        }
        if (own || (!was_open && !holder)) {
            if (was_open)
                if (Container* c = open_fallback_playlist()) c->show();
            return;
        }
        if (scripts_took_toggle("pledit", false)) return;
        for (const auto& c : m_engine->containers())
            for (const auto& l : c->layouts) {
                std::vector<GuiObject*> hs;
                find_playlist_holders(*l, hs);
                for (GuiObject* h : hs)
                    if (l->shown && h->is_visible() && std::find(before.begin(), before.end(), h) == before.end()) {
                        for (auto& [lw, w] : m_windows) sync_embedded(*w);
                        return;
                    }
            }
        if (was_open)
            if (Container* c = open_fallback_playlist()) c->show();
    }

    // The skin's playlist window, else the generic frame holding the playlist (created on demand).
    Container* open_fallback_playlist() {
        if (!m_engine) return nullptr;
        if (Container* c = find_toggle_target("pl")) return c;
        Container* c = m_engine->open_component(fallback_playlist_id, L"Playlist Editor", true);
        if (c)
            for (const auto& l : c->layouts)
                if (GuiObject* h = find_window_holder(*l)) {
                    h->set_param("param", "guid:pl");
                    h->set_param("noshowcmdbar", "1"); // Winamp moves the command bar into the frame's status bar
                }
        return c;
    }

    // Engine::hook_component_toggle: true when a script cancelled the toggle of one of Winamp's windows or took it
    // (shown in a WindowHolder of its own, or that one closed).
    bool scripts_took_toggle(const std::string& alias, bool open) {
        if (!m_engine || m_engine->hook_component_toggle(alias, open) == Engine::ComponentHook::none) return false;
        for (auto& [l, w] : m_windows) sync_embedded(*w);
        sync_toggle_buttons();
        return true;
    }

    void toggle_container(const std::string& p) {
        const std::string alias = window_alias(p);
        Container* c = find_toggle_target(p);
        // the playlist in one of the skin's holders and no window of it open: open there, the toggle closes it
        const bool held = alias == "pledit" && !(c && c->visible) && m_engine && m_engine->playlist_in_holder();
        if (scripts_took_toggle(alias, (c && c->visible) || held)) return;
        if (held) return; // Winamp takes it out of the holder; ours stays shown there unless a script hides it
        if (alias == "library" || alias == "vis" || alias == "video") {
            // no window of the skin's: the element chosen in Options in a generic window
            if (!c || element_of(c) != pfc::guid_null || c->video) {
                open_bucket(alias);
                return;
            }
        } else if (!c && alias == "preferences") {
            standard_commands::main_preferences();
            return;
        } else if (!c && alias == "about") {
            standard_commands::main_about();
            return;
        } else if (!c && alias == "colorthemes") {
            // gen_ff's onCreateExternalWindowGuid: its preferences at the Color Themes tab; ours at the Themes page
            ui_control::get()->show_preferences(guids::prefs_modern_themes_page);
            return;
        }
        if (!c && alias == "pledit") c = open_fallback_playlist();
        if (c) {
            if (c->visible) c->hide();
            else c->show();
            sync_toggle_buttons();
        }
    }

    // Buttons whose param names a window light up while it's open: "action=TOGGLE param=pl", but any action
    // (Wasabi's Button::onShowWindow/onHideWindow compare only the param). A param naming no window leaves the
    // button as it is (no show/hide ever reaches it: Chicken_Little's TOGGLE leftbt1, lit by its script), unless
    // it's one of Winamp's own windows (ours: a fallback element, off while closed).
    // A window's button changed fires onActivate (setActivatedButton, as Engine::notify_window_toggled; -MfS3-'s
    // LEDs), after the walk (its scripts may change the layouts).
    void sync_toggle_buttons() {
        if (!m_engine) return;
        m_engine->sync_cfg_objects(); // cfgattrib= (as Wasabi's onReloadConfig)
        std::vector<Ref<Button>> changed;
        for (const auto& c : m_engine->containers())
            for (const auto& l : c->layouts) sync_toggle_buttons(*l, changed);
        for (const auto& b : changed)
            if (b->alive()) b->fire("onactivate", {Value::of_int(b->activated ? 1 : 0)});
    }
    void sync_toggle_buttons(Group& g, std::vector<Ref<Button>>& changed) {
        for (const auto& o : g.children) {
            if (auto* b = dynamic_cast<Button*>(o.get())) {
                if (!b->cfgattrib.empty()) continue; // Engine::sync_cfg_objects
                if (!own_state_action(b->action) && !b->param.empty()) {
                    Container* t = find_toggle_target(to_lower(b->param));
                    const std::string alias = window_alias(b->param);
                    if (!t && (b->action != "toggle" || alias.empty())) continue;
                    // a component shown in a visible window holder (MIDISUI's playlist inside its main window) is
                    // shown, as in Winamp: its own container stays hidden then. Only for a param naming it by GUID:
                    // Wasabi matches a hosted window by its GUID (LCDx's "pledit", a container id, stays unlit)
                    const std::string lp = to_lower(trim(b->param));
                    const bool by_guid = lp.rfind("guid:", 0) == 0 || lp.rfind("{", 0) == 0;
                    const bool on = (t && t->visible) || (by_guid && m_engine->component_visible(alias));
                    if (b->activated != on) {
                        b->activated = on;
                        b->invalidate();
                        changed.emplace_back(b);
                    }
                } else if (b->action == "eq_toggle" || b->action == "eq_auto") {
                    const bool on = b->action == "eq_toggle" ? eq::enabled() : config::eq_auto.get();
                    if (b->activated != on) {
                        b->activated = on;
                        b->invalidate();
                    }
                } else if (b->toggle && (b->action == "repeat" || b->action == "toggle_repeat" || b->action == "shuffle" ||
                                         b->action == "toggle_shuffle")) {
                    // foobar2000's playback order (changed there or by the button)
                    const auto st = player::order_state();
                    const bool on = b->action.find("repeat") != std::string::npos ? st.repeat : st.shuffle;
                    if (b->activated != on) {
                        b->activated = on;
                        b->invalidate();
                    }
                }
            } else if (auto* sub = dynamic_cast<Group*>(o.get())) {
                sync_toggle_buttons(*sub, changed);
            }
        }
    }

    // --- playback callbacks ----------------------------------------------------------------------

    // Playback notifications, registered from init() (a callback object can't exist before fb2k services do).
    class Callbacks : public play_callback_impl_base, public playlist_callback_single_impl_base {
    public:
        explicit Callbacks(ModernUI& ui)
            : play_callback_impl_base(flag_on_playback_all | flag_on_volume_change),
              playlist_callback_single_impl_base(flag_on_playback_order_changed | flag_on_items_added | flag_on_items_removed |
                                                 flag_on_items_reordered | flag_on_items_selection_change | flag_on_items_modified |
                                                 flag_on_items_replaced | flag_on_playlist_switch | flag_on_item_focus_change),
              m_ui(ui) {}
        void on_playback_order_changed(t_size) override { m_ui.sync_toggle_buttons(); } // cfgattrib repeat/shuffle
        // the playlist's lengths (playlist_info) to count again
        // the stopped title (title(): the focused item's) may change with them too
        void on_items_added(t_size, metadb_handle_list_cref, const bit_array&) override { m_ui.m_pl_info_dirty = true; m_ui.post_title_check(); }
        void on_items_removed(const bit_array&, t_size, t_size) override { m_ui.m_pl_info_dirty = true; m_ui.post_title_check(); }
        void on_items_reordered(const t_size*, t_size) override { m_ui.m_pl_info_dirty = true; }
        void on_items_selection_change(const bit_array&, const bit_array&) override { m_ui.m_pl_info_dirty = true; }
        void on_items_modified(const bit_array&) override { m_ui.m_pl_info_dirty = true; m_ui.post_title_check(); }
        void on_items_replaced(const bit_array&, const pfc::list_base_const_t<playlist_callback::t_on_items_replaced_entry>&) override {
            m_ui.m_pl_info_dirty = true;
            m_ui.post_title_check();
        }
        void on_playlist_switch() override { m_ui.m_pl_info_dirty = true; m_ui.post_title_check(); }
        void on_item_focus_change(t_size, t_size) override { m_ui.post_title_check(); }
        void on_playback_new_track(metadb_handle_ptr t) override { m_ui.on_playback_new_track(t); }
        void on_playback_stop(play_control::t_stop_reason r) override { m_ui.on_playback_stop(r); }
        void on_playback_pause(bool p) override { m_ui.on_playback_pause(p); }
        void on_playback_seek(double t) override { m_ui.on_playback_seek(t); }
        void on_playback_dynamic_info_track(const file_info& i) override { m_ui.on_playback_dynamic_info_track(i); }
        void on_playback_dynamic_info(const file_info&) override { if (m_ui.m_engine) m_ui.m_engine->on_info_changed(); } // VBR bit rate
        void on_volume_change(float v) override { m_ui.on_volume_change(v); }

    private:
        ModernUI& m_ui;
    };

    // Any playlist's name, order or contents changed: PlDir lists fetch them again.
    class PlaylistsCallback : public playlist_callback_impl_base {
    public:
        explicit PlaylistsCallback(ModernUI& ui)
            : playlist_callback_impl_base(flag_on_items_added | flag_on_items_removed | flag_on_items_modified | flag_on_items_replaced |
                                          flag_on_playlist_created | flag_on_playlists_reorder | flag_on_playlists_removed |
                                          flag_on_playlist_renamed),
              m_ui(ui) {}
        void on_items_added(t_size, t_size, metadb_handle_list_cref, const bit_array&) override { ++m_ui.m_playlists_rev; }
        void on_items_removed(t_size, const bit_array&, t_size, t_size) override { ++m_ui.m_playlists_rev; }
        void on_items_modified(t_size, const bit_array&) override { ++m_ui.m_playlists_rev; }
        void on_items_replaced(t_size, const bit_array&, const pfc::list_base_const_t<t_on_items_replaced_entry>&) override {
            ++m_ui.m_playlists_rev;
        }
        void on_playlist_created(t_size, const char*, t_size) override { ++m_ui.m_playlists_rev; }
        void on_playlists_reorder(const t_size*, t_size) override { ++m_ui.m_playlists_rev; }
        void on_playlists_removed(const bit_array&, t_size, t_size) override { ++m_ui.m_playlists_rev; }
        void on_playlist_renamed(t_size, const char*, t_size) override { ++m_ui.m_playlists_rev; }

    private:
        ModernUI& m_ui;
    };
    int m_playlists_rev = 0;

    void on_playback_new_track(metadb_handle_ptr) {
        m_in_new_track = true;
        struct Leave { bool& b; ~Leave() { b = false; } } leave{m_in_new_track};
        m_track_starting = false;
        if (m_pending_seek_ms >= 0) {
            const int ms = m_pending_seek_ms;
            m_pending_seek_ms = -1;
            // after this callback: seeking from inside on_playback_new_track is a bug check of the core (a crash)
            in_main_thread([ms] {
                auto pc = playback_control::get();
                if (pc->is_playing()) pc->playback_seek(ms / 1000.0);
            });
        }
        m_shown_pos = -1;
        m_art_state = -1; // its art loading (ArtNotify)
        update_app_title();
        if (!m_engine) return;
        // as gen_ff (and the harness): the title first, then the status, whose text refresh brings the song info
        // after System.onTitleChange (Prakrit hides its mono/stereo lamps there, relit by the info text's change)
        m_engine->on_title_changed();
        post_play_status();
    }
    void on_playback_stop(play_control::t_stop_reason reason) {
        if (reason != playback_control::stop_reason_starting_another) {
            m_pending_seek_ms = -1;
            m_track_starting = false;
        }
        update_app_title();
        if (m_engine && reason != playback_control::stop_reason_starting_another) post_play_status();
    }
    void on_playback_pause(bool) {
        if (m_engine) post_play_status();
    }
    // As Winamp, which posts its status callback (Play.cpp: PostMessage IPC_CB_MISC_STATUS): gen_ff's onPlay /
    // onPause / onStop / onResume come after what was already asked of the player (wTunes' paused time: a seek
    // right after the pause is read in onPause). Once per batch; the status is read when it runs.
    bool m_status_posted = false;
    void post_play_status() {
        if (m_status_posted) return;
        m_status_posted = true;
        in_main_thread([this] {
            m_status_posted = false;
            if (m_engine) m_engine->on_play_status_changed();
        });
    }
    // Stopped, Winamp's title is its list's current entry, and gen_ff sends System.onTitleChange when that changes
    // (Baroque's cover pictures step on it): ours follows the focused item (title()). Winamp posts the callback
    // (Set.cpp set_caption: PostMessage IPC_CB_MISC_TITLE), so each title is taken as it changes and sent later, once
    // per batch of playlist changes, when the scripts read the entry current by then (Ebonite_2_1's notifier, opened
    // by the first track's title once the third is current, at the third's width). The engine sends only a title
    // other than the last.
    bool m_title_check_posted = false;
    std::vector<std::wstring> m_titles_pending;
    void post_title_check() {
        if (!m_engine) return;
        if (!playback_control::get()->is_playing()) {
            std::wstring t = title();
            if (m_titles_pending.empty() || m_titles_pending.back() != t) m_titles_pending.push_back(std::move(t));
        }
        if (m_title_check_posted) return;
        m_title_check_posted = true;
        in_main_thread([this] {
            m_title_check_posted = false;
            const std::vector<std::wstring> titles = std::move(m_titles_pending);
            m_titles_pending.clear();
            if (!m_engine || playback_control::get()->is_playing()) return;
            for (const std::wstring& t : titles)
                if (m_engine) m_engine->on_title_changed(false, &t);
        });
    }
    void on_playback_seek(double) { m_shown_pos = -1; } // System.onSeek: only the skin's own seeks (Engine::seek)
    void on_playback_dynamic_info_track(const file_info&) {
        if (m_engine) m_engine->on_title_changed();
    }
    void on_volume_change(float) {
        if (!m_engine) return;
        const bool was = m_in_volume_change;
        m_in_volume_change = true;
        m_engine->on_volume_changed();
        m_in_volume_change = was;
    }

    // --- playlist view switch --------------------------------------------------------------------
    // Like the classic UI: the playlist shows Winamp's own list unless a playlist view element (Default
    // UI's Playlist View or a Columns UI playlist) is switched on in the menu.

    // The switched-on view, or guid_null for Winamp's list.
    GUID hosted_view() const {
        const std::wstring s = m_store.get(L"plview.guid", L"");
        if (s.empty()) return pfc::guid_null;
        const GUID g = pfc::GUID_from_text(pfc::stringcvt::string_utf8_from_wide(s.c_str()));
        if (g == pfc::guid_null) return g;
        if (g == playlist_view_guid() || cui::find_panel(g)) return g;
        return pfc::guid_null; // its component is gone
    }

    // Menu click on a playlist view: switches to it, or back to Winamp's list when it's already shown.
    void toggle_view(const GUID& g) {
        const GUID cur = hosted_view();
        for (auto& [l, w] : m_windows) // saves the current view's settings; element windows stay
            if (element_of(l->container) == pfc::guid_null) destroy_embedded(*w);
        if (cur == g) {
            m_store.set(L"plview.guid", L"");
        } else {
            if (cur != pfc::guid_null) m_store.set(L"plview", L""); // another view: its settings don't apply
            m_store.set(L"plview.guid", wide(pfc::print_guid(g)));
        }
        m_store.save();
        for (auto& [l, w] : m_windows) sync_embedded(*w);
    }

    // --- UI element windows ----------------------------------------------------------------------
    // Other elements and panels open in generic skin windows (Engine::open_component), like Winamp's
    // windows of plugins the skin doesn't know. Open ones are reopened with the skin; settings per element.

    static std::wstring element_key(const GUID& g) { return L"elem:" + wide(pfc::print_guid(g)); }

    void toggle_element(const GUID& g) {
        if (!m_engine) return;
        const std::string id = element_container_id(g);
        if (Container* c = m_engine->find_container(id); c && c->visible) {
            c->hide();
        } else if (Container* c2 = open_element(g)) {
            c2->show();
        }
        save_elements();
    }

    Container* open_element(const GUID& g) {
        pfc::string8 name;
        if (!element_name(g, name)) return nullptr; // its component is gone
        return m_engine->open_component(element_container_id(g), wide(name));
    }

    // Which element windows are open, for the next start.
    void save_elements() {
        if (!m_engine || m_unloading) return;
        std::wstring list;
        for (const auto& c : m_engine->containers()) {
            const GUID g = element_of(c.get());
            if (g == pfc::guid_null || !c->visible) continue;
            if (!list.empty()) list += L";";
            list += wide(pfc::print_guid(g));
        }
        m_store.set(L"elements", list);
    }

    void restore_elements() {
        if (!m_engine) return;
        const std::wstring list = m_store.get(L"elements", L"");
        size_t pos = 0;
        while (pos < list.size()) {
            size_t end = list.find(L';', pos);
            if (end == std::wstring::npos) end = list.size();
            const GUID g = pfc::GUID_from_text(pfc::stringcvt::string_utf8_from_wide(list.substr(pos, end - pos).c_str()));
            if (g != pfc::guid_null)
                if (Container* c = open_element(g)) c->show();
            pos = end + 1;
        }
    }

    // Winamp's playlist colors with a modern skin, as gen_ff's doplaylistcolors(): the skin's own
    // pledit.txt when it has one (over Winamp's defaults), else Wasabi's list colors with its contrast
    // fixes. Values keep that code's int formats (COLORREF, and 0xRRGGBB where it swaps them), so its
    // channel quirks carry over.
    ListColors list_colors() const {
        if (!m_engine) return ListColors{RGB(0, 0, 0), RGB(0, 255, 0), RGB(0, 0, 198), RGB(255, 255, 255)}; // Winamp's own
        const modern::PlaylistColors c = modern::playlist_colors(m_engine->skin());
        return ListColors{c.background, c.text, c.selected_bg, c.current};
    }

    // The playlist font of the Font options, for a hosted playlist view ("Set font settings to Default UI");
    // made again when the options change.
    HFONT playlist_font() {
        if (!m_pl_font) {
            const pfc::string8 face = config::pl_skin_font.get() ? pfc::string8("Arial") : pfc::string8(config::pl_font.get());
            LOGFONTW lf{};
            lf.lfHeight = -std::clamp(static_cast<int>(config::pl_font_size.get()), config::pl_font_size_min, config::pl_font_size_max);
            lf.lfWeight = FW_NORMAL;
            lf.lfCharSet = DEFAULT_CHARSET;
            lf.lfQuality = config::pl_font_smooth.get() ? DEFAULT_QUALITY : NONANTIALIASED_QUALITY;
            wcsncpy_s(lf.lfFaceName, pfc::stringcvt::string_wide_from_utf8(face).get_ptr(), _TRUNCATE);
            m_pl_font = CreateFontIndirectW(&lf);
        }
        return m_pl_font;
    }
    void update_playlist_view_font() {
        HFONT old = std::exchange(m_pl_font, nullptr);
        for (auto& [l, w] : m_windows)
            for (auto& e : w->embedded)
                if (e.element) style_element(*e.element, e.playlist);
        if (old) DeleteObject(old); // after the views moved to the new one
    }
    // foobar2000's elements in the skin's windows (Default UI's; a Columns UI panel keeps its own), as in classic
    // skins: the skin's list colors (as Winamp's Media Library takes the modern skin's, gen_ff's doplaylistcolors);
    // a hosted playlist view also the playlist font of the Font options with "Set font settings to Default UI"
    void style_element(HostedElement& el, bool playlist) {
        const ListColors c = list_colors();
        el.set_colors(HostColors{c.background, c.text, c.current, c.selected_bg});
        if (playlist) el.set_list_font(config::playlist_view_skin_font.get() ? playlist_font() : nullptr);
    }

    // --- menu ------------------------------------------------------------------------------------

    // A visualizer's modes, as Wasabi's SAWnd: the choice becomes the global mode every Vis follows.
    void show_vis_menu(HWND owner, Vis& v, POINT pt) {
        Ref<GuiObject> keep(&v);
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING | (v.mode == 0 ? MF_CHECKED : 0), 1 + 0, L"No visualization");
        AppendMenuW(menu, MF_STRING | (v.mode == 1 ? MF_CHECKED : 0), 1 + 1, L"Spectrum analyzer");
        AppendMenuW(menu, MF_STRING | (v.mode == 2 ? MF_CHECKED : 0), 1 + 2, L"Oscilloscope");
        SetForegroundWindow(owner);
        const UINT cmd = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, owner, nullptr));
        DestroyMenu(menu);
        if (cmd && v.alive() && m_engine) {
            v.mode = int(cmd) - 1;
            v.invalidate();
            m_engine->cfg_set(cfg_sa_mode, v.mode);
        }
    }

    // gen_ff's control menu (button action CONTROLMENU; "Window settings" in the right-click menu) for a window: its
    // Opacity and Scaling, Winamp's steps (Engine::set_opacity / set_scale: every window when linked). Not Winamp's
    // custom opacity, its auto-opacity on hover / focus and Docked Toolbar. Ids: first + the opacity steps, then the
    // scale steps.
    static constexpr int opacity_steps[] = {100, 90, 80, 70, 60, 50, 40, 30, 20, 10};
    static constexpr int scale_steps[] = {50, 75, 100, 125, 150, 200, 250, 300};
    static constexpr UINT window_menu_ids = UINT(std::size(opacity_steps) + std::size(scale_steps));
    HMENU window_menu(const Layout* l, UINT first) {
        HMENU opacity = CreatePopupMenu();
        const int v = m_engine ? m_engine->opacity_pct(l) : 100;
        for (size_t i = 0; i < std::size(opacity_steps); ++i) {
            const std::wstring label = std::to_wstring(opacity_steps[i]) + L"%";
            AppendMenuW(opacity, MF_STRING | (v == opacity_steps[i] ? MF_CHECKED : 0) | (m_engine ? 0 : MF_GRAYED), first + UINT(i), label.c_str());
        }
        first += UINT(std::size(opacity_steps));
        HMENU scaling = CreatePopupMenu();
        const int u = int(std::lround((m_engine ? m_engine->scale(l) : 1.0) * 100));
        bool step = false;
        for (size_t i = 0; i < std::size(scale_steps); ++i) {
            const std::wstring label = std::to_wstring(scale_steps[i]) + L"%";
            AppendMenuW(scaling, MF_STRING | (u == scale_steps[i] ? MF_CHECKED : 0) | (m_engine ? 0 : MF_GRAYED), first + UINT(i), label.c_str());
            step |= u == scale_steps[i];
        }
        if (!step) { // as Winamp's "Custom (N%)" (not its dialog); set with the scale grip, a script or prefs Modern > Scale
            AppendMenuW(scaling, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(scaling, MF_STRING | MF_CHECKED | MF_GRAYED, 0, (L"Custom (" + std::to_wstring(u) + L"%)").c_str());
        }
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opacity), L"&Opacity");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(scaling), L"&Scaling");
        return menu;
    }
    // A window menu command (first: window_menu's); false when it's none of them.
    bool window_menu_command(const Ref<Layout>& l, UINT cmd, UINT first) {
        if (cmd < first || cmd >= first + window_menu_ids) return false;
        if (!m_engine || (l && !l->alive())) return true;
        const UINT i = cmd - first;
        if (i < std::size(opacity_steps)) m_engine->set_opacity(l.get(), opacity_steps[i]);
        else m_engine->set_scale(l.get(), scale_steps[i - std::size(opacity_steps)] / 100.0);
        return true;
    }
    void show_window_menu(POINT pt, Layout* from) {
        Ref<Layout> keep(from);
        HMENU menu = window_menu(from, 1);
        const UINT cmd = track_menu(menu, pt, nullptr, from); // owned by the window it is for, not the main one
        DestroyMenu(menu);
        window_menu_command(keep, cmd, 1);
    }

    // --- the skin's menu bar (Wasabi's Menu objects) ---------------------------------------------------------------

    // The open menu bar menu: XuiMenu's state while its menu runs (spawnMenu's monitoring)
    struct MenuBarState {
        bool active = false;
        Ref<GuiObject> menu, next; // the open Menu; the one to open once it's closed (hover, Left / Right)
        HWND owner = nullptr;      // the Menu's window: the menu's WM_MENUSELECT
        HHOOK hook = nullptr;
        POINT origin{};            // the cursor at the opening: no switch before it moves
        HMENU top = nullptr, cur = nullptr; // the menu itself; the one the selection is in
        bool sub_selected = false;          // the selection opens a submenu
        Ref<GuiObject> closed;              // the last one closed, and when: its closing click doesn't reopen it
        DWORD closed_at = 0;
    } m_bar;

    void open_menu(Menu& m) override {
        if (m_bar.active) { // another one asked while one is open (a script): switch to it
            if (&m != m_bar.menu.get()) {
                m_bar.next = Ref<GuiObject>(&m);
                EndMenu();
            }
            return;
        }
        // XuiMenu's disablespawn: the click that closed its menu doesn't open it again
        if (m_bar.closed.get() == &m && LONG(DWORD(GetMessageTime()) - m_bar.closed_at) <= 0) return;
        Ref<GuiObject> keep(&m);
        in_main_thread([this, keep] { run_menu_bar(keep); }); // after the click: the menu runs its own loop
    }
    void close_menu() override {
        if (m_bar.active) EndMenu();
    }
    // XuiMenu::switchToMenu: only a Menu of the same menugroup
    bool switch_menu(Menu* to) {
        auto* cur = dynamic_cast<Menu*>(m_bar.menu.get());
        if (!m_bar.active || !cur || !to || to == cur || !to->alive() || !iequals(to->menugroup, cur->menugroup)) return false;
        m_bar.next = Ref<GuiObject>(to);
        EndMenu();
        return true;
    }
    void menu_step(int dir) override {
        if (auto* cur = dynamic_cast<Menu*>(m_bar.menu.get())) switch_menu(cur->sibling(dir > 0 ? cur->next : cur->prev));
    }
    // The Menu object under a screen point, in one of the skin's windows
    Menu* menu_at(POINT pt) {
        HWND h = WindowFromPoint(pt);
        for (auto& [l, w] : m_windows) {
            if (w->wnd != h || !l->shown) continue;
            RECT wr;
            GetWindowRect(h, &wr);
            for (GuiObject* o = l->hit_child(to_layout({pt.x - wr.left, pt.y - wr.top}, l)); o; o = o->parent())
                if (auto* m = dynamic_cast<Menu*>(o)) return m;
            return nullptr;
        }
        return nullptr;
    }
    // The menu's messages (WH_MSGFILTER): the mouse onto another Menu of the bar, Left / Right along it
    // (XuiMenu::timerCheck, onTrappedLeft / onTrappedRight). True: eaten.
    bool menu_bar_message(const MSG& msg) {
        auto* cur = dynamic_cast<Menu*>(m_bar.menu.get());
        if (!cur || !cur->alive()) return false;
        if (msg.message == WM_MOUSEMOVE) {
            if (msg.pt.x != m_bar.origin.x || msg.pt.y != m_bar.origin.y) switch_menu(menu_at(msg.pt));
        } else if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_LEFT && m_bar.cur == m_bar.top) {
                menu_step(-1);
                return true;
            }
            if (msg.wParam == VK_RIGHT && !m_bar.sub_selected) {
                menu_step(1);
                return true;
            }
        }
        return false;
    }
    static LRESULT CALLBACK s_menu_bar_hook(int code, WPARAM wp, LPARAM lp) {
        if (code == MSGF_MENU && g_ui && g_ui->m_bar.active && g_ui->menu_bar_message(*reinterpret_cast<const MSG*>(lp))) return TRUE;
        return CallNextHookEx(nullptr, code, wp, lp);
    }
    // Opens the Menu, then each one the user moves on to.
    void run_menu_bar(Ref<GuiObject> start) {
        if (m_bar.active || !m_engine) return;
        Ref<GuiObject> cur = start;
        while (cur && cur->alive()) {
            auto* m = dynamic_cast<Menu*>(cur.get());
            Layout* l = m ? m->layout() : nullptr;
            const auto it = l ? m_windows.find(l) : m_windows.end();
            if (!m || it == m_windows.end() || !it->second->wnd || !l->shown) break;
            const RECT r = to_screen(*l, m->rect());
            m_bar.active = true;
            m_bar.menu = cur;
            m_bar.next = {};
            m_bar.owner = it->second->wnd;
            GetCursorPos(&m_bar.origin);
            m_bar.hook = SetWindowsHookExW(WH_MSGFILTER, s_menu_bar_hook, nullptr, GetCurrentThreadId());
            m->set_spawned(true);
            Ref<Layout> keep_layout(l);
            open_named_menu(m->menu, l, r);
            if (m_bar.hook) UnhookWindowsHookEx(m_bar.hook);
            Ref<GuiObject> next = m_bar.next;
            m_bar.active = false;
            m_bar.hook = nullptr;
            m_bar.menu = {};
            m_bar.next = {};
            m_bar.closed = cur;
            m_bar.closed_at = GetTickCount();
            if (cur->alive()) m->set_spawned(false);
            // The menu took the mouse at the button-down: no button-up or leave reached the window, which still had
            // the Menu captured and hovered (it showed hover after, and nothing else in the window did)
            if (const auto wi = m_windows.find(keep_layout.get()); wi != m_windows.end()) reset_mouse(*wi->second);
            cur = next;
        }
    }
    void player_menu(const std::string& menu, Layout& l, const RECT& r) override {
        if (m_bar.active || m_windows.find(&l) == m_windows.end()) return;
        Ref<Layout> keep(&l);
        open_named_menu(menu, &l, to_screen(l, r));
    }
    // One of gen_ff's twelve menus (menu_supported's names) under r (screen)
    void open_named_menu(const std::string& which, Layout* l, const RECT& r) {
        const POINT pt{r.left, r.bottom};
        // main window: File, Play(back), Options (our menu's middle), View (Winamp's Windows), Help;
        // playlist: File, Playlist (foobar2000's Edit), Sort (our playlist Sort list menu), Help;
        // library: File, View (foobar2000's Library), Help
        if (which == "wa5:options") show_menu(pt, l, true, &r);
        else if (which == "wa5:pe_sort")
            playlist_actions::sort_menu(pt, [&](HMENU menu, POINT p) { return track_menu(menu, p, &r); });
        else
            player_menu(which == "wa5:file" || which == "wa5:pe_file" || which == "wa5:ml_file" ? mainmenu_groups::file
                        : which == "wa5:play"                                                   ? mainmenu_groups::playback
                        : which == "wa5:windows"                                                ? mainmenu_groups::view
                        : which == "wa5:ml_view"                                                ? mainmenu_groups::library
                        : which == "wa5:pe_playlist"                                            ? mainmenu_groups::edit
                                                                                                : mainmenu_groups::help,
                        pt, &r);
    }
    // A popup menu at pt (under the exclude rect: a menu bar's entry, kept uncovered), owned by the menu bar's
    // window while one runs, else by the window it was asked from (from), else the main window. The owner comes to
    // the front: the main window owning a menu opened in the playlist activated the main window.
    UINT track_menu(HMENU menu, POINT pt, const RECT* exclude, Layout* from = nullptr) {
        HWND owner = nullptr;
        if (m_bar.active) owner = m_bar.owner;
        else if (const auto it = from ? m_windows.find(from) : m_windows.end(); it != m_windows.end() && it->second->wnd)
            owner = it->second->wnd;
        if (!owner) owner = main_window();
        if (!owner) owner = m_app;
        SetForegroundWindow(owner);
        UINT flags = TPM_RETURNCMD | TPM_RIGHTBUTTON;
        if (m_bar.active) {
            m_bar.top = m_bar.cur = menu; // WM_MENUSELECT reaches the owner: no TPM_NONOTIFY
            m_bar.sub_selected = false;
        } else flags |= TPM_NONOTIFY;
        TPMPARAMS tp{sizeof(tp), {}};
        if (exclude) {
            tp.rcExclude = *exclude;
            flags |= TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL;
        }
        return UINT(TrackPopupMenuEx(menu, flags, pt.x, pt.y, owner, exclude ? &tp : nullptr));
    }
    // One of foobar2000's main menus (File, Playback, View, Help)
    void player_menu(const GUID& group, POINT pt, const RECT* exclude) {
        auto mgr = mainmenu_manager::get();
        mgr->instantiate(group);
        HMENU menu = CreatePopupMenu();
        const bool shortcuts = standard_config_objects::query_show_keyboard_shortcuts_in_menus();
        mgr->generate_menu_win32(menu, 1, 0xFFFE, shortcuts ? mainmenu_manager::flag_show_shortcuts : 0);
        const UINT cmd = track_menu(menu, pt, exclude);
        DestroyMenu(menu);
        if (cmd) mgr->execute_command(cmd - 1);
    }

    // foobar2000's playlists as menu items first.., the active one checked (picking one: run_playlists_item)
    static HMENU playlists_menu(UINT first, UINT last) {
        auto pm = playlist_manager::get();
        HMENU m = CreatePopupMenu();
        const size_t count = std::min<size_t>(pm->get_playlist_count(), last - first + 1);
        const size_t active = pm->get_active_playlist();
        for (size_t i = 0; i < count; ++i) {
            pfc::string8 name;
            pm->playlist_get_name(i, name);
            std::wstring label = wide(name);
            for (size_t at = 0; (at = label.find(L'&', at)) != std::wstring::npos; at += 2) label.insert(at, 1, L'&');
            AppendMenuW(m, MF_STRING | (i == active ? MF_CHECKED : 0), first + UINT(i), label.c_str());
        }
        if (!count) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"(no playlists)");
        return m;
    }
    // PE_ListOfLists (gen_ff: the library's playlists in a menu at the button's top left): foobar2000's playlists,
    // picking one makes it active
    void playlists_popup(Layout& l, const RECT& r) override {
        if (m_windows.find(&l) == m_windows.end()) return;
        const RECT s = to_screen(l, r);
        HMENU m = playlists_menu(1, 0xFFFE);
        const UINT cmd = track_menu(m, POINT{s.left, s.top}, nullptr, &l);
        DestroyMenu(m);
        auto pm = playlist_manager::get();
        if (cmd && cmd - 1 < pm->get_playlist_count()) pm->set_active_playlist(cmd - 1);
    }

    // middle_only: the menu bar's Options menu, the part between the window's own items and foobar2000's menus
    void show_menu(POINT pt, Layout* from, bool middle_only = false, const RECT* exclude = nullptr) {
        enum : UINT { id_skin_first = 1, id_skin_last = 0x3FF,
                      id_open_folder = 0x800, id_reload, id_autoscroll,
                      id_view_first = 0x900, id_view_last = 0xFFF, id_close = 0x1000, id_lock_ui, id_toggle_eq,
                      id_toggle_pl, id_window_settings = 0x400 /* + window_menu_ids */, id_exit = 0x100F, id_window_first = 0x1010, id_window_last = 0x10FF, id_playlist_first = 0x1100, id_playlist_last = 0x17FF,
                      id_option_first = 0x1800, id_option_last = 0x1BFF, id_theme_first = 0x1C00, id_theme_last = 0x1FFF };
        constexpr UINT stride = 0x1000; // foobar2000's menus from 2 * stride
        static const std::pair<const GUID*, const wchar_t*> roots[] = {
            {&mainmenu_groups::file, L"&File"},         {&mainmenu_groups::edit, L"&Edit"},
            {&mainmenu_groups::view, L"&View"},         {&mainmenu_groups::playback, L"&Playback"},
            {&mainmenu_groups::library, L"&Library"},   {&mainmenu_groups::help, L"&Help"},
        };
        HMENU menu = CreatePopupMenu();
        // As in the classic UI: the clicked window's own actions, then Winamp's, then foobar2000's menus.
        Container* own = from && m_engine && !middle_only ? from->container : nullptr;
        const std::string own_id = own ? own->id : std::string();
        const bool own_main = own && iequals(own->id, "main");
        Ref<Layout> keep_from(own ? from : nullptr); // the menu runs a message loop
        if (own) {
            AppendMenuW(menu, MF_STRING | (own_main ? MF_GRAYED : 0), id_close, L"&Close"); // the main window: Exit below
            if (own_main)
                AppendMenuW(menu, MF_STRING | (config::autoscroll.get() ? MF_CHECKED : 0), id_autoscroll, L"Autoscroll song &title");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(window_menu(from, id_window_settings)), L"&Window settings");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        Container* eq_c = find_toggle_target("eq");
        Container* pl_c = find_toggle_target("pl");
        AppendMenuW(menu, MF_STRING | (eq_c ? 0 : MF_GRAYED) | (eq_c && eq_c->visible ? MF_CHECKED : 0), id_toggle_eq, L"E&qualizer");
        AppendMenuW(menu, MF_STRING | (pl_c && pl_c->visible ? MF_CHECKED : 0), id_toggle_pl, L"Pla&ylist"); // no skin playlist: the generic frame
        // The skin's other windows (User Guide, Color Themes...), as Winamp's Windows menu: not the main
        // window, the two above, the generic component frame or our UI element windows.
        std::vector<std::string> windows;
        if (m_engine)
            for (const auto& c : m_engine->containers()) {
                if (c.get() == eq_c || c.get() == pl_c || iequals(c->id, "main") || c->dynamic || c->video || c->nomenu || c->layouts.empty() ||
                    c->id.rfind(element_prefix, 0) == 0 || windows.size() > id_window_last - id_window_first)
                    continue;
                std::wstring label = c->name.empty() || c->name[0] == L':' ? widen(c->id) : c->name;
                for (size_t at = 0; (at = label.find(L'&', at)) != std::wstring::npos; at += 2) label.insert(at, 1, L'&');
                AppendMenuW(menu, MF_STRING | (c->visible ? MF_CHECKED : 0), id_window_first + UINT(windows.size()), label.c_str());
                windows.push_back(c->id);
            }
        const auto skins = skins_folder::list(); // both kinds: a classic one switches engines
        HMENU skins_menu = CreatePopupMenu();
        for (size_t i = 0; i < skins.size() && i <= id_skin_last - id_skin_first; ++i) {
            const bool cur = _wcsicmp(skins[i].path.c_str(), m_skin_path.c_str()) == 0;
            AppendMenuW(skins_menu, MF_STRING | (cur ? MF_CHECKED : 0),
                        id_skin_first + UINT(i), skins[i].name.c_str());
        }
        if (skins.empty()) AppendMenuW(skins_menu, MF_STRING | MF_GRAYED, 0, L"(skins folder is empty)");
        AppendMenuW(skins_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(skins_menu, MF_STRING, id_open_folder, L"Open skins &folder");
        AppendMenuW(skins_menu, MF_STRING | (m_engine ? 0 : MF_GRAYED), id_reload, L"&Reload skin");
        // UI elements, in the classic UI's two lists: playlist views switch the playlist, others open in
        // their own windows.
        std::vector<ElementInfo> views = list_elements();
        const size_t dui_count = views.size();
        for (auto& v : list_cui_panels(views)) views.push_back(std::move(v));
        {
            const GUID shown = hosted_view();
            HMENU dui = CreatePopupMenu(), cui_menu = CreatePopupMenu();
            pfc::string8 group[2];
            bool first[2] = {true, true};
            for (size_t i = 0; i < views.size() && i <= id_view_last - id_view_first; ++i) {
                const ElementInfo& v = views[i];
                const int k = i >= dui_count ? 1 : 0;
                HMENU sub = k ? cui_menu : dui;
                // each group: a separator and its name as an unclickable header
                if (first[k] || v.group != group[k]) {
                    if (!first[k]) AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
                    first[k] = false;
                    group[k] = v.group;
                    AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, wide(v.group).c_str());
                }
                bool on = false;
                if (v.playlist) on = v.guid == shown;
                else if (m_engine)
                    if (Container* c = m_engine->find_container(element_container_id(v.guid))) on = c->visible;
                AppendMenuW(sub, MF_STRING | (on ? MF_CHECKED : 0) | (m_engine || v.playlist ? 0 : MF_GRAYED),
                            id_view_first + UINT(i), wide(v.name).c_str());
            }
            if (!dui_count) AppendMenuW(dui, MF_STRING | MF_GRAYED, 0, L"(no UI elements)");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(dui), L"Default UI Ele&ments");
            if (views.size() > dui_count) AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(cui_menu), L"Columns &UI Panels");
            else DestroyMenu(cui_menu);
        }
        AppendMenuW(menu, MF_STRING | (config::lock_ui.get() ? MF_CHECKED : 0), id_lock_ui, L"Loc&k UI");
        // The skin's options and color themes, as Winamp's Options > Skin Options / Color Themes menus (the Options
        // and Themes pages of Preferences); grayed when the skin has none
        HMENU options_menu = CreatePopupMenu();
        const std::function<void(HMENU, const std::vector<SkinOption>&)> add_options = [&](HMENU to, const std::vector<SkinOption>& opts) {
            for (const SkinOption& o : opts) {
                std::wstring label = o.name;
                for (size_t at = 0; (at = label.find(L'&', at)) != std::wstring::npos; at += 2) label.insert(at, 1, L'&');
                if (o.folder) {
                    HMENU sub = CreatePopupMenu();
                    add_options(sub, o.children);
                    AppendMenuW(to, MF_POPUP | (o.children.empty() ? MF_GRAYED : 0), reinterpret_cast<UINT_PTR>(sub), label.c_str());
                } else if (o.id >= 0 && UINT(o.id) <= id_option_last - id_option_first) {
                    AppendMenuW(to, MF_STRING | (!o.command && o.checked ? MF_CHECKED : 0), id_option_first + UINT(o.id), label.c_str());
                }
            }
        };
        const std::vector<SkinOption> options = m_engine ? modern_ui::skin_options() : std::vector<SkinOption>();
        add_options(options_menu, options);
        AppendMenuW(menu, MF_POPUP | (options.empty() ? MF_GRAYED : 0), reinterpret_cast<UINT_PTR>(options_menu), L"Skin &Options");
        std::wstring current_theme;
        const std::vector<std::wstring> themes = m_engine ? modern_ui::color_themes(current_theme) : std::vector<std::wstring>();
        HMENU themes_menu = CreatePopupMenu();
        for (size_t i = 0; i < themes.size() && i <= id_theme_last - id_theme_first; ++i) {
            std::wstring label = themes[i];
            for (size_t at = 0; (at = label.find(L'&', at)) != std::wstring::npos; at += 2) label.insert(at, 1, L'&');
            AppendMenuW(themes_menu, MF_STRING | (themes[i] == current_theme ? MF_CHECKED : 0),
                        id_theme_first + UINT(i), label.c_str());
        }
        AppendMenuW(menu, MF_POPUP | (themes.empty() ? MF_GRAYED : 0), reinterpret_cast<UINT_PTR>(themes_menu), L"Color T&heme");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(skins_menu), L"&Skins");
        // fb2k's playlists; picking one makes it active
        auto pm = playlist_manager::get();
        HMENU playlists = playlists_menu(id_playlist_first, id_playlist_last);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(playlists), L"Pl&aylists");
        if (!middle_only) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        const bool shortcuts = standard_config_objects::query_show_keyboard_shortcuts_in_menus();
        std::vector<mainmenu_manager::ptr> managers;
        for (size_t i = 0; i < std::size(roots) && !middle_only; ++i) {
            auto mgr = mainmenu_manager::get();
            mgr->instantiate(*roots[i].first);
            HMENU sub = CreatePopupMenu();
            mgr->generate_menu_win32(sub, UINT((i + 2) * stride), stride - 1, shortcuts ? mainmenu_manager::flag_show_shortcuts : 0);
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), roots[i].second);
            managers.push_back(std::move(mgr));
        }
        if (!middle_only) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, id_exit, L"E&xit");
        }
        const UINT cmd = track_menu(menu, pt, exclude, keep_from.get() ? keep_from.get() : from);
        DestroyMenu(menu);
        if (cmd >= id_skin_first && cmd <= id_skin_last && cmd - id_skin_first < skins.size()) {
            const std::wstring path = skins[cmd - id_skin_first].path;
            fb2k::inMainThread([path] { ui_host::select_skin(path); });
        } else if (cmd == id_open_folder) {
            skins_folder::open_in_explorer();
        } else if (cmd == id_autoscroll) {
            config::autoscroll = !config::autoscroll.get(); // shared with the classic skins
        } else if (cmd == id_reload) {
            in_main_thread([this] { load_skin(m_skin_path); });
        } else if (cmd >= id_view_first && cmd <= id_view_last && cmd - id_view_first < views.size()) {
            const GUID g = views[cmd - id_view_first].guid;
            if (views[cmd - id_view_first].playlist) in_main_thread([this, g] { toggle_view(g); });
            else in_main_thread([this, g] { toggle_element(g); });
        } else if (cmd == id_close) {
            // looked up again: the menu ran a message loop
            Container* c = m_engine ? m_engine->find_container(own_id) : nullptr;
            if (!c || own_main) return;
            c->hide();
            sync_toggle_buttons();
        } else if (cmd == id_exit) {
            standard_commands::main_exit();
        } else if (own && window_menu_command(keep_from, cmd, id_window_settings)) {
        } else if (cmd == id_lock_ui) {
            config::lock_ui = !config::lock_ui.get(); // shared with the classic skins
        } else if (cmd >= id_option_first && cmd <= id_option_last) {
            const int id = int(cmd - id_option_first);
            in_main_thread([id] { modern_ui::toggle_skin_option(id); });
        } else if (cmd >= id_theme_first && cmd <= id_theme_last && cmd - id_theme_first < themes.size()) {
            const std::wstring id = themes[cmd - id_theme_first];
            in_main_thread([id] { modern_ui::set_color_theme(id); });
        } else if (cmd == id_toggle_eq) {
            toggle_container("eq");
        } else if (cmd == id_toggle_pl) {
            toggle_container("pl");
        } else if (cmd >= id_window_first && cmd <= id_window_last && cmd - id_window_first < windows.size()) {
            if (Container* c = m_engine ? m_engine->find_container(windows[cmd - id_window_first]) : nullptr) {
                if (c->visible) c->hide();
                else c->show();
                sync_toggle_buttons();
            }
        } else if (cmd >= id_playlist_first && cmd <= id_playlist_last) {
            const size_t i = cmd - id_playlist_first;
            if (i < pm->get_playlist_count()) pm->set_active_playlist(i);
        } else if (cmd >= 2 * stride) {
            const size_t idx = cmd / stride - 2;
            if (idx < managers.size()) managers[idx]->execute_command(cmd - UINT((idx + 2) * stride));
        }
    }

    // --- window procedures -----------------------------------------------------------------------

    // --- playlist button bar ------------------------------------------------------------------------

    static HFONT bar_font() {
        static HFONT f = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                     CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Tahoma");
        return f;
    }

    // The font Wasabi's text buttons (ButtonWnd) size themselves with: FontInfo's default face at
    // DEFAULT_BUTTON_TEXT_SIZE. (Their labels are drawn in our Tahoma.)
    static void wasabi_button_style(Text& t) {
        t.font = "Arial";
        t.font_size = 14;
    }

    // The bar sits in the skin's status bar (LayoutStatus), as Winamp's command buttons do.
    static bool bar_in_status(HWND wnd) {
        auto [w, e] = embedded_of(wnd);
        GuiObject* st = e ? e->status.get() : nullptr;
        return st && st->alive() && st->is_visible() && g_ui && g_ui->m_engine;
    }

    // Winamp's small text buttons: Add Rem Sel Misc packed at the bottom left, List at the bottom right,
    // each as wide as its label. In a skin's status bar, as Wasabi's StatusBar lays them out (ButtBar):
    // packed from its edges with no gap, its full height, each ButtonWnd::getWidth wide
    // (width of "j<label>j" * 11/10, at least 8).
    static int status_button_width(Engine& eng, int k) {
        static const wchar_t* const names[5] = {L"Add", L"Rem", L"Sel", L"Misc", L"List"};
        Text st(&eng, cls::Text, nullptr);
        wasabi_button_style(st);
        return std::max(eng.measure_text(std::wstring(L"j") + names[k] + L"j", st) * 11 / 10, 8);
    }

    static RECT bar_button(HWND wnd, HDC dc, int i) {
        static const wchar_t* const names[5] = {L"Add", L"Rem", L"Sel", L"Misc", L"List"};
        RECT c;
        GetClientRect(wnd, &c);
        if (bar_in_status(wnd)) {
            Engine& eng = *g_ui->m_engine;
            auto width = [&](int k) { return status_button_width(eng, k); };
            if (i < 4) {
                int x = 0;
                for (int k = 0; k < i; ++k) x += width(k);
                return RECT{x, 0, x + width(i), c.bottom};
            }
            return RECT{c.right - width(4), 0, c.right, c.bottom};
        }
        HGDIOBJ old = SelectObject(dc, bar_font());
        auto width = [&](int k) {
            SIZE sz{};
            GetTextExtentPoint32W(dc, names[k], int(wcslen(names[k])), &sz);
            return int(sz.cx) + 6;
        };
        // 14 px tall, at the bottom of the strip
        const int bottom = c.bottom - (c.bottom > 15 ? 1 : 0), top = std::max(0, bottom - 14);
        RECT r;
        if (i < 4) {
            int x = 2;
            for (int k = 0; k < i; ++k) x += width(k) + 1;
            r = RECT{x, top, x + width(i), bottom};
        } else {
            r = RECT{c.right - 2 - width(4), top, c.right - 2, bottom};
        }
        SelectObject(dc, old);
        return r;
    }

    static const wchar_t* bar_label(int i) {
        static const wchar_t* const names[5] = {L"Add", L"Rem", L"Sel", L"Misc", L"List"};
        return names[i];
    }

    // One of our drawn colors through the active color theme's group (premultiplied, opaque).
    static uint32_t themed(uint8_t r, uint8_t g, uint8_t b, const char* group) {
        COLORREF c = RGB(r, g, b);
        if (g_ui && g_ui->m_engine) c = g_ui->m_engine->skin().filter_color(c, group);
        return premul(255, GetRValue(c), GetGValue(c), GetBValue(c));
    }

    static void paint_bar(HWND wnd) {
        PAINTSTRUCT ps;
        HDC wdc = BeginPaint(wnd, &ps);
        RECT c;
        GetClientRect(wnd, &c);
        const int cw = c.right, ch = c.bottom;
        // Double-buffered strip.
        HDC dc = CreateCompatibleDC(wdc);
        HBITMAP bmp = CreateCompatibleBitmap(wdc, std::max(cw, 1), ch);
        HGDIOBJ old_bmp = SelectObject(dc, bmp);
        // Background: the skin as rendered underneath the strip.
        Surface bg;
        auto [w, e] = embedded_of(wnd);
        copy_layout(w, e ? e->bar_layout : RECT{}, cw, ch, bg, true);
        // The skin's button art (Winamp's Wasabi buttons), or our own without it, over the background.
        const SkinData* skin = g_ui && g_ui->m_engine ? &g_ui->m_engine->skin() : nullptr;
        for (int i = 0; i < 5; ++i) {
            const RECT r = bar_button(wnd, dc, i);
            const bool down = e && e->bar_pressed == i;
            if (skin) draw_button_art(*skin, bg, r, down, 255);
            else default_button_art(nullptr, bg, r, down, 255);
        }
        blit(dc, bg);
        HGDIOBJ old_font = SelectObject(dc, bar_font());
        SetBkMode(dc, TRANSPARENT);
        // Labels: the skin's button text color (through the theme), one pixel down-right when pressed.
        for (int i = 0; i < 5; ++i) {
            RECT r = bar_button(wnd, dc, i);
            if (e && e->bar_pressed == i) OffsetRect(&r, 1, 1);
            SetTextColor(dc, skin ? skin->button_text() : RGB(0, 0, 0));
            DrawTextW(dc, bar_label(i), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(dc, old_font);
        BitBlt(wdc, 0, 0, cw, ch, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old_bmp);
        DeleteObject(bmp);
        DeleteDC(dc);
        EndPaint(wnd, &ps);
    }

    // The layout window and playlist embedding a bar or scrollbar popup belongs to.
    static std::pair<LayoutWindow*, LayoutWindow::Embedded*> embedded_of(HWND wnd) {
        auto* w = reinterpret_cast<LayoutWindow*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (w)
            for (auto& e : w->embedded)
                if (e.bar == wnd || e.sb == wnd) return {w, &e};
        return {w, nullptr};
    }

    // The skin as rendered under a popup (layout coordinates `r`), or the button face colour.
    // window_pixels: from the window as shown (scaled), r still in layout coordinates.
    static void copy_layout(const LayoutWindow* w, const RECT& r, int cw, int ch, Surface& out, bool window_pixels = false) {
        out.resize(cw, ch);
        const bool scaled = window_pixels && w && g_ui;
        const Surface* src = w ? (scaled ? &w->shown() : &w->surface) : nullptr;
        const int sx = scaled ? g_ui->px(w->layout, r.left) : r.left, sy = scaled ? g_ui->px(w->layout, r.top) : r.top;
        if (!src || sx < 0 || sy < 0 || sx + cw > src->width() || sy + ch > src->height()) {
            const COLORREF c = GetSysColor(COLOR_BTNFACE);
            out.clear(premul(255, GetRValue(c), GetGValue(c), GetBValue(c)));
            return;
        }
        const Surface& sf = *src;
        for (int y = 0; y < ch; ++y)
            memcpy(out.data() + size_t(y) * cw, sf.data() + size_t(sy + y) * sf.width() + sx, size_t(cw) * 4);
    }

    static void blit(HDC dc, const Surface& sf) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = sf.width();
        bi.bmiHeader.biHeight = -sf.height();
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        SetDIBitsToDevice(dc, 0, 0, sf.width(), sf.height(), 0, 0, 0, sf.height(), sf.data(), &bi, DIB_RGB_COLORS);
    }

    static void bar_click(HWND wnd, POINT p) {
        HDC dc = GetDC(wnd);
        int hit = -1;
        RECT hit_rect{};
        for (int i = 0; i < 5 && hit < 0; ++i) {
            const RECT r = bar_button(wnd, dc, i);
            if (PtInRect(&r, p)) {
                hit = i;
                hit_rect = r;
            }
        }
        ReleaseDC(wnd, dc);
        if (hit < 0) return;
        // Drawn down while its menu is open.
        auto [lw, emb] = embedded_of(wnd);
        if (emb) {
            emb->bar_pressed = hit;
            RedrawWindow(wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        }
        struct Release {
            HWND wnd;
            ~Release() {
                if (auto [lw2, e2] = embedded_of(wnd); e2) e2->bar_pressed = -1;
                InvalidateRect(wnd, nullptr, FALSE);
            }
        } release{wnd};
        POINT at{hit_rect.left, hit_rect.top};
        ClientToScreen(wnd, &at);
        track_playlist_menu(static_cast<playlist_actions::Menu>(hit), wnd, at, false);
    }

    // A playlist editor button menu with its bottom at `at` (its left there, or its right when `right`).
    static void track_playlist_menu(playlist_actions::Menu menu, HWND wnd, POINT at, bool right) {
        const UINT align = TPM_BOTTOMALIGN | (right ? TPM_RIGHTALIGN : TPM_LEFTALIGN);
        if (menu == playlist_actions::Menu::rem) {
            // Winamp's Rem menu in modern skins: Remove misc as a submenu
            enum : UINT { id_misc = 0x10, id_all = 1, id_crop, id_selected };
            HMENU m = CreatePopupMenu(), misc = CreatePopupMenu();
            playlist_actions::append_remove_misc_items(misc, id_misc);
            AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(misc), playlist_actions::item_label(menu, 0));
            for (int k = 1; k < 4; ++k) AppendMenuW(m, MF_STRING, UINT(k), playlist_actions::item_label(menu, k));
            const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | align, at.x, at.y, 0, wnd, nullptr);
            DestroyMenu(m);
            if (cmd >= id_misc) playlist_actions::run_remove_misc(cmd - id_misc);
            else if (cmd) playlist_actions::run(menu, int(cmd), wnd, {});
            return;
        }
        if (menu == playlist_actions::Menu::misc) {
            // Winamp's Misc menu in modern skins: Sort list and Misc options as submenus (the latter foobar2000's
            // context menu of the selection), File info an item
            enum : UINT { id_info = 1, id_sort = 0x10, id_context = 0x100, id_context_last = 0x7FFF };
            HMENU m = CreatePopupMenu(), sort = CreatePopupMenu(), context = CreatePopupMenu();
            playlist_actions::append_sort_items(sort, id_sort);
            contextmenu_manager::ptr cm;
            contextmenu_manager::g_create(cm);
            cm->init_context_playlist(0);
            cm->win32_build_menu(context, id_context, id_context_last - id_context);
            if (!GetMenuItemCount(context)) AppendMenuW(context, MF_STRING | MF_GRAYED, 0, L"(nothing selected)");
            AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(sort), playlist_actions::item_label(menu, 0));
            AppendMenuW(m, MF_STRING, id_info, playlist_actions::item_label(menu, 1));
            AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(context), playlist_actions::item_label(menu, 2));
            const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | align, at.x, at.y, 0, wnd, nullptr);
            DestroyMenu(m);
            if (cmd == id_info) playlist_actions::run(menu, 1, wnd, {});
            else if (cmd >= id_sort && cmd < id_context) playlist_actions::run_sort(cmd - id_sort);
            else if (cmd >= id_context) cm->execute_by_id(cmd - id_context);
            return;
        }
        HMENU m = CreatePopupMenu();
        for (int k = 0; k < playlist_actions::item_count(menu); ++k)
            AppendMenuW(m, MF_STRING, UINT(k + 1), playlist_actions::item_label(menu, k));
        const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | align, at.x, at.y, 0, wnd, nullptr);
        DestroyMenu(m);
        if (cmd)
            playlist_actions::run(menu, int(cmd - 1), wnd, [wnd](HMENU h, POINT pt) {
                return UINT(TrackPopupMenu(h, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, wnd, nullptr));
            });
    }

    // gen_ff's PE_* button actions: as the playlist editor's buttons, at the skin's button (PE_List right aligned).
    void playlist_menu(int menu, Layout* from, const RECT& r) override {
        const auto it = m_windows.find(from);
        if (it == m_windows.end() || menu < 0 || menu > 4) return;
        const RECT s = to_screen(*from, r);
        const bool right = menu == 4;
        track_playlist_menu(static_cast<playlist_actions::Menu>(menu), it->second->wnd, POINT{right ? s.right : s.left, s.top}, right);
    }

    // --- playlist scrollbar -------------------------------------------------------------------------
    // The skin's wasabi.scrollbar.vertical.* bitmaps (Wasabi's list scrollbar: arrows, fixed-size thumb,
    // three-part background): the skin's, else the system skin's (ours). Without either nothing is drawn.

    static constexpr UINT_PTR sb_poll_timer = 1, sb_repeat_timer = 2;
    enum SbPart { sb_none, sb_up, sb_down, sb_thumb, sb_page_up, sb_page_down };

    struct SbArt {
        bool skinned = false;
        int width = 8, gap = 0, margin = 1; // gap: between list and bar (none: the list reaches the bar); margin: right of the bar
        BitmapRef up[3], down[3], thumb[3]; // normal, hover, pressed
        BitmapRef thumb_top[3], thumb_bot[3]; // a three-part thumb (button.top/middle/bottom): thumb is the middle
        BitmapRef bg_top, bg_mid, bg_bot;
    };

    // The skin's art (with the system skin's for what it lacks), else, when that can't make a scrollbar, the system
    // skin's alone (ours).
    static SbArt sb_art() {
        if (!g_ui || !g_ui->m_engine) return {};
        SbArt a = sb_art_from(g_ui->m_engine->skin());
        if (!a.skinned)
            if (const SkinData* sys = SkinData::system()) a = sb_art_from(*sys);
        return a;
    }

    // The skin's old studio.scrollbar.vertical.* set, when it defines it itself (not through the wasabi.* ids it
    // aliases), complete and all one width: whole art where the newer wasabi.* ids may be crops of it (15_June,
    // Echo: 9x11 cuts of 13 px arrows, the thumb then only the studio one, squeezed). Ours, not Winamp's: its
    // playlist uses neither (gen_ff's generated pledit.bmp).
    static SbArt sb_art_studio(const SkinData& skin) {
        SbArt a;
        auto own = [&](const std::string& part) -> BitmapRef {
            const BitmapDef* d = skin.bitmap_def("studio.scrollbar.vertical." + part);
            if (!d || d == skin.bitmap_def(std::string("wasabi.scrollbar.vertical.") + system_alias_target(part))) return {};
            return skin.bitmap("studio.scrollbar.vertical." + part);
        };
        const BitmapRef up = own("left"), down = own("right"), thumb = own("button");
        if (!up || !down || !thumb) return a;
        // Only where the newer parts are crops of the same cells (same file and origin); other art is the skin's own
        // design (Space_Invaders: invaders and a barrier over template leftovers)
        for (const char* part : {"left", "right", "button"}) {
            const BitmapDef* s = skin.bitmap_def(std::string("studio.scrollbar.vertical.") + part);
            const BitmapDef* w = skin.bitmap_def(std::string("wasabi.scrollbar.vertical.") + part);
            if (w && (w->file != s->file || w->x != s->x || w->y != s->y)) return a;
        }
        if (thumb.width() < 6 || up.width() != thumb.width() || down.width() != thumb.width()) return a;
        a.gap = a.margin = 0;
        a.up[0] = up;
        a.down[0] = down;
        a.thumb[0] = thumb;
        for (int i = 1; i < 3; ++i) {
            const std::string st = i == 1 ? ".hilite" : ".pressed";
            a.up[i] = own("left" + st);
            a.down[i] = own("right" + st);
            a.thumb[i] = own("button" + st);
            if (!a.up[i]) a.up[i] = up;
            if (!a.down[i]) a.down[i] = down;
            if (!a.thumb[i]) a.thumb[i] = thumb;
        }
        // Cells with transparent padding around the art (David_Beckham: 9x11 arrows in 13x17 cells) trimmed to it, so
        // the parts are as large as they look and click: each part's rows, and the columns all of them use
        auto opaque = [](const BitmapRef& b, bool rows, int& lo, int& hi) {
            lo = INT_MAX;
            hi = -1;
            for (int y = 0; y < b.height(); ++y)
                for (int x = 0; x < b.width(); ++x)
                    if (b.pixel(x, y) >> 24) {
                        const int v = rows ? y : x;
                        lo = std::min(lo, v);
                        hi = std::max(hi, v);
                    }
        };
        int x0 = INT_MAX, x1 = -1;
        for (const BitmapRef* b : {&up, &down, &thumb}) {
            int lo, hi;
            opaque(*b, false, lo, hi);
            x0 = std::min(x0, lo);
            x1 = std::max(x1, hi);
        }
        if (x1 - x0 + 1 < 6) return SbArt{};
        for (BitmapRef* set : {a.up, a.down, a.thumb}) {
            int y0, y1;
            opaque(set[0], true, y0, y1);
            if (y1 < y0) return SbArt{};
            for (int i = 0; i < 3; ++i) {
                RECT& r = set[i].src;
                const LONG l = r.left, t = r.top;
                r = RECT{l + x0, t + y0, std::min(r.right, LONG(l + x1 + 1)), std::min(r.bottom, LONG(t + y1 + 1))};
            }
        }
        a.skinned = true;
        a.width = x1 - x0 + 1;
        a.bg_mid = own("background");
        if (!a.bg_mid) a.bg_mid = skin.bitmap("wasabi.scrollbar.vertical.background");
        if (a.bg_mid && a.bg_mid.width() > x0) { // the track's same columns
            RECT& r = a.bg_mid.src;
            r.left += x0;
            r.right = std::min(r.right, LONG(r.left + a.width));
        }
        return a;
    }

    // studio part -> the wasabi.scrollbar.vertical part it aliases (system-element-aliases.xml: .hilite -> .hover)
    static std::string system_alias_target(const std::string& part) {
        const size_t p = part.find(".hilite");
        return p == std::string::npos ? part : part.substr(0, p) + ".hover";
    }

    static SbArt sb_art_from(const SkinData& skin) {
        if (SbArt s = sb_art_studio(skin); s.skinned) return s;
        SbArt a;
        auto get = [&](const std::string& id) { return skin.bitmap("wasabi.scrollbar.vertical." + id); };
        a.thumb[0] = get("button");
        if (!a.thumb[0]) {
            a.thumb[0] = get("button.middle");
            a.thumb_top[0] = get("button.top");
            a.thumb_bot[0] = get("button.bottom");
        }
        if (!a.thumb[0]) return a;
        // Art that can't make a scrollbar (a thumb a few pixels wide, arrows wider than it: IPHONE_THEME's 3x3
        // thumb and 49 px arrows) counts as none.
        const BitmapRef up = get("left"), down = get("right");
        const int tw = a.thumb[0].width();
        if (tw < 6 || (up && up.width() > tw) || (down && down.width() > tw)) return SbArt{};
        a.skinned = true;
        a.width = tw;
        a.gap = a.margin = 0;
        a.up[0] = up;
        a.down[0] = down;
        static const char* const states[3] = {"", ".hover", ".pressed"};
        for (int i = 1; i < 3; ++i) {
            a.up[i] = get(std::string("left") + states[i]);
            a.down[i] = get(std::string("right") + states[i]);
            a.thumb[i] = get(std::string(a.thumb_top[0] ? "button.middle" : "button") + states[i]);
            a.thumb_top[i] = get(std::string("button.top") + states[i]);
            a.thumb_bot[i] = get(std::string("button.bottom") + states[i]);
            if (!a.up[i]) a.up[i] = a.up[0];
            if (!a.down[i]) a.down[i] = a.down[0];
            if (!a.thumb[i]) a.thumb[i] = a.thumb[0];
            if (!a.thumb_top[i]) a.thumb_top[i] = a.thumb_top[0];
            if (!a.thumb_bot[i]) a.thumb_bot[i] = a.thumb_bot[0];
        }
        a.bg_top = get("background.top");
        a.bg_mid = get("background.middle");
        a.bg_bot = get("background.bottom");
        if (!a.bg_mid) a.bg_mid = get("background");
        return a;
    }

    struct SbGeo {
        int up_h = 0, down_h = 0, thumb_y = 0, thumb_h = 0, travel = 0, range = 0;
        SCROLLINFO si{};
    };

    static SbGeo sb_geo(const SbArt& a, HWND list, int ch) {
        SbGeo g;
        g.up_h = a.up[0] ? a.up[0].height() : 0;
        g.down_h = a.down[0] ? a.down[0].height() : 0;
        if (g.up_h + g.down_h > ch) g.up_h = g.down_h = ch / 2;
        const int th = a.skinned ? a.thumb[0].height() + (a.thumb_top[0] ? a.thumb_top[0].height() : 0) + (a.thumb_bot[0] ? a.thumb_bot[0].height() : 0) : 18;
        g.thumb_h = std::clamp(th, 0, ch - g.up_h - g.down_h);
        g.travel = ch - g.up_h - g.down_h - g.thumb_h;
        if (get_vscroll(list, g.si)) g.range = std::max(0, g.si.nMax + 1 - g.si.nMin - int(g.si.nPage));
        g.thumb_y = g.up_h + (g.range > 0 && g.travel > 0 ? int(std::lround(g.travel * double(g.si.nPos - g.si.nMin) / g.range)) : 0);
        return g;
    }

    static int sb_hit(const SbGeo& g, int ch, int y) {
        if (y < g.up_h) return sb_up;
        if (y >= ch - g.down_h) return sb_down;
        if (y < g.thumb_y) return sb_page_up;
        if (y >= g.thumb_y + g.thumb_h) return sb_page_down;
        return sb_thumb;
    }

    static HWND sb_list(const LayoutWindow::Embedded& e) { return find_vscroll_window(e.wnd); }

    static void paint_sb(HWND wnd) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(wnd, &ps);
        RECT c;
        GetClientRect(wnd, &c);
        // Drawn in layout pixels (the skin's art), then scaled to the window's.
        const int pw = std::max<int>(c.right, 1), ph = std::max<int>(c.bottom, 1);
        auto [w, e] = embedded_of(wnd);
        const double f = g_ui ? g_ui->factor(w ? w->layout : nullptr) : 1.0;
        const int cw = std::max(1, int(std::lround(pw / f))), ch = std::max(1, int(std::lround(ph / f)));
        Surface sf;
        copy_layout(w, e ? e->sb_layout : RECT{}, cw, ch, sf);
        if (e) {
            const SbArt a = sb_art();
            const SbGeo g = sb_geo(a, sb_list(*e), ch);
            auto state = [&](int part) { return e->sb_pressed == part ? 2 : e->sb_hover == part && !e->sb_pressed ? 1 : 0; };
            const RECT thumb{0, g.thumb_y, cw, g.thumb_y + g.thumb_h};
            if (a.skinned) {
                const int top_h = a.bg_top ? std::min(a.bg_top.height(), ch / 2) : 0;
                const int bot_h = a.bg_bot ? std::min(a.bg_bot.height(), ch / 2) : 0;
                if (top_h) sf.draw(a.bg_top, RECT{0, 0, cw, top_h});
                if (bot_h) sf.draw(a.bg_bot, RECT{0, ch - bot_h, cw, ch});
                if (a.bg_mid) sf.draw(a.bg_mid, RECT{0, top_h, cw, ch - bot_h});
                // As Wasabi's ScrollBar::onPaint: the buttons at their own width against the right edge, the thumb
                // squeezed to the up button's width there (Echo: a 13 px thumb, 9 px buttons)
                auto x0 = [&](const BitmapRef& bm) { return bm ? std::max(0, cw - bm.width()) : 0; };
                const BitmapRef& up = a.up[state(sb_up)];
                if (g.up_h) sf.draw(up, RECT{x0(up), 0, cw, g.up_h});
                if (g.down_h) sf.draw(a.down[state(sb_down)], RECT{x0(a.down[state(sb_down)]), ch - g.down_h, cw, ch});
                if (g.thumb_h) {
                    const int k = state(sb_thumb), tx = x0(up);
                    const int tt = a.thumb_top[k] ? std::min(a.thumb_top[k].height(), g.thumb_h / 2) : 0;
                    const int tb = a.thumb_bot[k] ? std::min(a.thumb_bot[k].height(), g.thumb_h / 2) : 0;
                    if (tt) sf.draw(a.thumb_top[k], RECT{tx, thumb.top, cw, thumb.top + tt});
                    sf.draw(a.thumb[k], RECT{tx, thumb.top + tt, cw, thumb.bottom - tb});
                    if (tb) sf.draw(a.thumb_bot[k], RECT{tx, thumb.bottom - tb, cw, thumb.bottom});
                }
            }
        }
        if (cw != pw || ch != ph) {
            Surface big;
            big.scaled_from(sf, pw, ph);
            blit(dc, big);
        } else {
            blit(dc, sf);
        }
        EndPaint(wnd, &ps);
    }

    // Line/page step for a pressed arrow or track part; false when the thumb has reached the cursor.
    static bool sb_step(HWND wnd, LayoutWindow::Embedded& e) {
        HWND list = sb_list(e);
        if (!list) return false;
        const RECT c = sb_client(wnd);
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(wnd, &p);
        p = sb_point(wnd, p);
        const SbGeo g = sb_geo(sb_art(), list, c.bottom);
        if (sb_hit(g, c.bottom, p.y) != e.sb_pressed || !PtInRect(&c, p)) return false;
        static const WORD codes[] = {0, SB_LINEUP, SB_LINEDOWN, 0, SB_PAGEUP, SB_PAGEDOWN};
        SendMessageW(list, WM_VSCROLL, MAKEWPARAM(codes[e.sb_pressed], 0), 0);
        SendMessageW(list, WM_VSCROLL, MAKEWPARAM(SB_ENDSCROLL, 0), 0);
        InvalidateRect(wnd, nullptr, FALSE);
        return true;
    }

    // A scrollbar's client rect and a point in it, in layout pixels (paint_sb draws it scaled).
    static RECT sb_client(HWND wnd) {
        RECT c;
        GetClientRect(wnd, &c);
        const LayoutWindow* w = embedded_of(wnd).first;
        const double f = g_ui ? g_ui->factor(w ? w->layout : nullptr) : 1.0;
        return {0, 0, LONG(std::lround(c.right / f)), LONG(std::lround(c.bottom / f))};
    }
    static POINT sb_point(HWND wnd, POINT p) {
        const LayoutWindow* w = embedded_of(wnd).first;
        return g_ui ? g_ui->to_layout(p, w ? w->layout : nullptr) : p;
    }

    static LRESULT sb_proc(HWND wnd, LayoutWindow::Embedded& e, UINT msg, WPARAM wp, LPARAM lp) {
        const RECT c = sb_client(wnd);
        const POINT p = sb_point(wnd, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        switch (msg) {
        case WM_PAINT: paint_sb(wnd); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_TIMER:
            if (wp == sb_poll_timer) {
                SCROLLINFO si;
                const bool ok = get_vscroll(sb_list(e), si);
                const int pos = ok ? si.nPos : -1, range = ok ? si.nMax + 1 - si.nMin - int(si.nPage) : -1;
                if (pos != e.sb_last_pos || range != e.sb_last_range) {
                    e.sb_last_pos = pos;
                    e.sb_last_range = range;
                    InvalidateRect(wnd, nullptr, FALSE);
                }
            } else if (wp == sb_repeat_timer) {
                SetTimer(wnd, sb_repeat_timer, 75, nullptr);
                sb_step(wnd, e);
            }
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            const SbGeo g = sb_geo(sb_art(), sb_list(e), c.bottom);
            e.sb_pressed = sb_hit(g, c.bottom, p.y);
            SetCapture(wnd);
            if (e.sb_pressed == sb_thumb) {
                e.sb_grab = p.y - g.thumb_y;
            } else {
                sb_step(wnd, e);
                SetTimer(wnd, sb_repeat_timer, 350, nullptr);
            }
            InvalidateRect(wnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            HWND list = sb_list(e);
            const SbGeo g = sb_geo(sb_art(), list, c.bottom);
            if (e.sb_pressed == sb_thumb) {
                if (g.range > 0 && g.travel > 0) {
                    const double t = std::clamp((p.y - e.sb_grab - g.up_h) / double(g.travel), 0.0, 1.0);
                    set_vscroll_pos(list, g.si.nMin + int(std::lround(t * g.range)));
                    InvalidateRect(wnd, nullptr, FALSE);
                }
                return 0;
            }
            const int hover = PtInRect(&c, p) ? sb_hit(g, c.bottom, p.y) : sb_none;
            if (hover != e.sb_hover) {
                e.sb_hover = hover;
                InvalidateRect(wnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, wnd, 0};
            TrackMouseEvent(&t);
            return 0;
        }
        case WM_MOUSELEAVE:
            e.sb_hover = sb_none;
            InvalidateRect(wnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONUP:
            if (GetCapture() == wnd) ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            KillTimer(wnd, sb_repeat_timer);
            e.sb_pressed = sb_none;
            InvalidateRect(wnd, nullptr, FALSE);
            return 0;
        case WM_MOUSEWHEEL:
            if (HWND list = sb_list(e)) return SendMessageW(list, msg, wp, lp);
            return 0;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    static LRESULT CALLBACK s_host_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_ACTIVATE) // the layout counts as active while its popup is (layout_active)
            if (HWND owner = GetWindow(wnd, GW_OWNER)) PostMessageW(owner, active_changed_msg, 0, 0);
        // Only bar and scrollbar windows carry user data; the list's host window is covered by the element.
        if (!GetWindowLongPtrW(wnd, GWLP_USERDATA)) return DefWindowProcW(wnd, msg, wp, lp);
        if (auto [w, e] = embedded_of(wnd); e && e->sb == wnd) return sb_proc(wnd, *e, msg, wp, lp);
        // For the skin tests (fb2k_capture): button wp's rect in the bar, lp 0: left, top; else right, bottom; each
        // plus 1 in a 16-bit half (0: not a bar).
        static const UINT bar_button_msg = RegisterWindowMessageW(L"foo_winamp_skins.bar_button");
        if (msg == bar_button_msg) {
            if (wp >= 5) return 0;
            HDC dc = GetDC(wnd);
            const RECT r = bar_button(wnd, dc, int(wp));
            ReleaseDC(wnd, dc);
            const LONG x = lp ? r.right : r.left, y = lp ? r.bottom : r.top;
            return LRESULT(uint16_t(x + 1)) | (LRESULT(uint16_t(y + 1)) << 16);
        }
        switch (msg) {
        case WM_PAINT: paint_bar(wnd); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: bar_click(wnd, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}); return 0;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    void register_classes() {
        static bool done = false;
        if (done) return;
        done = true;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = s_app_proc;
        wc.hInstance = core_api::get_my_instance();
        wc.lpszClassName = app_class;
        wc.hIcon = ui_control::get()->get_main_icon(); // as the classic skins' main window
        RegisterClassExW(&wc);
        WNDCLASSEXW lc{};
        lc.cbSize = sizeof(lc);
        lc.style = CS_DBLCLKS;
        lc.lpfnWndProc = s_layout_proc;
        lc.hInstance = core_api::get_my_instance();
        lc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        lc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        lc.hIcon = ui_control::get()->get_main_icon();
        lc.lpszClassName = layout_class;
        RegisterClassExW(&lc);
        WNDCLASSEXW hc{};
        hc.cbSize = sizeof(hc);
        hc.style = CS_DBLCLKS;
        hc.lpfnWndProc = s_host_proc;
        hc.hInstance = core_api::get_my_instance();
        hc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        hc.lpszClassName = host_class;
        RegisterClassExW(&hc);
        WNDCLASSEXW ec{};
        ec.cbSize = sizeof(ec);
        ec.lpfnWndProc = s_edit_host_proc;
        ec.hInstance = core_api::get_my_instance();
        ec.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
        ec.lpszClassName = edit_host_class;
        RegisterClassExW(&ec);
    }

    static LRESULT CALLBACK s_app_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) SetWindowLongPtrW(wnd, GWLP_USERDATA, LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self = reinterpret_cast<ModernUI*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (self) {
            LRESULT r = 0;
            if (self->m_hook && self->m_hook(wnd, msg, wp, lp, &r)) return r;
            if (msg == WM_TIMER && wp == tick_timer) {
                self->tick();
                return 0;
            }
            if (LRESULT r2 = 0; self->app_window_proc(wnd, msg, wp, lp, r2)) return r2;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    // The app window as the skin windows' owner with the taskbar button (update_owners).
    bool app_window_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT& r) {
        if (m_thumb_buttons.on_message(msg)) { // TaskbarButtonCreated: its buttons added
            r = 0;
            return true;
        }
        switch (msg) {
        case WM_COMMAND:
            switch (m_thumb_buttons.on_command(wp)) {
            case Control::prev: player::prev_button(); break;
            case Control::play: player::play(); break;
            case Control::pause: player::pause(); break;
            case Control::stop: player::stop_button(); break;
            case Control::next: player::next_button(); break;
            default: return false;
            }
            r = 0;
            return true;
        case WM_SETTINGCHANGE: // the taskbar's light or dark theme: the glyphs' colour
            if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) m_thumb_buttons.theme_changed();
            if (wp == SPI_SETWORKAREA) { // as gen_ff: the work area changed (the taskbar moved or resized), -1 x -1
                m_viewport = {-1, -1};
                SetTimer(wnd, viewport_timer, 100, nullptr);
            }
            return false;
        case WM_DISPLAYCHANGE: // as gen_ff: the screen's new resolution (none given: not reported)
            if (wp && lp) {
                m_viewport = {LOWORD(lp), HIWORD(lp)};
                SetTimer(wnd, viewport_timer, 100, nullptr);
            }
            return false;
        case WM_TIMER:
            if (wp != viewport_timer) return false;
            KillTimer(wnd, viewport_timer);
            if (m_engine && !m_unloading && m_viewport.x && m_viewport.y)
                m_engine->fire_system("onviewportchanged", {Value::of_int(m_viewport.x), Value::of_int(m_viewport.y)});
            r = 0;
            return true;
        case WM_ACTIVATE: // from the taskbar or Alt+Tab: on to the skin window last active (it has no size)
            if (LOWORD(wp) != WA_INACTIVE && !m_unloading) PostMessageW(wnd, app_activate_msg, 0, 0);
            return false;
        case app_activate_msg: {
            HWND to = m_last_active && IsWindow(m_last_active) && IsWindowVisible(m_last_active) ? m_last_active : main_window();
            if (to && GetForegroundWindow() == wnd) SetForegroundWindow(to);
            r = 0;
            return true;
        }
        case WM_SIZE:
            if (wp == SIZE_MINIMIZED) { // Windows hides the owned windows; their popups placed again on restore
                // (a noparent= layout isn't owned and stays: Ebonite's notifier keeps its album art)
                for (auto& [l, w] : m_windows)
                    if (!l->no_parent) hide_popups(*w);
            } else if (wp == SIZE_RESTORED) {
                for (auto& [l, w] : m_windows) w->dirty = true;
                m_sync_pending = true;
            }
            return false;
        case WM_CLOSE: // the taskbar button's Close
            standard_commands::main_exit();
            r = 0;
            return true;
        case WM_DWMSENDICONICTHUMBNAIL: { // the taskbar thumbnail, Alt+Tab: the main window fitted in the size asked
            Surface img;
            POINT at{};
            if (main_image(img, at) && img.width() > 0 && img.height() > 0) {
                // fitted in the size asked, its own shape (no margins: Alt+Tab stretches the bitmap to the window's
                // shape, which is the main window's: fit_app_window)
                const int bw = std::max(1, int(HIWORD(lp))), bh = std::max(1, int(LOWORD(lp)));
                const double k = std::min(1.0, std::min(double(bw) / img.width(), double(bh) / img.height()));
                Surface fit;
                fit.scaled_from(img, std::max(1, int(img.width() * k)), std::max(1, int(img.height() * k)));
                if (HBITMAP b = dib_of(fit)) {
                    DwmSetIconicThumbnail(wnd, b, 0);
                    DeleteObject(b);
                }
            }
            r = 0;
            return true;
        }
        case WM_DWMSENDICONICLIVEPREVIEWBITMAP: { // the taskbar's peek: the main window where it is
            Surface img;
            POINT at{};
            RECT ar{};
            GetWindowRect(wnd, &ar);
            if (main_image(img, at) && img.width() > 0 && img.height() > 0)
                if (HBITMAP b = dib_of(img)) {
                    POINT off{at.x - ar.left, at.y - ar.top};
                    DwmSetIconicLivePreviewBitmap(wnd, b, &off, 0);
                    DeleteObject(b);
                }
            r = 0;
            return true;
        }
        }
        (void)lp;
        return false;
    }

    // System.lockUI: BaseWnd::bufferizeLockedUIMsg holds the window's clicks and keys (not mouse moves or the
    // wheel) while the skin is locked; checkLockedUI sends them again, in order, once it's unlocked (tick)
    bool hold_locked_input(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (!m_engine || m_engine->ui_lock <= 0) return false;
        switch (msg) {
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_CONTEXTMENU:
        case WM_CHAR: case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
            m_locked_input.push_back({wnd, msg, wp, lp});
            return true;
        default:
            return false;
        }
    }

    void replay_locked_input() {
        // one at a time: a replayed click may lock again (the drawer's button), then the rest waits on
        while (!m_locked_input.empty() && m_engine && m_engine->ui_lock <= 0) {
            const LockedInput in = m_locked_input.front();
            m_locked_input.pop_front();
            if (IsWindow(in.wnd)) SendMessageW(in.wnd, in.msg, in.wp, in.lp);
        }
    }

    void tick() {
        if (!m_engine) return;
        replay_locked_input();
        if (!m_engine) return;
        m_vu.update();
        m_engine->tick();
        for (auto& [l, w] : m_windows)
            if ((w->dirty || w->area_dirty) && l->shown) present(*w, !w->dirty);
        if (std::exchange(m_sync_pending, false))
            for (auto& [l, w] : m_windows) sync_embedded(*w);
    }

    static LRESULT CALLBACK s_layout_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) SetWindowLongPtrW(wnd, GWLP_USERDATA, LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* w = reinterpret_cast<LayoutWindow*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (g_ui) {
            LRESULT r = 0;
            if (g_ui->m_hook && g_ui->m_hook(wnd, msg, wp, lp, &r)) return r;
            // The window's own cleanup, apart from layout_proc: that converts the mouse position for every message
            // first, through the layout, and while a skin unloads its layouts go before their windows
            if (w && msg == WM_DESTROY) {
                if (g_ui->m_tip_owner == wnd) g_ui->close_skin_tooltip();
                w->tip.destroy();
                docking::remove(wnd);
                w->wnd = nullptr;
                return 0;
            }
            // unloading: nothing else (destroying the active window activates another, whose layout may be gone)
            if (w && g_ui->m_unloading) return DefWindowProcW(wnd, msg, wp, lp);
            if (w && g_ui->hold_locked_input(wnd, msg, wp, lp)) return 0;
            if (w) return g_ui->layout_proc(wnd, *w, msg, wp, lp);
            if (wnd == g_ui->m_placeholder) return g_ui->placeholder_proc(wnd, msg, wp, lp);
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    LRESULT placeholder_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(wnd, &ps);
            RECT r;
            GetClientRect(wnd, &r);
            SetBkMode(dc, TRANSPARENT);
            DrawTextW(dc, L"No skin loaded.\nRight-click to choose one from the skins folder.", -1, &r,
                      DT_CENTER | DT_VCENTER | DT_WORDBREAK);
            EndPaint(wnd, &ps);
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(wnd, &p);
            show_menu(p, nullptr);
            return 0;
        }
        case WM_CLOSE: standard_commands::main_exit(); return 0;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    GuiObject* hit(LayoutWindow& w, POINT p) {
        GuiObject* o = w.layout->hit_child(p);
        return o == w.layout ? nullptr : o;
    }

    // Tooltips style Skin (config::modern_tooltip_style 0): when Windows' tooltip (its delays) would show, the skin's
    // wasabi.tooltip.group shows instead (Wasabi's GroupTips), Windows' kept off screen; skins without one keep Windows'.
    HWND m_tip_owner = nullptr; // the window whose tooltip the skin's shows
    bool show_skin_tooltip(LayoutWindow& w) {
        if (!m_engine || config::modern_tooltip_style.get() != 0 || w.tip.text().empty() || !m_engine->has_tooltip_group()) return false;
        POINT at{};
        GetCursorPos(&at);
        if (!m_engine->open_tooltip(w.tip.text(), at)) return false;
        m_tip_owner = w.wnd;
        return true;
    }
    void close_skin_tooltip() {
        m_tip_owner = nullptr;
        if (m_engine) m_engine->close_tooltip();
    }

    // The hovered object's own tooltip, if any (as Winamp).
    static void update_tooltip(LayoutWindow& w) {
        w.tip.set(w.hover && !w.hover->tooltip.empty() ? w.hover->tooltip.c_str() : nullptr);
    }

    // Forgets the window's mouse state (a modal menu ate its button-up and leave): nothing captured or hovered until
    // the mouse moves again
    void reset_mouse(LayoutWindow& w) {
        w.captured = nullptr;
        if (GetCapture() == w.wnd) ReleaseCapture();
        w.tracking = false;
        set_hover(w, nullptr);
        update_tooltip(w);
    }

    void set_hover(LayoutWindow& w, GuiObject* o) {
        if (w.hover == o) return;
        Ref<GuiObject> old(w.hover);
        w.hover = o;
        if (old) w.left = old;
        if (old && old->alive()) old->on_mouse_leave();
        if (o) o->on_mouse_enter();
    }

    LRESULT layout_proc(HWND wnd, LayoutWindow& w, UINT msg, WPARAM wp, LPARAM lp) {
        // Window pixels (raw) and the layout's (p): the window is drawn at factor(l) times its size.
        const POINT raw{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const POINT p = to_layout(raw, w.layout);
        Layout* l = w.layout;
        switch (msg) {
        case WM_MOUSEACTIVATE: return l->no_activation ? MA_NOACTIVATE : MA_ACTIVATE; // Wasabi's BaseWnd
        case WM_NOTIFY: {
            const auto* nm = reinterpret_cast<const NMHDR*>(lp);
            if (!nm || !w.tip.window() || nm->hwndFrom != w.tip.window()) break;
            if (nm->code == TTN_SHOW && show_skin_tooltip(w)) {
                SetWindowPos(nm->hwndFrom, nullptr, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return TRUE;
            }
            if (nm->code == TTN_POP && m_tip_owner == w.wnd) close_skin_tooltip();
            break;
        }
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN: {
            SetCapture(w.wnd);
            if (m_engine) w.menus_at_down = m_engine->script_menus;
            GuiObject* o = hit(w, p);
            // Wasabi's ClickWnd holds the mouse (beginCapture) from entering an object until a move finds it left: one
            // that hid itself on entering still gets the press (Stargate's DHD panel cover, over the mode crystals,
            // hides in onEnterArea: the click goes to it, not to the Green crystal now uncovered)
            if (w.hover && w.hover != o && w.hover->alive() && !w.hover->is_visible() && w.hover->layout() == l) o = w.hover;
            const MouseButton b = msg == WM_LBUTTONDOWN ? MouseButton::left : MouseButton::right;
            // A pressed slider entered first, if a move hasn't: in Winamp the press brings its window to the front
            // and enters the slider (a click posted where another window covers it: X-Theme's EQ sliders under the
            // Main Window show their hover overlay, Sliders.maki's onEnterArea); a button isn't entered
            if (o && w.hover != o && o->enters_on_press()) {
                w.hover_kept = false;
                set_hover(w, o);
                update_tooltip(w);
            }
            bool handled = false;
            if (o) {
                w.captured = o;
                handled = o->mouse_down(p, b);
            } else {
                l->mouse_down(p, b);
            }
            // As Wasabi: only a mover drags the window (the layout itself, a layer, a title; move="1" even from
            // objects that take clicks, e.g. an invisible titlebar button), and never a layout with move="0".
            const bool mover = o ? (o->move || (!handled && o->is_mover())) : !l->no_move;
            // Grips (Wasabi's Layer::onLeftButtonDown): resize=, or scale= (Alt+drag when the layer resizes too).
            const std::string grip_resize = o ? l->user_resize_mode(o->resize_mode) : std::string();
            const bool grip_scale = o && !o->scale_mode.empty() && l->scalable;
            const bool alt = GetKeyState(VK_MENU) < 0;
            const bool grip = b == MouseButton::left && w.captured == o && (!grip_resize.empty() || grip_scale);
            if (grip || (b == MouseButton::left && mover && !(o && l->no_move) && w.captured == o)) {
                if (!grip_resize.empty() && !(grip_scale && alt)) {
                    w.drag = LayoutWindow::Drag::resize;
                    w.user_sized = true;
                    w.resize_mode = grip_resize;
                } else if (grip_scale) {
                    w.drag = LayoutWindow::Drag::scale;
                    w.resize_mode = o->scale_mode;
                } else {
                    w.drag = LayoutWindow::Drag::move;
                    // Snapping and docking as in the classic UI: windows docked to the main window move with it.
                    const bool is_main = l->container && iequals(l->container->id, "main");
                    docking::begin_move(w.wnd, is_main || config::lock_ui.get());
                }
                GetCursorPos(&w.drag_start);
                w.drag_rect = {l->screen_x, l->screen_y, l->screen_x + px(l, l->width()), l->screen_y + px(l, l->height())};
                w.drag_size = {l->width(), l->height()};
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            w.hover_kept = false;
            if (!w.tracking) {
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, w.wnd, 0};
                TrackMouseEvent(&t);
                w.tracking = true;
            }
            if (w.drag != LayoutWindow::Drag::none) {
                POINT c;
                GetCursorPos(&c);
                const int dx = c.x - w.drag_start.x, dy = c.y - w.drag_start.y;
                if (w.drag == LayoutWindow::Drag::move) {
                    // a real drag cancels the click on the pressed object
                    if (w.captured && (std::abs(dx) > 2 || std::abs(dy) > 2) && w.captured->pressed) {
                        w.captured->pressed = false;
                        w.captured->invalidate();
                    }
                    docking::move_to_cursor(w.wnd); // position lands in WM_WINDOWPOSCHANGED
                } else if (w.drag == LayoutWindow::Drag::scale) {
                    // Wasabi's Layer::onMouseMove scaling: the dragged edges go to the cursor (snapped like a resize,
                    // 32 px at least), and the scale is the larger of the new width and height over the layout's.
                    const auto has = [&](const char* s) { return w.resize_mode.find(s) != std::string::npos; };
                    RECT r;
                    GetWindowRect(w.wnd, &r);
                    if (has("bottom")) r.bottom = c.y;
                    if (has("right")) r.right = c.x;
                    if (has("top")) r.top = c.y;
                    if (has("left")) r.left = c.x;
                    docking::snap_resize(w.wnd, r, docking::Edges{has("left"), has("top"), has("right"), has("bottom")});
                    if (r.right - r.left < 32) r.right = r.left + 32;
                    if (r.bottom - r.top < 32) r.bottom = r.top + 32;
                    if (l->width() > 0 && l->height() > 0) {
                        const double ratio = std::max(double(r.right - r.left) / l->width(), double(r.bottom - r.top) / l->height());
                        m_engine->set_scale(l, ratio / dpi_scale());
                        // the opposite edge stays where it is
                        if (has("left") || has("top")) {
                            if (has("left")) l->screen_x = w.drag_rect.right - px(l, l->width());
                            if (has("top")) l->screen_y = w.drag_rect.bottom - px(l, l->height());
                            layout_geometry_changed(l);
                        }
                    }
                } else {
                    // Left/top edges move the window too, keeping the opposite edge in place.
                    const auto has = [&](const char* s) { return w.resize_mode.find(s) != std::string::npos; };
                    // In layout pixels; the snapped rect in the window's.
                    const double f = factor(l);
                    int nw = w.drag_size.cx, nh = w.drag_size.cy;
                    const int ldx = int(std::lround(dx / f)), ldy = int(std::lround(dy / f));
                    if (has("right")) nw += ldx;
                    else if (has("left")) nw -= ldx;
                    if (has("bottom")) nh += ldy;
                    else if (has("top")) nh -= ldy;
                    l->clamp_size(nw, nh, true);
                    // Dragged edges snap like moves do.
                    const docking::Edges edges{has("left"), has("top"), has("right"), has("bottom")};
                    RECT r{edges.left ? w.drag_rect.right - px(l, nw) : w.drag_rect.left,
                           edges.top ? w.drag_rect.bottom - px(l, nh) : w.drag_rect.top, 0, 0};
                    r.right = r.left + px(l, nw);
                    r.bottom = r.top + px(l, nh);
                    docking::snap_resize(w.wnd, r, edges);
                    nw = int(std::lround((r.right - r.left) / f));
                    nh = int(std::lround((r.bottom - r.top) / f));
                    l->clamp_size(nw, nh, true);
                    if (has("left")) l->screen_x = w.drag_rect.right - px(l, nw);
                    if (has("top")) l->screen_y = w.drag_rect.bottom - px(l, nh);
                    l->set_size(nw, nh);
                    present(w);
                }
                return 0;
            }
            if (w.captured && w.captured->alive()) {
                w.captured->on_mouse_move(p);
                return 0;
            }
            // Wasabi's ClickWnd::onMouseMove: over an object only where WindowFromPoint finds this window (a move
            // posted under another window on top, GrayZ's Notifier over its main window in the tests, enters nothing)
            POINT sp = raw;
            ClientToScreen(w.wnd, &sp);
            if (w.hover && w.hover->alive()) w.hover->check_state();
            if (w.left && w.left->alive()) w.left->check_state();
            set_hover(w, WindowFromPoint(sp) == w.wnd ? hit(w, p) : nullptr);
            if (w.hover) w.hover->on_mouse_move(p);
            update_tooltip(w);
            return 0;
        }
        case WM_MOUSELEAVE:
            w.tracking = false;
            if (!w.captured && !w.hover_kept) set_hover(w, nullptr);
            return 0;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP: {
            const MouseButton b = msg == WM_LBUTTONUP ? MouseButton::left : MouseButton::right;
            const bool was_drag = w.drag != LayoutWindow::Drag::none, was_resize = w.drag == LayoutWindow::Drag::resize;
            w.drag = LayoutWindow::Drag::none;
            Ref<GuiObject> c(w.captured);
            w.captured = nullptr;
            const std::vector<HWND> followers = docking::moving(w.wnd) ? docking::docked_to(w.wnd) : std::vector<HWND>{};
            const bool was_move = docking::end_move(w.wnd);
            ReleaseCapture();
            if (was_move) {
                // As Wasabi: the dragged layout's onEndMove; windows that followed it get onMove, then onEndMove.
                Ref<GuiObject> keep(l);
                l->fire("onendmove");
                for (HWND f : followers)
                    for (auto& [fl, fw] : m_windows)
                        if (fw->wnd == f && fw->layout) {
                            Ref<GuiObject> fk(fw->layout);
                            fw->layout->fire("onmove");
                            if (fk->alive()) fw->layout->fire("onendmove");
                        }
            }
            // Layout::endResize: onUserResize(the window's screen position, its size), once, when the resize ends (not at
            // each step: Ebonite's frames refocus both windows and, below 258 px, move the frame 1 px each time)
            if (was_resize && m_engine && l->alive()) {
                Ref<GuiObject> keep(l);
                l->fire("onuserresize", {Value::of_int(m_engine->to_script(l->screen_x)), Value::of_int(m_engine->to_script(l->screen_y)),
                                         Value::of_int(l->width()), Value::of_int(l->height())});
            }
            if (was_drag && l->alive()) {
                save_pos(w);
                for (HWND f : followers)
                    for (auto& [fl, fw] : m_windows)
                        if (fw->wnd == f) save_pos(*fw);
            }
            // As Wasabi's GuiObjectI::guiobject_onRightButtonUp: the menu follows the script's onRightButtonUp unless
            // it ran "complete" (handlers alone don't stop it: Ebonite's frame mousetrap syncs its window, then the menu)
            bool script_complete = false;
            if (c && c->alive()) {
                // Wasabi's ClickWnd::onButtonUp: the pointer off the object (by the real cursor) leaves it before the
                // script's onLeftButtonUp (Inducer's module buttons then keep the hover image it shows there)
                POINT cur{};
                GetCursorPos(&cur);
                bool off = WindowFromPoint(cur) != w.wnd;
                if (!off) {
                    ScreenToClient(w.wnd, &cur);
                    off = hit(w, to_layout(cur, w.layout)) != c.get();
                }
                if (off && w.hover == c.get()) {
                    if (c->stays_entered_on_release()) w.hover_kept = true;
                    else w.hover = nullptr; // left by mouse_up
                }
                c->mouse_up(p, b, off);
                script_complete = m_engine && m_engine->last_fire_complete;
            }
            if (b == MouseButton::left) eq::end_edit();
            if (b == MouseButton::right && c && c->alive() && dynamic_cast<Vis*>(c.get())) {
                // As Wasabi's SAWnd: its menu after the script's onRightButtonUp, handled or not.
                POINT s = raw;
                ClientToScreen(w.wnd, &s);
                show_vis_menu(w.wnd, *static_cast<Vis*>(c.get()), s);
            } else if (b == MouseButton::right && !script_complete && !(m_engine && m_engine->script_menus != w.menus_at_down)) {
                // (a script's own menu at the press, e.g. Ebonite's on its buttons: in Winamp that menu takes the release)
                POINT s = raw;
                ClientToScreen(w.wnd, &s);
                // As the classic main window: the song title (and a text with rightclickaction=trackmenu) gets the
                // track's menu, a visualizer its modes, a transport button its commands; anything else (other buttons
                // too) the common menu.
                auto* t = dynamic_cast<Text*>(c.get());
                auto* bt = dynamic_cast<Button*>(c.get());
                if (t && t->rclick_ran) {
                    // the text's rightclickaction ran at the press: no menu
                } else if (t && (t->is_song_title() || t->rclick_action == "trackmenu") && player::show_track_menu(w.wnd, s)) {
                } else if (!(bt && player::show_transport_menu(w.wnd, s, bt->action))) {
                    show_menu(s, l);
                }
            }
            // As Wasabi's ClickWnd::onButtonUp: hovered by where the pointer is now (the push may have run a message
            // loop, or the press came from elsewhere): off this window, nothing is (buffy_the_vampire_slayer's button
            // swaps its image back in its onLeaveArea).
            // (not a Slider released off it: hover_kept, SliderWnd isn't a ClickWnd)
            POINT now{};
            GetCursorPos(&now);
            if (w.hover_kept) {
            } else if (WindowFromPoint(now) != w.wnd) set_hover(w, nullptr);
            else {
                ScreenToClient(w.wnd, &now);
                set_hover(w, hit(w, to_layout(now, w.layout)));
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            // As Wasabi: the second press of a double click is a press too (fast clicks on buttons all
            // count), then the double click.
            layout_proc(wnd, w, WM_LBUTTONDOWN, wp, lp);
            if (GuiObject* o = hit(w, p)) {
                // a double-click action (e.g. a titlebar's switch to shade) replaces the drag the press began
                if (!o->dblclick_action.empty() && w.drag == LayoutWindow::Drag::move) {
                    w.drag = LayoutWindow::Drag::none;
                    docking::end_move(w.wnd);
                }
                o->on_dblclick(p);
            }
            return 0;
        }
        case WM_RBUTTONDBLCLK: return layout_proc(wnd, w, WM_RBUTTONDOWN, wp, lp);
        case WM_CAPTURECHANGED:
            eq::end_edit();
            break;
        case WM_SIZE:
            if (wp == SIZE_RESTORED) {
                w.dirty = true;
                present(w);
                m_sync_pending = true;
            }
            break;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT cp;
                GetCursorPos(&cp);
                ScreenToClient(wnd, &cp);
                cp = to_layout(cp, l);
                GuiObject* top = hit(w, cp);
                for (GuiObject* o = top; o && o != l; o = o->parent()) {
                    if (o->wants_hand_cursor(cp)) {
                        SetCursor(LoadCursorW(nullptr, IDC_HAND));
                        return TRUE;
                    }
                    if (const int sc = o->size_cursor(cp)) { // a split frame's divider
                        SetCursor(LoadCursorW(nullptr, sc == 1 ? IDC_SIZEWE : IDC_SIZENS));
                        return TRUE;
                    }
                }
                // The nearest cursor= up from the hovered object (groups set it for their contents),
                // else a resize layer's size cursor.
                for (GuiObject* o = top; o && o != l; o = o->parent()) {
                    if (!o->cursor.empty())
                        if (HCURSOR c = object_cursor(o->cursor)) {
                            SetCursor(c);
                            return TRUE;
                        }
                    if (!o->resize_mode.empty() || !o->scale_mode.empty()) {
                        // Wasabi's Layer::getCursorType: the scale grip's with Alt (or when it doesn't resize)
                        const std::string rm = l->user_resize_mode(o->resize_mode);
                        const bool sc = !o->scale_mode.empty() && l->scalable && (rm.empty() || GetKeyState(VK_MENU) < 0);
                        if (LPCWSTR c = resize_cursor(sc ? o->scale_mode : rm)) {
                            SetCursor(LoadCursorW(nullptr, c));
                            return TRUE;
                        }
                    }
                }
            }
            break;
        case WM_MOUSEWHEEL: {
            const int d = GET_WHEEL_DELTA_WPARAM(wp);
            POINT sp{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(wnd, &sp);
            sp = to_layout(sp, l);
            for (GuiObject* o = hit(w, sp); o && o != l; o = o->parent())
                if (o->on_wheel(sp, d)) return 0; // a list scrolls
            set_volume(volume() + (d > 0 ? 8 : -8));
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            // BaseWnd's WM_KEYDOWN: the layout's onKeyDown(vk) (GuiObjectWnd::onKeyDown, every repeat too; no object
            // of ours takes the keyboard focus inside a layout), then the key goes on to the program's shortcuts
            // (Wasabi's forwardOnKeyDown: StripAmp's player.normal seeks on Left / Right as Winamp also does)
            if (msg == WM_KEYDOWN && l && l->alive()) {
                Ref<ScriptObject> keep(l);
                l->fire("onkeydown", {Value::of_int(int(wp))});
                if (!IsWindow(wnd)) return 0;
            }
            // the skin's accelerators (Winamp_Modern's Alt+F etc.: System.onAccelerator opens its menu bar's menus),
            // else System.onKeyDown (its Alt+G, Alt+A, Ctrl+W); a key they take goes no further
            if (m_engine && l && l->alive()) {
                Ref<Layout> keep(l);
                if (m_engine->key_down(*l, wasabi_key_string(wp))) {
                    // The key's character, already queued (TranslateMessage), goes now: a menu the accelerator opens
                    // (after this message) would take it as typed into it (Alt+I ran View's "Internet Radio", Alt+F beeped)
                    MSG ch;
                    while (PeekMessageW(&ch, wnd, WM_CHAR, WM_DEADCHAR, PM_REMOVE) || PeekMessageW(&ch, wnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_REMOVE)) {
                    }
                    return 0;
                }
                if (!IsWindow(wnd)) return 0;
            }
            if (keyboard_shortcut_manager::get()->on_keydown_auto(wp)) return 0;
            break;
        case WM_SYSCHAR:
            // Alt+letter: no beep (DefWindowProc's for a window without a menu bar), as Winamp's windows; Alt+Space
            // still opens the system menu
            if (wp != L' ') return 0;
            break;
        case WM_CLOSE:
            action("close", "", l);
            return 0;
        case WM_WINDOWPOSCHANGING:
            // Only user drags snap: other moves come from the skin (UpdateLayeredWindow, scripts).
            if (docking::moving(wnd)) docking::snap(wnd, reinterpret_cast<WINDOWPOS*>(lp));
            break;
        case WM_WINDOWPOSCHANGED: {
            // Keep the layout's position in step with the window (snapping, docked windows following).
            const auto* pos = reinterpret_cast<const WINDOWPOS*>(lp);
            if (!(pos->flags & SWP_NOMOVE) && !IsIconic(wnd)) {
                RECT r;
                GetWindowRect(wnd, &r);
                if (r.left != l->screen_x || r.top != l->screen_y) {
                    l->screen_x = r.left;
                    l->screen_y = r.top;
                    sync_embedded(w);
                    move_locked(*l);
                    // A user drag: the layout's onMove at each step (Wasabi's GuiObject drag), also in the windows docked
                    // to it (WindowTracker's cooperative move: Ebonite's playlist frame brings its content along)
                    if ((docking::moving(wnd) || docking::following(wnd)) && !w.in_onmove) {
                        w.in_onmove = true;
                        Ref<GuiObject> keep(l);
                        l->fire("onmove");
                        w.in_onmove = false;
                    }
                }
            }
            break;
        }
        case WM_MENUSELECT: // the open menu bar menu's selection: which menu it is in, whether it opens a submenu
            if (m_bar.active && !(HIWORD(wp) == 0xFFFF && !lp)) {
                m_bar.cur = reinterpret_cast<HMENU>(lp);
                m_bar.sub_selected = (HIWORD(wp) & MF_POPUP) != 0;
            }
            break;
        case WM_ACTIVATE: // during it the active window isn't settled yet: repainted after it
            PostMessageW(wnd, active_changed_msg, 0, 0);
            if (LOWORD(wp) != WA_INACTIVE) m_last_active = wnd; // the app window passes its activation on to it
            break;
        default:
            if (msg == fallback_area_msg()) {
                // For the skin tests (fb2k_capture): rect wp of where our stand-in for Winamp's frame texture shows
                // in a window holding our playlist (Engine::fallback_texture_area, with the playlist area painted as
                // present() does), counted again at wp 0; lp 0: left, top, else right, bottom, each plus 1 in a
                // 16-bit half (0: no such rect).
                if (!m_engine || !l) return 0;
                if (wp == 0) {
                    bool playlist = false;
                    for (const auto& e : w.embedded) playlist |= e.playlist;
                    w.fallback_area.clear();
                    if (playlist) w.fallback_area = m_engine->fallback_texture_area(*l, [&](Surface& s) { paint_playlist_area(w, s); });
                }
                if (wp >= w.fallback_area.size()) return 0;
                const RECT& r = w.fallback_area[wp];
                const LONG x = lp ? r.right : r.left, y = lp ? r.bottom : r.top;
                return LRESULT(uint16_t(x + 1)) | (LRESULT(uint16_t(y + 1)) << 16);
            }
            break;
        case active_changed_msg: // objects with an inactiveAlpha= paint differently (GuiObject::painting_alpha)
            if (m_engine && l && l->shown) {
                w.dirty = true;
                present(w);
            }
            return 0;
        }
        return DefWindowProcW(wnd, msg, wp, lp);
    }

    user_interface::HookProc_t m_hook = nullptr;
    std::unique_ptr<Callbacks> m_callbacks;
    // The now-playing art (Host::album_art_state): foobar2000's loader, shared with the Album Art element, tells when
    // a track's art is loaded or there is none; the skin's AlbumArtLayers are told then (Engine::on_album_art_loaded)
    int m_art_state = 0;
    struct ArtNotify : now_playing_album_art_notify {
        ModernUI& ui;
        explicit ArtNotify(ModernUI& u) : ui(u) {}
        void on_album_art(album_art_data::ptr data) override {
            const int st = data.is_valid() ? 1 : 0;
            ModernUI* u = &ui;
            ui.in_main_thread([u, st] {
                u->m_art_state = st;
                if (u->m_engine) u->m_engine->on_album_art_loaded();
            });
        }
    } m_art_notify{*this};
    int album_art_state() override { return m_art_state; }
    std::unique_ptr<PlaylistsCallback> m_playlists_cb;
    HWND m_app = nullptr;
    titleformat_object::ptr m_app_title_script; // update_app_title
    HWND m_last_active = nullptr;
    TaskbarButtons m_thumb_buttons; // the app window's thumbnail toolbar
    ULONGLONG m_thumb_invalidated = 0; // present: DwmInvalidateIconicBitmaps of the app window, throttled // the skin window last active (app_proc: the app window's activation goes there)
    HWND m_placeholder = nullptr;
    std::unique_ptr<Engine> m_engine;
    struct LockedInput {
        HWND wnd;
        UINT msg;
        WPARAM wp;
        LPARAM lp;
    };
    std::deque<LockedInput> m_locked_input; // hold_locked_input
    std::map<Layout*, std::unique_ptr<LayoutWindow>> m_windows;
    std::wstring m_skin_path;
    Store m_store;
    wsz::Visualizer m_sa; // Winamp's analyser data for Vis objects
    VuMeter m_vu;
    int m_eq_set[10] = {INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN, INT_MIN}; // gen_ff's m_lasteqband
    std::array<int, wsz::Visualizer::points + 4> m_sa_spec{};
    std::array<int, wsz::Visualizer::points> m_sa_scope{};
    std::chrono::steady_clock::time_point m_sa_time{};
    bool m_sa_ok = false;
    titleformat_object::ptr m_title_script;
    titleformat_object::ptr m_pledit_script; // PlEdit.getTitle
    metadb_handle_ptr m_last_played; // shown after playback stops when nothing is focused
    HFONT m_pl_font = nullptr;       // playlist_font()
    std::map<std::string, HCURSOR> m_cursors; // skin_cursor(), lowercase id
    bool m_sync_pending = false;
    bool m_unloading = false;
    POINT m_viewport{}; // the last viewport change, for System.onViewPortChanged
    // Elements are made from a pass of their own (create_elements_later), never inside sync_embedded's caller: it
    // may be a playback callback, where an element registering its play_callback is a bug check (Album Art at a
    // new track).
    bool m_create_elements = false, m_create_posted = false;
};

std::unique_ptr<ModernUI> g_engine; // while it runs (start, stop)

class always_on_top_notify : public config_object_notify {
public:
    t_size get_watched_object_count() override { return 1; }
    GUID get_watched_object(t_size) override { return standard_config_objects::bool_ui_always_on_top; }
    void on_watched_object_changed(const service_ptr_t<config_object>&) override {
        if (g_ui) g_ui->on_always_on_top_changed();
    }
};
FB2K_SERVICE_FACTORY(always_on_top_notify);

// Winamp's "Show notification" global hotkey (IPC_SHOW_NOTIFICATION): a View command foobar2000 can bind to a
// (global) key; skins with a notifier (System.onShowNotification) show it. Listed while a modern skin runs.
class show_notification_command : public mainmenu_commands {
public:
    t_uint32 get_command_count() override { return 1; }
    GUID get_command(t_uint32) override { return guids::cmd_show_notification; }
    void get_name(t_uint32, pfc::string_base& out) override { out = "Show notification"; }
    bool get_description(t_uint32, pfc::string_base& out) override {
        out = "Shows the Winamp skin's notifier, as Winamp's Show notification hotkey.";
        return true;
    }
    GUID get_parent() override { return mainmenu_groups::view; }
    bool get_display(t_uint32 i, pfc::string_base& text, t_uint32& flags) override {
        if (!g_ui || !g_ui->engine()) return false;
        flags = 0;
        get_name(i, text);
        return true;
    }
    void execute(t_uint32, service_ptr_t<service_base>) override {
        if (g_ui && g_ui->engine()) g_ui->engine()->show_notification();
    }
};
FB2K_SERVICE_FACTORY(show_notification_command);

} // namespace

void start(user_interface::HookProc_t hook) {
    if (g_engine) return;
    g_engine = std::make_unique<ModernUI>();
    g_engine->init(hook);
}

void stop() {
    if (!g_engine) return;
    g_engine->shutdown();
    g_engine.reset();
}

void activate() {
    if (g_engine) g_engine->activate();
}
void hide() {
    if (g_engine) g_engine->hide();
}
bool is_visible() { return g_engine && g_engine->is_visible(); }

std::wstring skin_path() { return wide(cfg_skin.get()); }

void set_skin(const std::wstring& path) {
    if (g_ui) g_ui->select_skin(path);
    else cfg_skin = pfc::stringcvt::string_utf8_from_wide(path.c_str()).get_ptr();
}

bool active() { return g_ui != nullptr; }

void set_test_clock(int time_of_day_ms) {
    g_test_clock = time_of_day_ms;
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->set_wall_clock(time_of_day_ms);
}

void set_test_time(int ms) {
    g_test_time = ms >= 0 ? ms : -2;
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->advance_virtual_time(ms >= 0 ? ms / 1000.0 : -1);
}

void set_test_tickers_off() {
    g_test_tickers_off = true;
}

void set_test_msgbox_off() {
    g_test_msgbox_off = true;
}

void set_test_scale_one() {
    g_test_scale_one = true;
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->set_every_scale(1.0); // the running skin too (after a mode's clicks)
}

bool set_test_config(const std::string& spec) {
    const size_t slash = spec.find('/'), eq = slash == std::string::npos ? std::string::npos : spec.find('=', slash);
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    if (!e || eq == std::string::npos) return false;
    std::wstring now;
    const std::string key = spec.substr(0, slash) + ";" + spec.substr(slash + 1, eq - slash - 1);
    if (!e->cfg_get_string(key, now)) return false;
    e->cfg_set_string(key, pfc::stringcvt::string_wide_from_utf8(spec.c_str() + eq + 1).get_ptr());
    return true;
}

void set_test_vis_off() {
    // the setting, and every Vis with a mode of its own too (a layout's made at start, a click's): as gen_skintest's
    // setMode(0) on each Vis in the test Winamp
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) {
        e->cfg_set(cfg_sa_mode, 0);
        e->set_every_vis_mode(0);
    }
}

GUID window_default(const char* which) {
    const std::string w = which;
    if (w == "library") return find_element_of(ui_element_subclass_media_library_viewers, "Album List");
    if (w == "vis") return find_element_of(ui_element_subclass_playback_visualisation, "Spectrum");
    if (w == "playlists") return find_element("Playlist Manager"); // Default UI's playlist switcher
    if (w == "albumart") {
        const GUID g = find_element("Album Art");
        return g != pfc::guid_null ? g : find_element_of(ui_element_subclass_selection_information, "Album Art");
    }
    return pfc::guid_null;
}

void album_art_changed() {
    if (g_ui) g_ui->art_element_changed();
}

void window_elements_changed() {
    if (g_ui) g_ui->window_elements_changed();
}

GUID window_element(const char* which) {
    const std::string w = which;
    cfg_string& cfg = w == "library" ? config::modern_window_library
                      : w == "vis"   ? config::modern_window_vis
                      : w == "albumart" ? config::modern_window_albumart
                      : w == "playlists" ? config::modern_window_playlists
                                        : config::modern_window_video;
    const pfc::string8 v = cfg.get();
    if (v.is_empty()) return pfc::guid_null;
    if (v == "default") return window_default(which);
    const GUID g = pfc::GUID_from_text(v.c_str());
    pfc::string8 name;
    return g != pfc::guid_null && element_name(g, name) ? g : pfc::guid_null; // its component is gone: none
}

bool render_about(int w, int h, modern::Surface& out) {
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    return e && e->open_about(w, h) && e->render_about(out);
}

void close_about() {
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->close_about();
}

std::vector<std::wstring> color_themes(std::wstring& current) {
    std::vector<std::wstring> out;
    current.clear();
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    if (!e) return out;
    for (const auto& s : e->skin().gamma_sets()) out.push_back(wide(s.id.c_str()));
    const std::string& cur = e->skin().gamma_set();
    if (!cur.empty()) current = wide(cur.c_str());
    else if (!out.empty()) current = out.front(); // none chosen: the first set
    return out;
}

void set_color_theme(const std::wstring& id) {
    if (Engine* e = g_ui ? g_ui->engine() : nullptr)
        e->set_color_theme(pfc::stringcvt::string_utf8_from_wide(id.c_str()).get_ptr());
}

void set_alt_fonts(bool on, bool keep_7bit) {
    if (on == config::modern_alt_fonts.get() && keep_7bit == config::modern_alt_fonts_keep_7bit.get()) return;
    config::modern_alt_fonts = on;
    config::modern_alt_fonts_keep_7bit = keep_7bit;
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->fonts_changed();
}

void set_scale_link(bool on) {
    if (on == config::modern_scale_link.get()) return;
    config::modern_scale_link = on;
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->scale_link_changed();
}

void set_opacity_link(bool on) {
    if (on == config::modern_opacity_link.get()) return;
    config::modern_opacity_link = on;
    if (Engine* e = g_ui ? g_ui->engine() : nullptr) e->opacity_link_changed();
}

void set_linked_opacity(int pct) {
    if (Engine* e = g_ui ? g_ui->engine() : nullptr; e && config::modern_opacity_link.get()) e->set_opacity(nullptr, pct);
    else config::modern_opacity = std::clamp(pct, 10, 100);
}

void set_linked_scale(double s) {
    if (Engine* e = g_ui ? g_ui->engine() : nullptr; e && config::modern_scale_link.get()) e->set_scale(nullptr, s);
    else config::modern_scale = int(std::lround(std::clamp(s, 0.1, 10.0) * 1000));
}

bool skin_has_options() {
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    return e && modern::skin_declares_options(*e);
}

namespace {
// The menu's text without its mnemonics and shortcut ("&Clock\tAlt+K": "Clock")
std::wstring option_text(const std::wstring& s) {
    std::wstring out;
    for (size_t i = 0; i < s.size() && s[i] != L'\t'; ++i) {
        if (s[i] == L'&') {
            if (i + 1 < s.size() && s[i + 1] == L'&') out += L'&', ++i;
            continue;
        }
        out += s[i];
    }
    const size_t b = out.find_first_not_of(L' '), en = out.find_last_not_of(L' ');
    return b == std::wstring::npos ? std::wstring() : out.substr(b, en - b + 1);
}
// gen_ff's makeSkinOptionsSubMenu: an item's attributes in order; "-" a separator, a GUID naming another item a
// submenu with its attributes, the rest options checked when not 0. Options numbered in order (by_id).
void walk_options(Engine& e, const modern::ConfigItemObject& item, int depth, std::vector<SkinOption>& out,
                  std::vector<modern::ConfigAttributeObject*>& by_id) {
    const auto attrs = item.attrs; // as they are now
    for (const auto& a : attrs) {
        if (!a->declared || a->name.empty()) continue;
        const std::wstring v = a->get();
        if (v == L"-") continue;
        SkinOption o;
        o.name = option_text(a->name);
        modern::ConfigItemObject* sub = depth < 8 && !v.empty() && v.front() == L'{' ? modern::config_item(e, v, false) : nullptr;
        if (sub && sub != &item) {
            o.folder = true;
            walk_options(e, *sub, depth + 1, o.children, by_id);
        } else {
            o.checked = _wtoi(v.c_str()) != 0;
            o.command = v != L"0" && v != L"1";
            o.id = int(by_id.size());
            by_id.push_back(a.get());
        }
        out.push_back(std::move(o));
    }
}
std::vector<SkinOption> skin_options(Engine& e, std::vector<modern::ConfigAttributeObject*>& by_id) {
    std::vector<SkinOption> out;
    if (const auto* item = modern::config_item(e, L"{1828d28f-78dd-4647-8532-eba504b8fc04}", false))
        walk_options(e, *item, 0, out, by_id);
    // a single page at the top (cindy1's, Quinto's: the skin's name): its contents shown in its place, one level
    // less to open (Winamp shows the page)
    while (out.size() == 1 && out.front().folder) {
        std::vector<SkinOption> inner = std::move(out.front().children);
        out = std::move(inner);
    }
    return out;
}
} // namespace

std::vector<SkinOption> skin_options() {
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    std::vector<modern::ConfigAttributeObject*> by_id;
    return e ? skin_options(*e, by_id) : std::vector<SkinOption>();
}

void toggle_skin_option(int id) {
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    if (!e) return;
    std::vector<modern::ConfigAttributeObject*> by_id;
    skin_options(*e, by_id);
    if (id < 0 || id >= int(by_id.size())) return;
    Ref<modern::ConfigAttributeObject> a(by_id[id]);
    a->set(_wtoi(a->get().c_str()) ? L"0" : L"1", true); // MenuActions::toggleOption: setDataAsInt
}

std::wstring skin_info_text() {
    Engine* e = g_ui ? g_ui->engine() : nullptr;
    return e ? wide(e->skin().info().text().c_str()) : std::wstring();
}
} // namespace wsz::modern_ui
