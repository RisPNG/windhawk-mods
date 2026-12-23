#define WH_MOD
#define WH_EDITING
#include <windhawk_utils.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <psapi.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <format>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

#if __has_include("local@notifications-placement.wh.cpp")
#include "local@notifications-placement.wh.cpp"
#endif

#if __has_include("local@ignore-focus-loss.wh.cpp")
namespace focus {
#include "local@ignore-focus-loss.wh.cpp"
}
#endif

#if __has_include("local@taskbar-thumbnails.wh.cpp")
namespace thumbnails {
#include "local@taskbar-thumbnails.wh.cpp"

bool CheckHover() {
    static int shown;
    ShowWindow_Original = [](HWND, int) -> BOOL {
        ++shown;
        return TRUE;
    };
    HoverFlyoutController_ShowTaskListButtonHoverFlyout_Original =
        [](void*, void*, void*, int, int, bool) {
            ShowWindow_Hook(reinterpret_cast<HWND>(1), SW_SHOWNOACTIVATE);
        };
    HoverFlyoutModel_TransitionToFlyoutVisibleStickyState_Original =
        [](void*, void*) {};
    g_settings.mode = Mode::disabled;
    HoverFlyoutController_ShowTaskListButtonHoverFlyout_Hook(
        nullptr, nullptr, nullptr, 0, 0, false);
    if (shown) {
        return false;
    }
    HoverFlyoutModel_TransitionToFlyoutVisibleStickyState_Hook(nullptr,
                                                               nullptr);
    return shown == 1;
}
}  // namespace thumbnails
#endif

#if __has_include("local@win-d-per-monitor.wh.cpp")
namespace desktop {
HWND background;
POINT pointer;
#define GetCursorPos(pos) (*(pos) = pointer, TRUE)
#define FindWindowA(cls, title) desktop::background
#define FindWindowExA(parent, after, cls, title) desktop::background
#define AllowSetForegroundWindow(id) ((void)0)
#define AttachThreadInput(from, to, attach) FALSE
#include "local@win-d-per-monitor.wh.cpp"
#undef AttachThreadInput
#undef AllowSetForegroundWindow
#undef FindWindowExA
#undef FindWindowA
#undef GetCursorPos
#undef log

int CheckShowDesktop() {
    auto isolated = CreateDesktopW(
        (L"MonitorTest" + std::to_wstring(GetCurrentProcessId())).c_str(),
        nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!isolated || !SetThreadDesktop(isolated)) {
        return 2;
    }
    std::vector<RECT> screens;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR, HDC, LPRECT rect, LPARAM data) -> BOOL {
            reinterpret_cast<std::vector<RECT>*>(data)->push_back(*rect);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&screens));
    if (screens.size() < 2) {
        return 2;
    }
    background = CreateWindowW(L"STATIC", L"Desktop", WS_POPUP, 0, 0, 1, 1,
                               nullptr, nullptr, nullptr, nullptr);
    HWND windows[2]{};
    for (int i = 0; i < 2; ++i) {
        windows[i] = CreateWindowW(
            L"STATIC", L"Sample", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            screens[i].left + 30, screens[i].top + 30, 480, 360, nullptr,
            nullptr, nullptr, nullptr);
    }
    auto pinned = CreateWindowExW(
        WS_EX_TOPMOST, L"STATIC", L"Pinned", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        screens[0].left + 60, screens[0].top + 60, 480, 360, nullptr, nullptr,
        nullptr, nullptr);
    if (!background || !windows[0] || !windows[1] || !pinned) {
        return 2;
    }
    pointer = {screens[0].left + 40, screens[0].top + 40};
    for (bool minimize : {true, false}) {
        if (!WindShowDesktop::showDesktop()) {
            return 1;
        }
        MSG message;
        while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessage(&message);
        }
        if (!!IsIconic(windows[0]) != minimize || IsIconic(windows[1]) ||
            !!IsIconic(pinned) != minimize ||
            (GetWindowLongW(windows[0], GWL_EXSTYLE) & WS_EX_TOPMOST) ||
            !(GetWindowLongW(pinned, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
            return 1;
        }
    }
    puts("Minimize and restore kept to one monitor and topmost states");
    return 0;
}
}  // namespace desktop
#endif

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        return 1;
    }
    const auto id = std::filesystem::path(argv[1]).stem().wstring();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#if __has_include("local@notifications-placement.wh.cpp")
    if (id == L"local@notifications-placement") {
        wchar_t device[512], horizontal[32], vertical[32];
        GetPrivateProfileStringW(L"Settings", L"monitorInterfaceName", L"",
                                 device, ARRAYSIZE(device), argv[1]);
        GetPrivateProfileStringW(L"Settings", L"horizontalPlacement", L"",
                                 horizontal, ARRAYSIZE(horizontal), argv[1]);
        GetPrivateProfileStringW(L"Settings", L"verticalPlacement", L"",
                                 vertical, ARRAYSIZE(vertical), argv[1]);
        if (!*device || wcscmp(horizontal, L"center") ||
            wcscmp(vertical, L"top")) {
            return 2;
        }
        auto target = GetMonitorByInterfaceNameSubstr(device);
        RECT area{};
        if (!target || !GetMonitorWorkArea(target, &area)) {
            puts("Configured notification monitor unavailable");
            return 2;
        }
        g_settings.monitorInterfaceName = WindhawkUtils::StringSetting(device);
        g_settings.horizontalPlacement = HorizontalPlacement::center;
        g_settings.verticalPlacement = VerticalPlacement::top;
        int x = 10, y = 400, width = 320, height = 100;
        AdjustCoreWindowPos(&x, &y, &width, &height);
        puts("Notification placement on the configured monitor");
        return y != area.top || abs(2 * x + width - area.left - area.right) > 1;
    }
#endif
#if __has_include("local@ignore-focus-loss.wh.cpp")
    if (id == L"local@ignore-focus-loss") {
        auto window = CreateWindowW(L"STATIC", L"Sample", WS_POPUP, 0, 0, 1, 1,
                                    nullptr, nullptr, nullptr, nullptr);
        if (!window || GetForegroundWindow() == window) {
            return 2;
        }
        focus::pOriginalGetForegroundWindow = GetForegroundWindow;
        focus::setMainWindowThread(window);
        focus::g_enabledHooks = true;
        bool retained = focus::GetForegroundWindowHook() == window &&
                        focus::GetActiveWindowHook() == window &&
                        focus::GetFocusHook() == window;
        focus::g_enabledHooks = false;
        puts("Focus retention for an inactive window and normal deactivation");
        return !retained || focus::GetForegroundWindowHook() == window;
    }
#endif
#if __has_include("local@taskbar-thumbnails.wh.cpp")
    if (id == L"local@taskbar-thumbnails") {
        puts("Suppress hover and show the thumbnail on click");
        return !thumbnails::CheckHover();
    }
#endif
#if __has_include("local@win-d-per-monitor.wh.cpp")
    if (id == L"local@win-d-per-monitor") {
        return desktop::CheckShowDesktop();
    }
#endif
    return 2;
}
