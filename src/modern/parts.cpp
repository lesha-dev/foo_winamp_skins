#include "modern/parts.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <iterator>

namespace wsz::modern {
namespace {

std::wstring module_dir() {
    HMODULE mod = nullptr; // the module this code is in: the component, or the harness
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&module_dir), &mod);
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(mod, buf, DWORD(std::size(buf)));
    std::wstring p(buf, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

} // namespace

std::wstring parts_path() {
    std::wstring where[3] = {module_dir() + L"\\foo_winamp_skins-parts.zip", module_dir() + L"\\parts", L""};
    wchar_t env[MAX_PATH * 2];
    if (const DWORD n = GetEnvironmentVariableW(L"WSZ_PARTS", env, DWORD(std::size(env))); n && n < std::size(env)) where[2] = env;
    for (const auto& p : where)
        if (!p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    return {};
}

} // namespace wsz::modern
