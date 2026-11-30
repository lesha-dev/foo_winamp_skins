// sandbox_window: keeps the Windows Sandbox window usable for the capture tools running inside it (skintest's
// sandbox jobs): a minimized sandbox stops drawing its desktop, so nothing there has a foreground window and the
// captures break. Finds the sandbox client's top-level window; when it's minimized, restores it and maximizes it
// as its title bar's button does (WM_SYSCOMMAND SC_MAXIMIZE: the sandbox resizes its desktop on that, not on
// ShowWindow), then waits until it's no longer iconic.
// Exit code: 0 shown already, 1 restored, 2 no sandbox window.
#include <windows.h>
#include <cstdio>
#include <cwchar>

static bool is_sandbox_process(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    const bool ok = QueryFullProcessImageNameW(p, 0, path, &n) != 0;
    CloseHandle(p);
    if (!ok) return false;
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    return _wcsnicmp(name, L"WindowsSandbox", 14) == 0; // WindowsSandboxClient.exe, WindowsSandboxRemoteSession.exe
}

static BOOL CALLBACK find(HWND h, LPARAM lp) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!is_sandbox_process(pid)) return TRUE;
    *reinterpret_cast<HWND*>(lp) = h;
    return FALSE;
}

int main() {
    HWND w = nullptr;
    EnumWindows(find, reinterpret_cast<LPARAM>(&w));
    if (!w) { printf("no Windows Sandbox window\n"); return 2; }
    if (!IsIconic(w)) return 0;
    PostMessageW(w, WM_SYSCOMMAND, SC_RESTORE, 0);
    for (int i = 0; i < 40 && IsIconic(w); ++i) Sleep(50);
    if (!IsZoomed(w)) PostMessageW(w, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    for (int i = 0; i < 40 && !IsZoomed(w); ++i) Sleep(50);
    printf("Windows Sandbox window restored (it was minimized)\n");
    return 1;
}
