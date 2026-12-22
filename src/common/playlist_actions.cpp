#include "common/stdafx.h"
#include "common/playlist_actions.h"

namespace wsz::playlist_actions {

namespace {

const wchar_t* const labels[5][4] = {
    {L"Add URL", L"Add folder", L"Add file(s)", nullptr},
    {L"Remove misc", L"Remove all", L"Crop", L"Remove selected"},
    {L"Invert selection", L"Select none", L"Select all", nullptr},
    {L"Sort list", L"File info", L"Misc options", nullptr},
    {L"New list", L"Save list", L"Load list", nullptr},
};

} // namespace

int item_count(Menu m) { return m == Menu::rem ? 4 : 3; }

const wchar_t* item_label(Menu m, int item) {
    return item >= 0 && item < item_count(m) ? labels[static_cast<int>(m)][item] : L"";
}

void run(Menu menu, int item, HWND owner, const TrackMenu& track) {
    auto pm = playlist_manager::get();
    const size_t n = pm->activeplaylist_get_item_count();
    POINT pt;
    GetCursorPos(&pt);
    switch (menu) {
    case Menu::add:
        if (item == 0) standard_commands::main_add_location();
        else if (item == 1) standard_commands::main_add_directory();
        else standard_commands::main_add_files();
        break;
    case Menu::rem:
        if (item == 0) {
            HMENU m = CreatePopupMenu();
            append_remove_misc_items(m, 1);
            const UINT cmd = track(m, pt);
            DestroyMenu(m);
            if (cmd) run_remove_misc(cmd - 1);
        } else if (item == 1) pm->activeplaylist_clear();
        else if (item == 2) pm->activeplaylist_remove_selection(true);
        else pm->activeplaylist_remove_selection(false);
        break;
    case Menu::sel:
        if (item == 0) {
            pfc::bit_array_bittable sel(n);
            pm->activeplaylist_get_selection_mask(sel);
            pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_not(sel));
        } else if (item == 1) pm->activeplaylist_clear_selection();
        else pm->activeplaylist_set_selection(pfc::bit_array_true(), pfc::bit_array_true());
        break;
    case Menu::misc:
        if (item == 0) {
            sort_menu(pt, track);
        } else if (item == 1) {
            metadb_handle_list items;
            pm->activeplaylist_get_selected_items(items);
            if (items.get_count()) standard_commands::context_file_properties(items);
        } else {
            contextmenu_manager::win32_run_menu_context_playlist(owner, &pt);
        }
        break;
    case Menu::list:
        if (item == 0) standard_commands::main_create_playlist();
        else if (item == 1) standard_commands::main_save_playlist();
        else standard_commands::main_load_playlist();
        break;
    }
}

void append_remove_misc_items(HMENU m, UINT first) {
    AppendMenuW(m, MF_STRING, first, L"Remove &dead items");
    AppendMenuW(m, MF_STRING, first + 1, L"Remove d&uplicates");
}

void run_remove_misc(UINT item) {
    if (item == 0) standard_commands::main_remove_dead_entries();
    else if (item == 1) standard_commands::main_remove_duplicates();
}

enum : UINT { sort_title, sort_file, sort_path, sort_reverse, sort_random };

void append_sort_items(HMENU m, UINT first) {
    AppendMenuW(m, MF_STRING, first + sort_title, L"Sort list by &title");
    AppendMenuW(m, MF_STRING, first + sort_file, L"Sort list by &filename");
    AppendMenuW(m, MF_STRING, first + sort_path, L"Sort list by &path and filename");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, first + sort_reverse, L"&Reverse list");
    AppendMenuW(m, MF_STRING, first + sort_random, L"R&andomize list");
}

void run_sort(UINT item) {
    auto pm = playlist_manager::get();
    const size_t n = pm->activeplaylist_get_item_count();
    if (item == sort_title) pm->activeplaylist_sort_by_format("%title%", false);
    else if (item == sort_file) pm->activeplaylist_sort_by_format("%filename_ext%", false);
    else if (item == sort_path) pm->activeplaylist_sort_by_format("%path%", false);
    else if (item == sort_random) pm->activeplaylist_sort_by_format(nullptr, false);
    else if (item == sort_reverse && n > 1) {
        std::vector<size_t> order(n);
        for (size_t i = 0; i < n; ++i) order[i] = n - 1 - i;
        pm->activeplaylist_reorder_items(order.data(), n);
    }
}

void sort_menu(POINT pt, const TrackMenu& track) {
    HMENU m = CreatePopupMenu();
    append_sort_items(m, 1);
    const UINT cmd = track(m, pt);
    DestroyMenu(m);
    if (cmd) run_sort(cmd - 1);
}

} // namespace wsz::playlist_actions
