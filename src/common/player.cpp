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

void play_location(const char* location, HWND parent) {
    const pfc::list_single_ref_t<const char*> urls(location);
    playlist_incoming_item_filter_v2::get()->process_locations_async(urls,
        playlist_incoming_item_filter_v2::op_flag_no_filter | playlist_incoming_item_filter_v2::op_flag_delay_ui,
        nullptr, nullptr, parent, process_locations_notify::create([](metadb_handle_list_cref items) {
            if (!items.get_count()) return;
            auto pm = playlist_manager::get();
            size_t pl = pm->get_active_playlist();
            if (pl == SIZE_MAX) {
                pl = pm->create_playlist_autoname();
                pm->set_active_playlist(pl);
            }
            pm->playlist_clear(pl);
            pm->playlist_add_items(pl, items, pfc::bit_array_false());
            pm->playlist_execute_default_action(pl, 0);
        }));
}

void show_file_info() {
    metadb_handle_ptr track;
    if (!playback_control::get()->get_now_playing(track) && !playlist_manager::get()->activeplaylist_get_focus_item_handle(track)) return;
    metadb_handle_list items;
    items.add_item(track);
    standard_commands::run_context(standard_commands::guid_context_file_properties, items);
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
    if (standard_config_objects::query_show_keyboard_shortcuts_in_menus() &&
        keyboard_shortcut_manager::get()->get_key_description_for_action(guid, pfc::guid_null, keys, keyboard_shortcut_manager::TYPE_MAIN, false))
        text << "\t" << keys;
    UINT mf = MF_STRING;
    if (flags & mainmenu_commands::flag_disabled) mf |= MF_GRAYED;
    if (flags & (mainmenu_commands::flag_checked | mainmenu_commands::flag_radiochecked)) mf |= MF_CHECKED;
    AppendMenuW(menu, mf, id, pfc::stringcvt::string_wide_from_utf8(text).get_ptr());
}
} // namespace

bool show_transport_menu(HWND owner, POINT screen, const std::string& action) {
    using sc = standard_commands;
    enum : UINT { id_start_of_list = 0x100, id_end_of_list };
    std::vector<GUID> commands; // menu item i + 1
    bool start = false, end = false;
    if (action == "prev") commands = {sc::guid_main_previous, sc::guid_seek_back_5s}, start = true;
    else if (action == "play") commands = {sc::guid_main_play, sc::guid_main_random};
    else if (action == "pause") commands = {sc::guid_main_pause, sc::guid_main_play_or_pause};
    else if (action == "stop") commands = {sc::guid_main_stop, sc::guid_main_stop_after_current};
    else if (action == "next") commands = {sc::guid_main_next, sc::guid_seek_ahead_5s}, end = true;
    else return false;
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < commands.size(); ++i) append_main_command(menu, UINT(i + 1), commands[i]);
    if (start) AppendMenuW(menu, MF_STRING, id_start_of_list, L"&Start of list");
    if (end) AppendMenuW(menu, MF_STRING, id_end_of_list, L"&End of list");
    SetForegroundWindow(owner);
    const UINT cmd = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screen.x, screen.y, 0, owner, nullptr));
    DestroyMenu(menu);
    if (cmd == id_start_of_list) first_track(false);
    else if (cmd == id_end_of_list) first_track(true);
    else if (cmd >= 1 && cmd <= commands.size()) sc::run_main(commands[cmd - 1]);
    return true;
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
