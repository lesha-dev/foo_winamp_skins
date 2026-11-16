#include "common/stdafx.h"
#include "common/skins_folder.h"
#include "common/config.h"

#include <shobjidl.h>

#include <shellapi.h>
#include <shlwapi.h>

#include <algorithm>
#include <random>

namespace wsz::skins_folder {
namespace {

bool has_ext(const std::wstring& name, const wchar_t* ext) {
    const size_t n = wcslen(ext);
    return name.size() > n && _wcsicmp(name.c_str() + name.size() - n, ext) == 0;
}

bool is_skin_dir(const std::wstring& dir) {
    const std::wstring main = dir + L"\\main.bmp";
    return GetFileAttributesW(main.c_str()) != INVALID_FILE_ATTRIBUTES;
}

} // namespace

static cfg_string& folder_cfg(Kind kind) { return kind == Kind::modern ? config::modern_skins_folder : config::skins_folder; }

static std::wstring default_path(Kind kind) {
    const pfc::string8 native = filesystem::g_get_native_path(core_api::pathInProfile(kind == Kind::modern ? "winamp-modern-skins" : "winamp-skins"));
    std::wstring dir = pfc::stringcvt::string_wide_from_utf8(native).get_ptr();
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring path(Kind kind) {
    const char* custom = folder_cfg(kind).get();
    if (*custom) return pfc::stringcvt::string_wide_from_utf8(custom).get_ptr();
    return default_path(kind);
}

void set_path(const std::wstring& dir) { set_path(Kind::classic, dir); }

void set_path(Kind kind, const std::wstring& dir) {
    if (_wcsicmp(dir.c_str(), default_path(kind).c_str()) == 0) folder_cfg(kind) = "";
    else folder_cfg(kind) = pfc::stringcvt::string_utf8_from_wide(dir.c_str()).get_ptr();
}

bool browse(HWND owner, const std::wstring& start_dir, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    bool chosen = false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"Select skins folder");
    IShellItem* start = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(start_dir.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
        dlg->SetFolder(start);
        start->Release();
    }
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
                out = name;
                CoTaskMemFree(name);
                chosen = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return chosen;
}

std::vector<Entry> list() { return list(path()); }

std::vector<Entry> list(const std::wstring& dir) {
    std::vector<Entry> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring full = dir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (is_skin_dir(full)) out.push_back({ name, full });
        } else if (has_ext(name, L".wsz") || has_ext(name, L".zip")) {
            out.push_back({ name.substr(0, name.size() - 4), full });
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}

std::vector<Entry> list(Kind kind, const std::wstring& dir) { return kind == Kind::modern ? list_modern(dir) : list(dir); }

std::vector<Entry> list_modern() { return list_modern(path(Kind::modern)); }

std::vector<Entry> list_modern(const std::wstring& dir) {
    std::vector<Entry> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring full = dir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (GetFileAttributesW((full + L"\\skin.xml").c_str()) != INVALID_FILE_ATTRIBUTES) out.push_back({ name, full });
        } else if (has_ext(name, L".wal")) {
            out.push_back({ name.substr(0, name.size() - 4), full });
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}

void open_in_explorer(Kind kind) { open_in_explorer(path(kind)); }

void open_in_explorer(const std::wstring& dir) {
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

std::wstring random(const std::wstring& exclude) {
    std::vector<Entry> skins = list();
    if (skins.size() > 1)
        skins.erase(std::remove_if(skins.begin(), skins.end(), [&](const Entry& e) { return _wcsicmp(e.path.c_str(), exclude.c_str()) == 0; }), skins.end());
    if (skins.empty()) return {};
    static std::mt19937 rng{ std::random_device{}() };
    return skins[std::uniform_int_distribution<size_t>(0, skins.size() - 1)(rng)].path;
}

} // namespace wsz::skins_folder
