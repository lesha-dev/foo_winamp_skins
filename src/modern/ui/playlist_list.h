#pragma once
// Winamp's own playlist editor list for modern skins: the active playlist's rows in the playlist font and
// the skin's list colours, with Winamp's mouse and keyboard handling. Its window has a standard vertical
// scrollbar (meant to be clipped off) so the host's skinned scrollbar drives it like any hosted list.

#include "common/drop_target.h"

#include <functional>
#include <memory>

namespace wsz::modern_ui {

struct ListColors {
    // As Winamp's playlist (pledit.txt's NormalBG, Normal, SelectedBG, Current): selected rows keep
    // their text color; the playing track's is Current.
    COLORREF background, text, selected_bg, current;
};

class PlaylistList : private DropTarget::Handler {
public:
    PlaylistList();
    ~PlaylistList() override;
    PlaylistList(const PlaylistList&) = delete;
    PlaylistList& operator=(const PlaylistList&) = delete;

    bool create(HWND parent);
    HWND hwnd() const { return m_wnd; }
    void set_rect(const RECT& r);
    void set_colors(const ListColors& c);
    void update_font();         // Options: playlist font / size changed
    void update_title_format(); // Options: playlist title format changed
    // The playing track into view, centred when off screen (Winamp's PlDir.showCurrentlyPlayingEntry); its
    // playlist made active first. Selection and focus stay.
    void show_playing();
    void show_item(size_t item); // the same for an entry of the displayed playlist (PlEdit.showTrack)

    // Right-click outside the selection (empty list area): the host's menu, at screen coordinates.
    std::function<void(POINT)> on_menu;
    // Set: paints the list's background (client size) instead of its background color. gen_ff's PlaylistEditor, a
    // Wasabi ListWnd: the skin's list background bitmap tiled over the skin under it.
    std::function<void(HDC, int, int)> paint_backdrop;
    std::function<void()> on_changed; // the rows changed (added, removed, another playlist)
    bool overflows() const;           // more rows than fit

private:
    class Callbacks;
    friend class Callbacks;

    static LRESULT CALLBACK s_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT proc(UINT msg, WPARAM wp, LPARAM lp);
    void paint();
    int rows() const;
    int row_at(int y) const; // item index, or -1
    void clamp_scroll();
    void ensure_visible(size_t item);
    void update_scrollbar();
    void scroll_to(long long first);
    void changed();
    void mouse_down(POINT p, bool dbl);
    void mouse_move(POINT p);
    void mouse_up();
    void context_menu(POINT screen, bool from_keyboard);
    void move_focus(int delta, bool extend);
    bool key_down(WPARAM vk);

    bool drop_over(POINT client) override;
    void drop_leave() override;
    DropTarget::Sink drop(POINT client) override;
    size_t drop_index(POINT client) const;

    HWND m_wnd = nullptr;
    std::unique_ptr<Callbacks> m_callbacks;
    titleformat_object::ptr m_script;
    HFONT m_font = nullptr;
    int m_row_h = 13;
    ListColors m_colors{RGB(0, 0, 0), RGB(0, 255, 0), RGB(0, 0, 198), RGB(255, 255, 255)}; // Winamp's defaults
    size_t m_scroll = 0;        // first visible row
    size_t m_anchor = SIZE_MAX; // shift-select anchor
    bool m_pressed = false;
    bool m_drag_reorder = false;
    int m_drag_row = -1;
    size_t m_reduce_to = SIZE_MAX; // click on a selected row: select only it on release unless dragged
    int m_wheel = 0;               // unconsumed wheel delta
    DropTarget m_drop;
    size_t m_drop_at = SIZE_MAX;
};

} // namespace wsz::modern_ui
