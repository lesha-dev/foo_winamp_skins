// Test helper for Winamp (not shipped; winamp_capture installs it with gen_skintest.dll in the portable test Winamp's
// Plugins for a capture and removes it after): loads gen_skintest.dll early. Winamp loads its input plug-ins (in_init)
// before its general ones (load_genplugins, gen_ff first: the skin and its scripts load there), so gen_skintest's
// virtual clock (SKINTEST_CLOCK=1) is in place before Wasabi starts: the timers a skin's scripts set at load, the low
// precision ones too (due at GetTickCount + delay), start at virtual time 0. Not an input plug-in: it returns no
// module, so Winamp frees it (In.cpp LoadInputPlugin); gen_skintest stays loaded, and is the same module Winamp
// loads as a general plug-in later.
#include <windows.h>

extern "C" __declspec(dllexport) void* __cdecl winampGetInModule2() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&winampGetInModule2), &self))
        return nullptr;
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return nullptr;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash || (slash - path) + 18 >= MAX_PATH) return nullptr;
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"gen_skintest.dll");
    LoadLibraryW(path); // kept loaded: no FreeLibrary
    return nullptr;
}
