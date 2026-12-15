#include "modern/archive.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <miniz.h>

#include <algorithm>
#include <stdexcept>

namespace wsz::modern {

namespace {

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::vector<uint8_t> read_file(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open " + narrow(path));
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    if (size.QuadPart > 256ll * 1024 * 1024) {
        CloseHandle(h);
        throw std::runtime_error("file too large: " + narrow(path));
    }
    std::vector<uint8_t> data(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = data.empty() || ReadFile(h, data.data(), (DWORD)data.size(), &read, nullptr);
    CloseHandle(h);
    if (!ok || read != data.size()) throw std::runtime_error("cannot read " + narrow(path));
    return data;
}

void read_dir(const std::wstring& dir, const std::string& prefix, std::map<std::string, std::vector<uint8_t>>& out,
              int depth) {
    if (depth > 16) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::string rel = prefix + narrow(name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            read_dir(dir + L"\\" + name, rel + "/", out, depth + 1);
        else
            out[normalize_path(rel)] = read_file(dir + L"\\" + name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

} // namespace

std::string normalize_path(const std::string& path) {
    std::vector<std::string> parts;
    std::string cur;
    auto flush = [&] {
        if (cur.empty() || cur == ".") {
        } else if (cur == "..") {
            if (!parts.empty()) parts.pop_back();
        } else {
            // as Windows opens a file (Winamp unpacks a skin to disk): a name's trailing spaces and dots dropped
            // (citralgold's <include file="player-normal-group.xml ">)
            while (!cur.empty() && (cur.back() == ' ' || cur.back() == '.')) cur.pop_back();
            if (!cur.empty()) parts.push_back(cur);
        }
        cur.clear();
    };
    for (char c : path) {
        if (c == '/' || c == '\\') flush();
        else cur += (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    }
    flush();
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += '/';
        out += parts[i];
    }
    return out;
}

std::string dir_of(const std::string& path) {
    const size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? std::string() : path.substr(0, p + 1);
}

std::string join_path(const std::string& dir, const std::string& rel) {
    if (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) return normalize_path(rel);
    return normalize_path(dir + rel);
}

std::vector<std::string> Archive::paths() const {
    std::vector<std::string> out;
    for (const auto& [name, data] : m_files)
        if (name.compare(0, m_root.size(), m_root) == 0) out.push_back(name.substr(m_root.size()));
    return out;
}

std::unique_ptr<Archive> Archive::load(const std::wstring& path, const std::string& root_file) {
    auto a = std::make_unique<Archive>();
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) throw std::runtime_error("not found: " + narrow(path));
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        read_dir(path, "", a->m_files, 0);
    } else {
        const std::vector<uint8_t> data = read_file(path);
        mz_zip_archive zip{};
        if (!mz_zip_reader_init_mem(&zip, data.data(), data.size(), 0))
            throw std::runtime_error("not a valid zip archive");
        const mz_uint count = mz_zip_reader_get_num_files(&zip);
        for (mz_uint i = 0; i < count; ++i) {
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory || !st.m_is_supported) continue;
            if (st.m_uncomp_size > 64u * 1024 * 1024) continue;
            size_t size = 0;
            void* p = mz_zip_reader_extract_to_heap(&zip, i, &size, 0);
            if (!p) continue;
            auto& v = a->m_files[normalize_path(st.m_filename)];
            v.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + size);
            mz_free(p);
        }
        mz_zip_reader_end(&zip);
    }
    // Root: the shallowest skin.xml.
    size_t best = std::string::npos;
    for (const auto& [name, data] : a->m_files) {
        const size_t n = root_file.size();
        if (name == root_file || (name.size() > n && name[name.size() - n - 1] == '/' && name.compare(name.size() - n, n, root_file) == 0)) {
            const size_t depth = std::count(name.begin(), name.end(), '/');
            if (depth < best) {
                best = depth;
                a->m_root = dir_of(name);
            }
        }
    }
    if (best == std::string::npos) throw std::runtime_error(root_file + " not found");
    return a;
}

const std::vector<uint8_t>* Archive::find(const std::string& path) const {
    auto it = m_files.find(join_path(m_root, path));
    if (it == m_files.end()) it = m_files.find(normalize_path(path));
    return it == m_files.end() ? nullptr : &it->second;
}

} // namespace wsz::modern
