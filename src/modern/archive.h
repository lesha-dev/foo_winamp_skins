#pragma once
// Read-only file set of a modern skin (.wal/.zip archive or unpacked folder). No foobar2000 dependencies.

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace wsz::modern {

class Archive {
public:
    // Loads every file of a .wal/.zip or a directory tree. Throws std::runtime_error on failure. The root is the
    // directory of the shallowest root_file (a classic skin: "text.bmp"), which must be there.
    static std::unique_ptr<Archive> load(const std::wstring& path, const std::string& root_file = "skin.xml");

    // Path relative to the skin root ("xml/player.xml"); case-insensitive, '\\' or '/', "." and ".." resolved.
    // Null when missing.
    const std::vector<uint8_t>* find(const std::string& path) const;
    bool exists(const std::string& path) const { return find(path) != nullptr; }

    // Skin root inside the archive: the directory holding skin.xml ("" or "SkinName/").
    const std::string& root() const { return m_root; }
    // Every file's path relative to the root (normalised); files outside the root left out.
    std::vector<std::string> paths() const;

private:
    std::map<std::string, std::vector<uint8_t>> m_files; // normalised full path -> data
    std::string m_root;
};

// Lowercase, forward slashes, "." / ".." / duplicate separators removed, each name's trailing spaces and dots too (as Windows).
std::string normalize_path(const std::string& path);
// "a/b/c.xml" -> "a/b/"
std::string dir_of(const std::string& path);
// Joins a reference against a base directory, normalised.
std::string join_path(const std::string& dir, const std::string& rel);

} // namespace wsz::modern
