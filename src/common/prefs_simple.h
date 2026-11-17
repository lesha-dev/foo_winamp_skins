#pragma once
// A preferences page that only shows a dialog: nothing to apply (a placeholder page, a parent page).

#include <foobar2000/SDK/coreDarkMode.h>

namespace wsz {

class SimplePrefsInstance : public preferences_page_instance {
public:
    explicit SimplePrefsInstance(int dialog) : m_dialog(dialog) {}
    void create(HWND parent) {
        CreateDialogParamW(core_api::get_my_instance(), MAKEINTRESOURCEW(m_dialog), parent, &s_dlgproc, reinterpret_cast<LPARAM>(this));
    }
    t_uint32 get_state() override { return preferences_state::dark_mode_supported; }
    fb2k::hwnd_t get_wnd() override { return m_wnd; }
    void apply() override {}
    void reset() override {}

private:
    static INT_PTR CALLBACK s_dlgproc(HWND wnd, UINT msg, WPARAM, LPARAM lp) {
        if (msg == WM_INITDIALOG) {
            auto* self = reinterpret_cast<SimplePrefsInstance*>(lp);
            self->m_wnd = wnd;
            SetWindowLongPtrW(wnd, DWLP_USER, lp);
            self->m_dark.AddDialogWithControls(wnd);
            return TRUE;
        }
        if (msg == WM_DESTROY)
            if (auto* self = reinterpret_cast<SimplePrefsInstance*>(GetWindowLongPtrW(wnd, DWLP_USER))) {
                SetWindowLongPtrW(wnd, DWLP_USER, 0);
                self->m_wnd = nullptr;
            }
        return FALSE;
    }

    int m_dialog;
    HWND m_wnd = nullptr;
    fb2k::CCoreDarkModeHooks m_dark;
};

// instantiate() for a page showing `dialog`.
inline preferences_page_instance::ptr make_simple_prefs(int dialog, HWND parent) {
    auto obj = fb2k::service_new<SimplePrefsInstance>(dialog);
    obj->create(parent);
    if (!obj->get_wnd()) throw exception_win32(GetLastError());
    return obj;
}

} // namespace wsz
