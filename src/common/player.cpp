#include "common/stdafx.h"
#include "common/player.h"
#include "common/config.h"

#include <cmath>

namespace wsz::player {
namespace {

bool starts_with(const char* s, const char* prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

bool is_shuffle_order(const char* name) { return starts_with(name, "Shuffle") || starts_with(name, "Random"); }
bool is_repeat_order(const char* name) { return starts_with(name, "Repeat"); }

} // namespace

void format_playing_title(pfc::string_base& out, const titleformat_object::ptr& script) {
    auto pc = playback_control::get();
    auto pm = playlist_manager::get();
    t_size playlist = 0, index = 0;
    if (pm->get_playing_item_location(&playlist, &index)) {
        titleformat_hook_impl_list hook(index, pm->playlist_get_item_count(playlist));
        pc->playback_format_title(&hook, out, script, nullptr, playback_control::display_level_all);
    } else {
        pc->playback_format_title(nullptr, out, script, nullptr, playback_control::display_level_all);
    }
}

pfc::string8 active_order() {
    auto pm = playlist_manager::get();
    return pm->playback_order_get_name(pm->playback_order_get_active());
}

std::vector<pfc::string8> orders(bool shuffle) {
    std::vector<pfc::string8> out;
    auto pm = playlist_manager::get();
    const size_t n = pm->playback_order_get_count();
    for (size_t i = 0; i < n; ++i) {
        const char* name = pm->playback_order_get_name(i);
        if (shuffle ? is_shuffle_order(name) : is_repeat_order(name)) out.emplace_back(name);
    }
    return out;
}

void set_order(const char* name) {
    auto pm = playlist_manager::get();
    const size_t n = pm->playback_order_get_count();
    for (size_t i = 0; i < n; ++i) {
        if (strcmp(pm->playback_order_get_name(i), name) == 0) {
            pm->playback_order_set_active(i);
            return;
        }
    }
}

OrderState order_state() {
    const pfc::string8 name = active_order();
    OrderState st;
    st.shuffle = is_shuffle_order(name);
    st.repeat = is_repeat_order(name);
    return st;
}

double db_to_slider(double db) { return std::clamp(std::pow(2.0, db / 10.0), 0.0, 1.0); }

double slider_to_db(double slider) {
    if (slider <= 0) return -100.0;
    return std::max(-100.0, 10.0 * std::log2(slider));
}

void play() {
    auto pc = playback_control::get();
    if (pc->is_paused()) pc->pause(false);
    else pc->start(playback_control::track_command_play);
}

void pause() {
    auto pc = playback_control::get();
    if (pc->is_playing()) pc->pause(!pc->is_paused());
}

void stop() { playback_control::get()->stop(); }
void toggle_stop_after_current() {
    auto pc = playback_control::get();
    pc->set_stop_after_current(!pc->get_stop_after_current());
}
void previous() { standard_commands::main_previous(); }
void next() { standard_commands::main_next(); }
void prev_button() {
    if (GetKeyState(VK_CONTROL) < 0) first_track(false);
    else if (GetKeyState(VK_SHIFT) < 0) standard_commands::run_main(standard_commands::guid_seek_back_5s);
    else previous();
}
void next_button() {
    if (GetKeyState(VK_CONTROL) < 0) first_track(true);
    else if (GetKeyState(VK_SHIFT) < 0) standard_commands::run_main(standard_commands::guid_seek_ahead_5s);
    else next();
}
void stop_button() {
    if (GetKeyState(VK_CONTROL) < 0) toggle_stop_after_current();
    else stop();
}
void first_track(bool last) {
    auto pm = playlist_manager::get();
    size_t pl = pm->get_playing_playlist();
    if (pl == SIZE_MAX) pl = pm->get_active_playlist();
    if (pl == SIZE_MAX) return;
    const size_t n = pm->playlist_get_item_count(pl);
    if (!n) return;
    const size_t item = last ? n - 1 : 0;
    // Like Winamp: plays it while playing, otherwise only moves there.
    if (playback_control::get()->is_playing()) pm->playlist_execute_default_action(pl, item);
    else {
        pm->playlist_set_focus_item(pl, item);
        pm->playlist_set_selection(pl, pfc::bit_array_true(), pfc::bit_array_one(item));
    }
}
void open_files() { standard_commands::main_open(); }

void show_file_info() {
    metadb_handle_ptr track;
    if (!playback_control::get()->get_now_playing(track) && !playlist_manager::get()->activeplaylist_get_focus_item_handle(track)) return;
    metadb_handle_list items;
    items.add_item(track);
    standard_commands::run_context(standard_commands::guid_context_file_properties, items);
}

bool show_track_menu(HWND owner, POINT screen) {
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
    SetForegroundWindow(owner);
    const UINT cmd = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screen.x, screen.y, 0, owner, nullptr));
    DestroyMenu(menu);
    if (cmd) cm->execute_by_id(cmd - 1);
    return true;
}

} // namespace wsz::player
