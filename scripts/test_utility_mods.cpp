#define WH_MOD
#define WH_EDITING
#include <windhawk_utils.h>

#include <dbt.h>
#include <exdisp.h>
#include <exdispid.h>
#include <oleacc.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <winioctl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
HWND__ foreground{};
ULONGLONG now = 1;

#define GetForegroundWindow() (&::foreground)
#define GetTickCount64() ::now

#if __has_include("local@auto-maximize.wh.cpp")
namespace maximize {
RECT bounds, restored;
bool zoomed;
#define GetClassNameW(window, name, size) lstrcpynW(name, L"Test", size)
#define GetWindowLongW(window, index) WS_OVERLAPPEDWINDOW
#define IsWindowVisible(window) TRUE
#define IsZoomed(window) zoomed
#define GetWindowRect(window, rect) (*(rect) = maximize::bounds, TRUE)
#define GetMonitorInfoW(handle, info) \
    ((info)->rcWork = RECT{-1000, 20, 0, 820}, TRUE)
#define ShowWindowAsync(window, cmd) (zoomed = (cmd) == SW_MAXIMIZE)
#define WaitForSingleObject(handle, timeout) WAIT_TIMEOUT
#define SetWindowPos(window, after, x, y, w, h, flags) \
    (restored = RECT{x, y, (x) + (w), (y) + (h)}, TRUE)
#include "local@auto-maximize.wh.cpp"
#undef SetWindowPos
#undef WaitForSingleObject
#undef ShowWindowAsync
#undef GetMonitorInfoW
#undef GetWindowRect
#undef IsZoomed
#undef IsWindowVisible
#undef GetWindowLongW
#undef GetClassNameW

bool CheckRestore(PCWSTR ini) {
    auto threshold =
        GetPrivateProfileIntW(L"Settings", L"maximizeThreshold", 90, ini);
    auto size = GetPrivateProfileIntW(L"Settings", L"restoredSize", 70, ini);
    if (threshold < 1 || threshold > 100 || size < 1 || size > 100)
        return false;
    g_settings.store({int(threshold), int(size)});
    std::unordered_map<HWND, WindowState> windows;
    HWND last = nullptr;
    bounds = {-1000, 20, -1000 + int(threshold) * 10, 19 + int(threshold) * 8};
    ProcessForegroundWindow(windows, last);
    if (zoomed)
        return false;
    ++bounds.bottom;
    ProcessForegroundWindow(windows, last);
    if (!zoomed)
        return false;

    zoomed = false;
    --bounds.bottom;
    ProcessForegroundWindow(windows, last);
    if (!IsRectEmpty(&restored))
        return false;
    now += 1000;
    ProcessForegroundWindow(windows, last);
    int halfWidth = size * 5, halfHeight = size * 4;
    RECT centered{-500 - halfWidth, 420 - halfHeight, -500 + halfWidth,
                  420 + halfHeight};
    return !zoomed && EqualRect(&restored, &centered);
}
}  // namespace maximize
#endif

#if __has_include("local@capslock-indicator.wh.cpp")
namespace indicator {
bool caps;
#define GetKeyState(key) ((key) == VK_CAPITAL && caps)
#define EnumDisplayMonitors(...) TRUE
#define CreateWindowExW(...) nullptr
#define SetTimer(...) 0
#define KillTimer(...) TRUE
#include "local@capslock-indicator.wh.cpp"
#undef KillTimer
#undef SetTimer
#undef CreateWindowExW
#undef EnumDisplayMonitors
#undef GetKeyState

bool CheckNotifications() {
    g_settings.notifications = true;
    g_settings.allMonitors = true;
    g_settings.duration = 500;
    auto& key = g_settings.keys[1];
    key.notification = true;
    key.persistent[true] = true;
    key.messages[false] = L"Off";
    caps = true;
    ControllerProc(nullptr, WM_TIMER, kUpdateTimer, 0);
    now += 1000;
    ControllerProc(nullptr, WM_TIMER, kOverlayTimer, 0);
    if (!g_overlay.visible || g_overlay.text != L"Caps Lock is on")
        return false;
    caps = false;
    ControllerProc(nullptr, WM_TIMER, kUpdateTimer, 0);
    if (!g_overlay.visible || g_overlay.text != L"Off")
        return false;
    now += 500;
    ControllerProc(nullptr, WM_TIMER, kOverlayTimer, 0);
    return !g_overlay.visible;
}
}  // namespace indicator
#endif

#if __has_include("local@desktop-media.wh.cpp")
namespace media {
#include "local@desktop-media.wh.cpp"

bool CheckLinks(const fs::path& folder) {
    DesktopMedia media{};
    media.desktopPath = folder;
    media.settings.showMaximized = true;
    auto root = folder.root_path();
    auto shortcut = folder / "test.lnk";
    auto moved = folder / "moved.lnk";
    auto id = CreateDriveLink(media, shortcut, root.c_str(), DRIVE_REMOVABLE);
    if (!id)
        return false;
    {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        wchar_t target[MAX_PATH];
        int show = 0;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                    CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&link))) ||
            FAILED(link.As(&file)) ||
            FAILED(file->Load(shortcut.c_str(), STGM_READ)) ||
            FAILED(link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) ||
            FAILED(link->GetShowCmd(&show)) || show != SW_SHOWMAXIMIZED ||
            _wcsicmp(target, root.c_str()) != 0)
            return false;
    }

    auto& drive = media.drives[0];
    drive.path = shortcut;
    drive.identity = *id;
    if (!MoveFileW(shortcut.c_str(), moved.c_str()))
        return false;
    std::ofstream(shortcut) << "replacement";
    if (!RemoveDriveLink(media, 0) || !fs::exists(shortcut))
        return false;
    drive.path = moved;
    drive.identity = *id;
    return RemoveDriveLink(media, 0) && !fs::exists(moved);
}
}  // namespace media
#endif

#if __has_include("local@explorer-tab-utility.wh.cpp")
namespace tabs {
bool explorer;
#define GetClassNameW(window, name, size) \
    lstrcpynW(name, explorer ? L"CabinetWClass" : L"Test", size)
#define PostMessageW(...) TRUE
#define SendInput(...) 0
#include "local@explorer-tab-utility.wh.cpp"
#undef SendInput
#undef PostMessageW
#undef GetClassNameW

bool CheckShortcuts() {
    auto settings = std::make_shared<Settings>();
    Shortcut duplicate{};
    duplicate.explorer = duplicate.enabled = duplicate.handled = true;
    duplicate.keys[ParseKey(L"Ctrl")] = duplicate.keys[ParseKey(L"D")] = true;
    duplicate.action = Action::Duplicate;
    settings->shortcuts.push_back(duplicate);
    Shortcut open{};
    open.enabled = open.handled = open.asTab = true;
    open.keys[ParseKey(L"Win")] = open.keys[ParseKey(L"E")] = true;
    open.delay = 100;
    settings->shortcuts.push_back(open);
    g_settings = settings;
    g_workerWindow = &foreground;

    Keys keys{};
    keys[VK_RCONTROL] = keys['D'] = true;
    if (QueueShortcuts(keys, 0, false, {}) || !g_commands.empty())
        return false;
    explorer = true;
    if (!QueueShortcuts(keys, 0, false, {}) || g_commands.size() != 1 ||
        g_commands.front().frame != &foreground ||
        g_commands.front().shortcut.action != Action::Duplicate)
        return false;
    explorer = false;
    keys = {};
    keys[VK_RWIN] = keys['E'] = true;
    return QueueShortcuts(keys, 0, false, {}) && g_commands.size() == 2 &&
           g_commands.back().shortcut.asTab && !g_commands.back().frame &&
           g_commands.back().due == now + 100;
}
}  // namespace tabs
#endif

#if __has_include("local@superf4.wh.cpp")
namespace closekey {
int requests;
#define GetAsyncKeyState(key) (g_ctrl || g_alt ? 0x8000 : 0)
#define GetWindowThreadProcessId(window, id) (*(id) = 123, 1)
#define PostMessageW(window, message, wp, lp) (++requests, TRUE)
#define CallNextHookEx(...) 0
#define TerminateProcess(...) FALSE
#include "local@superf4.wh.cpp"
#undef TerminateProcess
#undef CallNextHookEx
#undef PostMessageW
#undef GetWindowThreadProcessId
#undef GetAsyncKeyState

bool CheckShortcut() {
    KBDLLHOOKSTRUCT ctrl{VK_LCONTROL}, alt{VK_LMENU}, f4{VK_F4};
    KeyboardHook(HC_ACTION, WM_KEYDOWN, LPARAM(&ctrl));
    if (KeyboardHook(HC_ACTION, WM_KEYDOWN, LPARAM(&f4)) || requests)
        return false;
    KeyboardHook(HC_ACTION, WM_KEYUP, LPARAM(&f4));
    KeyboardHook(HC_ACTION, WM_SYSKEYDOWN, LPARAM(&alt));
    if (!KeyboardHook(HC_ACTION, WM_SYSKEYDOWN, LPARAM(&f4)))
        return false;
    KeyboardHook(HC_ACTION, WM_SYSKEYDOWN, LPARAM(&f4));
    return requests == 1 && g_targetWindow == &foreground && g_targetPid == 123;
}
}  // namespace closekey
#endif

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || !fs::path(argv[1]).is_absolute())
        return 1;
    auto name = fs::path(argv[1]).stem();
    if (GetPrivateProfileIntW(L"Mod", L"Disabled", TRUE, argv[1]))
        return 1;
    std::optional<bool> passed;
#if __has_include("local@auto-maximize.wh.cpp")
    if (name == L"local@auto-maximize")
        passed = maximize::CheckRestore(argv[1]);
#endif
#if __has_include("local@capslock-indicator.wh.cpp")
    if (name == L"local@capslock-indicator")
        passed = indicator::CheckNotifications();
#endif
#if __has_include("local@desktop-media.wh.cpp")
    if (name == L"local@desktop-media") {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
            return 2;
        auto folder = fs::current_path() /
                      (L"media-" + std::to_wstring(GetCurrentProcessId()));
        if (!CreateDirectoryW(folder.c_str(), nullptr)) {
            CoUninitialize();
            return 2;
        }
        passed = media::CheckLinks(folder);
        DeleteFileW((folder / "test.lnk").c_str());
        DeleteFileW((folder / "moved.lnk").c_str());
        RemoveDirectoryW(folder.c_str());
        CoUninitialize();
    }
#endif
#if __has_include("local@explorer-tab-utility.wh.cpp")
    if (name == L"local@explorer-tab-utility")
        passed = tabs::CheckShortcuts();
#endif
#if __has_include("local@superf4.wh.cpp")
    if (name == L"local@superf4")
        passed = closekey::CheckShortcut();
#endif
    if (!passed) {
        puts("Missing local utility mod source");
        return 2;
    }
    printf("Isolated utility behavior check %s\n",
           *passed ? "passed" : "failed");
    return *passed ? 0 : 1;
}
