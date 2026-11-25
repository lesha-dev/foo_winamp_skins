#pragma once

#include "common/eq.h"
#include "classic/skin_window.h"

namespace wsz {

// What the equalizer's normal (unshaded) window shows besides the EQ's state.
struct EqDrawState {
    bool lit = true; // title bar highlighted
    bool close_down = false, shade_down = false, on_down = false, auto_down = false, presets_down = false;
    int slider_down = -1; // pressed slider: 0 preamp, 1..10 bands, -1 none
};

// The equalizer's normal window, 275x116 (also the Preferences preview).
void render_eq(Canvas& c, const Skin& skin, const EqDrawState& st);

class EqWindow : public SkinWindow {
public:
    static constexpr int width = 275, height = 116, shade_height = 14;

    void set_shade(bool on);
    bool shade() const { return m_shade; }

    bool can_shade() const override { return true; }
    bool is_shaded() const override { return m_shade; }
    void toggle_shade() override { set_shade(!m_shade); }
    void save_position();

    // Refreshes from eq state / playback (volume, balance shown in shade mode).
    void refresh() { invalidate(); }

protected:
    SIZE skin_size() const override { return { width, m_shade ? shade_height : height }; }
    void on_double_size_changed() override;
    void render(Canvas& c) override;
    bool is_control(POINT p) const override;
    void on_mouse_down(POINT p, bool dbl) override;
    void on_mouse_move(POINT p) override;
    void on_mouse_up(POINT p) override;
    void on_mouse_leave_capture() override;
    void on_wheel(int delta) override;
    void on_caption_dblclick() override { set_shade(!m_shade); }
    void on_position_saved(int x, int y) override;
    void on_visibility_changed(bool visible) override;
    const char* region_name() const override { return m_shade ? "equalizerws" : "equalizer"; } // region.txt, like Winamp

private:
    // label_*: the +12/0/-12 dB labels, which set all bands. Parts from preamp on are sliders.
    enum class Part { none, close, shade, on, autob, presets, label_max, label_zero, label_min, preamp, band0, volume = band0 + eq::band_count, balance };
    Part hit(POINT p) const;
    const wchar_t* tooltip_at(POINT p) const override;
    SkinCursor cursor_at(POINT p) const override;
    void drag_to(POINT p);
    void show_presets_menu();
    void render_normal(Canvas& c);
    void render_shade(Canvas& c);

    bool m_shade = false;
    Part m_pressed = Part::none;
    bool m_inside = false;
    int m_grab = 0; // cursor y within the dragged EQ slider thumb
};

} // namespace wsz
