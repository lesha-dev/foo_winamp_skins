#include "common/stdafx.h"
#include "common/config.h"
#include "common/guids.h"
#include "classic/main_window.h"
#include "common/resource.h"

#include <foobar2000/SDK/coreDarkMode.h>

#include <commctrl.h>

// Display > Winamp Skins > Classic: the classic skins' behaviour and display options.
namespace wsz {
namespace {

class OptionsPrefsInstance : public preferences_page_instance {
public:
    explicit OptionsPrefsInstance(preferences_page_callback::ptr callback) : m_callback(callback) {}

    void create(HWND parent) {
        CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(IDD_PREFS_OPTIONS), parent, &s_dlgproc, reinterpret_cast<LPARAM>(this));
    }

    t_uint32 get_state() override {
        t_uint32 s = preferences_state::resettable | preferences_state::dark_mode_supported;
        if (has_changed()) s |= preferences_state::changed;
        return s;
    }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }

    void apply() override {
        config::dim_titlebars = checked(IDC_DIM_TITLEBARS);
        config::smooth_resize = checked(IDC_SMOOTH_RESIZE);
        const bool dsize_all_now = checked(IDC_DSIZE_ALL) && !config::double_size_all.get();
        config::double_size_all = checked(IDC_DSIZE_ALL);
        config::clutterbar = checked(IDC_CLUTTERBAR);
        config::oldschool_pl_buttons = checked(IDC_OLDSCHOOL_PL);
        config::title_easter_egg = checked(IDC_TITLE_EGG);
        config::title_bitmap_font = checked(IDC_TITLE_BITMAP);
        config::title_font_alt = checked(IDC_TITLE_ALT);
        config::random_skin = checked(IDC_RANDOM_SKIN);
        config::random_skin_on_play = checked(IDC_RANDOM_PLAY);
        if (MainWindow* w = MainWindow::instance()) {
            if (dsize_all_now) w->sync_double_size(); // all windows take the main window's double size
            w->apply_display_options();
        }
        changed();
    }

    void reset() override {
        CheckDlgButton(m_wnd, IDC_DIM_TITLEBARS, BST_CHECKED);
        CheckDlgButton(m_wnd, IDC_SMOOTH_RESIZE, BST_UNCHECKED);
        CheckRadioButton(m_wnd, IDC_DSIZE_ALL, IDC_DSIZE_EACH, IDC_DSIZE_ALL);
        CheckDlgButton(m_wnd, IDC_CLUTTERBAR, BST_CHECKED);
        CheckDlgButton(m_wnd, IDC_OLDSCHOOL_PL, BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_TITLE_EGG, BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_TITLE_BITMAP, BST_CHECKED);
        CheckDlgButton(m_wnd, IDC_TITLE_ALT, BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_RANDOM_SKIN, BST_UNCHECKED);
        CheckRadioButton(m_wnd, IDC_RANDOM_STARTUP, IDC_RANDOM_PLAY, IDC_RANDOM_STARTUP);
        update_enabled();
        changed();
    }

private:
    static INT_PTR CALLBACK s_dlgproc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            reinterpret_cast<OptionsPrefsInstance*>(lp)->m_wnd = wnd;
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
        }
        auto* self = reinterpret_cast<OptionsPrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER));
        if (!self) return FALSE;
        service_ptr_t<OptionsPrefsInstance> keep(self);
        switch (msg) {
        case WM_INITDIALOG:
            self->on_init();
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(wp) == IDC_TITLE_BITMAP || LOWORD(wp) == IDC_RANDOM_SKIN) self->update_enabled();
            if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == CBN_SELCHANGE || (HIWORD(wp) == EN_CHANGE && self->m_initialized))
                self->changed();
            return TRUE;
        case WM_DESTROY:
            SetWindowLongPtrW(wnd, DWLP_USER, 0);
            self->m_wnd = nullptr;
            return FALSE;
        }
        return FALSE;
    }

    void on_init() {
        m_dark.AddDialogWithControls(m_wnd);
        CheckDlgButton(m_wnd, IDC_DIM_TITLEBARS, config::dim_titlebars.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_SMOOTH_RESIZE, config::smooth_resize.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(m_wnd, IDC_DSIZE_ALL, IDC_DSIZE_EACH, config::double_size_all.get() ? IDC_DSIZE_ALL : IDC_DSIZE_EACH);
        CheckDlgButton(m_wnd, IDC_CLUTTERBAR, config::clutterbar.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_OLDSCHOOL_PL, config::oldschool_pl_buttons.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_TITLE_EGG, config::title_easter_egg.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_TITLE_BITMAP, config::title_bitmap_font.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_TITLE_ALT, config::title_font_alt.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_wnd, IDC_RANDOM_SKIN, config::random_skin.get() ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(m_wnd, IDC_RANDOM_STARTUP, IDC_RANDOM_PLAY, config::random_skin_on_play.get() ? IDC_RANDOM_PLAY : IDC_RANDOM_STARTUP);
        update_enabled();
        m_initialized = true;
    }

    // The alternative style only applies to the Windows-font title, like Winamp; when only with a random skin.
    void update_enabled() {
        EnableWindow(GetDlgItem(m_wnd, IDC_TITLE_ALT), !checked(IDC_TITLE_BITMAP));
        for (int id : { IDC_RANDOM_STARTUP, IDC_RANDOM_PLAY }) EnableWindow(GetDlgItem(m_wnd, id), checked(IDC_RANDOM_SKIN));
    }

    bool checked(int id) const { return IsDlgButtonChecked(m_wnd, id) == BST_CHECKED; }

    bool has_changed() const {
        if (!m_wnd) return false;
        return checked(IDC_DIM_TITLEBARS) != config::dim_titlebars.get()
            || checked(IDC_SMOOTH_RESIZE) != config::smooth_resize.get()
            || checked(IDC_DSIZE_ALL) != config::double_size_all.get()
            || checked(IDC_CLUTTERBAR) != config::clutterbar.get()
            || checked(IDC_OLDSCHOOL_PL) != config::oldschool_pl_buttons.get()
            || checked(IDC_TITLE_EGG) != config::title_easter_egg.get()
            || checked(IDC_TITLE_BITMAP) != config::title_bitmap_font.get()
            || checked(IDC_TITLE_ALT) != config::title_font_alt.get()
            || checked(IDC_RANDOM_SKIN) != config::random_skin.get()
            || checked(IDC_RANDOM_PLAY) != config::random_skin_on_play.get();
    }

    void changed() { m_callback->on_state_changed(); }

    HWND m_wnd = nullptr;
    preferences_page_callback::ptr m_callback;
    fb2k::CCoreDarkModeHooks m_dark;
    bool m_initialized = false;
};

class OptionsPrefsPage : public preferences_page_v3 {
public:
    const char* get_name() override { return "Classic"; }
    GUID get_guid() override { return guids::prefs_classic_skins_page; }
    GUID get_parent_guid() override { return guids::prefs_page; }
    double get_sort_priority() override { return 1.0; }
    preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent, preferences_page_callback::ptr callback) override {
        auto obj = fb2k::service_new<OptionsPrefsInstance>(callback);
        obj->create(parent);
        if (!obj->get_wnd()) throw exception_win32(GetLastError());
        return obj;
    }
};

preferences_page_factory_t<OptionsPrefsPage> g_options_prefs_page;

} // namespace
} // namespace wsz
