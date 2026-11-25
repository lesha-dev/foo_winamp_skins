#pragma once

#include <string>
#include <vector>

namespace wsz::skins_folder {

// Classic (.wsz) and modern (.wal) skins, both in the one skins folder (as Winamp's Skins folder).
enum class Kind { classic, modern };

struct Entry {
    std::wstring name; // display name: file name without extension, or directory name
    std::wstring path; // full path
    Kind kind;
};

// The engine a skin needs: modern for a .wal or a directory with skin.xml, else classic.
Kind kind_of(const std::wstring& path);

// Custom folder chosen in Preferences, else <profile>\winamp-skins (created on first use).
std::wstring path();

// Store a new folder; the default folder is stored as empty.
void set_path(const std::wstring& dir);

// Folder picker starting at `start`; returns true and sets `out` if a folder was chosen.
bool browse(HWND owner, const std::wstring& start, std::wstring& out);

// The skins in the folder, both kinds, naturally sorted: .wsz/.zip files and directories with main.bmp
// (classic), .wal files and directories with skin.xml (modern).
std::vector<Entry> list();
std::vector<Entry> list(const std::wstring& dir);

// A random classic skin from the folder, other than `exclude` when there's a choice; empty if the folder has none.
std::wstring random(const std::wstring& exclude);

void open_in_explorer();
void open_in_explorer(const std::wstring& dir);

} // namespace wsz::skins_folder
