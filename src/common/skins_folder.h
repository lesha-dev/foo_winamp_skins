#pragma once

#include <string>
#include <vector>

namespace wsz::skins_folder {

struct Entry {
    std::wstring name; // display name: file name without extension, or directory name
    std::wstring path; // full path
};

// Classic (.wsz) and modern (.wal) skins have separate folders.
enum class Kind { classic, modern };

// Custom folder chosen in Preferences, else <profile>\winamp-skins or <profile>\winamp-modern-skins
// (created on first use).
std::wstring path(Kind kind = Kind::classic);

// Store a new folder; the default folder is stored as empty.
void set_path(const std::wstring& dir);
void set_path(Kind kind, const std::wstring& dir);

// Folder picker starting at `start`; returns true and sets `out` if a folder was chosen.
bool browse(HWND owner, const std::wstring& start, std::wstring& out);

// .wsz/.zip files and unpacked skin directories (containing main.bmp) in the folder, naturally sorted.
std::vector<Entry> list();
std::vector<Entry> list(const std::wstring& dir);
// Modern skins: .wal files and unpacked directories containing skin.xml, naturally sorted.
std::vector<Entry> list_modern();
std::vector<Entry> list_modern(const std::wstring& dir);
std::vector<Entry> list(Kind kind, const std::wstring& dir);

// A random skin from the folder, other than `exclude` when there's a choice; empty if the folder has none.
std::wstring random(const std::wstring& exclude);

void open_in_explorer(Kind kind = Kind::classic);
void open_in_explorer(const std::wstring& dir);

} // namespace wsz::skins_folder
