#pragma once

#include "classic/controls.h"

#include <array>

struct ITaskbarList3;

namespace wsz {

class Skin;

// Thumbnail toolbar under the taskbar preview: Winamp's Previous, Play, Pause, Stop, Next drawn from the skin's
// cbuttons.bmp (the classic UI), or neutral glyphs of our own (set_neutral: the modern UI, as foobar2000's Default
// UI has). Hidden while neither.
class TaskbarButtons {
public:
    TaskbarButtons();
    ~TaskbarButtons();
    TaskbarButtons(const TaskbarButtons&) = delete;
    TaskbarButtons& operator=(const TaskbarButtons&) = delete;

    void attach(HWND wnd);
    void detach();
    void set_skin(const Skin* skin);
    // Neutral glyphs instead of a skin's, in the taskbar theme's colour (theme_changed: drawn again).
    void set_neutral(bool on);
    void theme_changed();

    // Returns true for the "TaskbarButtonCreated" message (Explorer started or restarted).
    bool on_message(UINT msg);
    // Control for a thumbnail button click (WM_COMMAND), else Control::none.
    Control on_command(WPARAM wp) const;

private:
    void add_buttons();
    void update_buttons();
    void build_icons();
    void free_icons();

    static constexpr size_t count = 5;
    HWND m_wnd = nullptr;
    ITaskbarList3* m_taskbar = nullptr;
    bool m_added = false;
    const Skin* m_skin = nullptr;
    bool m_neutral = false;
    std::array<HICON, count> m_icons{};
};

} // namespace wsz
