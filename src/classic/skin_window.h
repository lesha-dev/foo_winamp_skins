#pragma once

#include "classic/canvas.h"
#include "classic/skin.h"
#include "classic/tooltip.h"

namespace wsz {

// Base for the secondary Winamp windows (equalizer, playlist): a borderless popup owned by the main
// window, drawn from a 1x canvas, with caption-drag, docking/snapping and keyboard forwarding.
class SkinWindow {
public:
    virtual ~SkinWindow();

    void create(HWND owner, const wchar_t* title, int x, int y);
    void destroy();
    HWND hwnd() const { return m_wnd; }

    void set_skin(const Skin* skin);
    bool visible() const { return m_wnd && IsWindowVisible(m_wnd); }

    // Double size: the skin is drawn at twice the DPI scale; hosted UI elements keep their own size inside
    // the larger frame. Use MainWindow::toggle_double_size to follow Options (all windows or just this one).
    bool is_double_size() const { return m_double_size; }
    void set_double_size(bool on);

    // Window actions at the top of its context menu; unsupported ones are shown disabled.
    virtual bool can_shade() const { return false; }
    virtual bool is_shaded() const { return false; }
    virtual void toggle_shade() {}
    virtual bool can_rename() const { return false; }
    virtual void rename() {}
    void show(bool on);
    void invalidate();

protected:
    // Size in skin pixels and the integer display scale (DPI scale, doubled in double size).
    virtual SIZE skin_size() const = 0;
    int scale() const { return m_scale; }
    // After set_double_size: store the flag.
    virtual void on_double_size_changed() {}
    // After the display scale changed (double size, DPI): lay out child windows.
    virtual void on_scale_changed() {}
    virtual void render(Canvas& c) = 0;
    // Client points over controls get mouse input; everything else drags the window.
    virtual bool is_control(POINT skin_pt) const = 0;
    virtual void on_mouse_down(POINT, bool /*dblclick*/) {}
    virtual void on_mouse_move(POINT) {}
    virtual void on_mouse_up(POINT) {}
    virtual void on_mouse_leave_capture() {}
    // While true, the window keeps the mouse captured after button-up and gets every click (open popup).
    virtual bool holds_mouse() const { return false; }
    // Tooltip text for the point (skin coordinates), or null.
    virtual const wchar_t* tooltip_at(POINT) const { return nullptr; }
    // Skinned cursor for the point (skin coordinates).
    virtual SkinCursor cursor_at(POINT) const = 0;
    virtual void on_right_click(POINT screen_pt);
    virtual void on_wheel(int /*delta*/) {}
    virtual bool on_key(WPARAM /*vk*/) { return false; }
    virtual void on_caption_dblclick() {}
    virtual void on_position_saved(int /*x*/, int /*y*/) {}
    virtual void on_visibility_changed(bool /*visible*/) {}
    virtual const char* region_name() const { return nullptr; }
    // Return true to swallow the message.
    virtual bool on_message(UINT, WPARAM, LPARAM, LRESULT&) { return false; }
    // destroy(): the window still exists.
    virtual void on_destroying() {}

    // Recomputes window size, canvas and region from skin_size()/scale(). With move_docked, windows docked
    // to it follow (shade, double size); user resizing leaves them in place, like Winamp.
    void apply_geometry(bool move_docked = true);
    // Highlighted titlebar: focused, or always when dimming is off.
    bool title_lit() const;
    POINT to_skin(POINT client) const { return { client.x / scale(), client.y / scale() }; }

    HWND m_wnd = nullptr;
    const Skin* m_skin = nullptr;
    bool m_active = false;
    bool m_double_size = false;
    int m_scale = 1;
    Canvas m_canvas;
    Tooltip m_tooltip;

private:
    static LRESULT CALLBACK s_wndproc(HWND, UINT, WPARAM, LPARAM);
    LRESULT wndproc(UINT msg, WPARAM wp, LPARAM lp);
    void apply_region();
    int target_scale() const;
    void apply_scale();
    void save_window_position();
    void paint();
};

} // namespace wsz
