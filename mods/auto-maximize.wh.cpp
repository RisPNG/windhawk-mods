// ==WindhawkMod==
// @id              auto-maximize
// @name            Auto Maximize
// @description     Maximize large foreground windows and center them at a smaller size when restored
// @version         1.0
// @author          Ris Peng
// @github          https://github.com/RisPNG
// @include         windhawk.exe
// @include         windhawk-mod.exe
// @include         windhawk-mod-uiaccess.exe
// @compilerOptions -lshell32 -luser32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Auto Maximize

When the active window takes up at least 90% of both the width and height of its monitor's work area, it maximizes automatically. If you restore a maximized window and its saved dimensions still take up at least 90% of either dimension, the mod centers it at 70% of the work area's width and height. Each window's maximize and restore state is tracked independently.

You can change the 90% threshold and 70% restored size in the mod's settings. The desktop, taskbars, hidden or disabled windows, and windows without standard resize and maximize controls are skipped.

Windhawk can manage elevated windows when it runs the mod with UIAccess or elevated privileges. In Windhawk 1.7.3 portable mode, run Windhawk as administrator if you want the mod to manage elevated windows.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- maximizeThreshold: 90
  $name: Maximize threshold (%)
  $description: The percentage of the monitor's work area that the window must cover in both dimensions to maximize. When restoring, meeting this threshold in either dimension triggers resizing.
- restoredSize: 70
  $name: Restored size (%)
  $description: Resize an oversized restored window to this percentage of the monitor's work area in each dimension, then center it on that monitor.
*/
// ==/WindhawkModSettings==

#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <unordered_map>

namespace {

constexpr DWORD kPollIntervalMs = 100;
constexpr DWORD kMaximizeCheckMs = 50;
constexpr ULONGLONG kActionCooldownMs = 500;
constexpr ULONGLONG kRejectedMaximizeCooldownMs = 2000;

struct Settings {
    int maximizeThreshold;
    int restoredSize;
};

struct WindowState {
    bool wasMaximized = false;
    ULONGLONG suppressUntil = 0;
};

std::atomic<Settings> g_settings;
HANDLE g_stopEvent;
HANDLE g_workerThread;

void ProcessForegroundWindow(std::unordered_map<HWND, WindowState>& windows,
                             HWND& lastWindow) {
    HWND window = GetForegroundWindow();
    if (!window) {
        return;
    }

    const bool foregroundChanged = window != lastWindow;
    lastWindow = window;

    WCHAR windowClass[256]{};
    GetClassNameW(window, windowClass, ARRAYSIZE(windowClass));
    LONG style = GetWindowLongW(window, GWL_STYLE);
    constexpr LONG kRequiredStyles = WS_THICKFRAME | WS_MAXIMIZEBOX;
    if (!IsWindowVisible(window) || (style & (WS_CHILD | WS_DISABLED)) ||
        (style & kRequiredStyles) != kRequiredStyles ||
        _wcsicmp(windowClass, L"Progman") == 0 ||
        _wcsicmp(windowClass, L"WorkerW") == 0 ||
        _wcsicmp(windowClass, L"Shell_TrayWnd") == 0 ||
        _wcsicmp(windowClass, L"Shell_SecondaryTrayWnd") == 0) {
        if (foregroundChanged) {
            Wh_Log(L"Skipped hwnd=%p class=%s", window, windowClass);
        }
        return;
    }

    WindowState& state = windows[window];
    if (GetTickCount64() < state.suppressUntil) {
        return;
    }

    if (IsZoomed(window)) {
        state.wasMaximized = true;
        return;
    }

    RECT bounds;
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetWindowRect(window, &bounds) || bounds.right <= bounds.left ||
        bounds.bottom <= bounds.top ||
        !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST),
                         &monitor)) {
        return;
    }

    const RECT& work = monitor.rcWork;
    int workWidth = work.right - work.left;
    int workHeight = work.bottom - work.top;
    if (workWidth <= 0 || workHeight <= 0) {
        return;
    }

    const Settings settings = g_settings.load();
    double threshold = settings.maximizeThreshold / 100.0;
    double widthCoverage = static_cast<double>(bounds.right - bounds.left) /
                           workWidth;
    double heightCoverage = static_cast<double>(bounds.bottom - bounds.top) /
                            workHeight;
    if (foregroundChanged) {
        Wh_Log(L"Eligible hwnd=%p class=%s coverage=%.1f%% x %.1f%%", window,
               windowClass, widthCoverage * 100, heightCoverage * 100);
    }

    if (state.wasMaximized) {
        state.wasMaximized = false;
        if (widthCoverage >= threshold || heightCoverage >= threshold) {
            double scale = settings.restoredSize / 100.0;
            int width = static_cast<int>(std::nearbyint(workWidth * scale));
            int height = static_cast<int>(std::nearbyint(workHeight * scale));
            int x = work.left + (workWidth - width) / 2;
            int y = work.top + (workHeight - height) / 2;

            Wh_Log(L"Centering oversized restored window at %d%%",
                   settings.restoredSize);
            state.suppressUntil = GetTickCount64() + kActionCooldownMs;
            if (!SetWindowPos(window, nullptr, x, y, width, height,
                              SWP_NOZORDER | SWP_NOACTIVATE |
                                  SWP_ASYNCWINDOWPOS)) {
                Wh_Log(L"Resize was rejected (error %lu)", GetLastError());
            }
        }
        return;
    }

    if (widthCoverage >= threshold && heightCoverage >= threshold) {
        Wh_Log(L"Maximizing window");
        ShowWindowAsync(window, SW_MAXIMIZE);
        if (WaitForSingleObject(g_stopEvent, kMaximizeCheckMs) != WAIT_TIMEOUT) {
            return;
        }

        state.wasMaximized = IsZoomed(window);
        state.suppressUntil = GetTickCount64() + (state.wasMaximized
                                                    ? kActionCooldownMs
                                                    : kRejectedMaximizeCooldownMs);
        if (!state.wasMaximized) {
            Wh_Log(L"Window did not maximize");
        }
    }
}

DWORD WINAPI WorkerThreadProc(void*) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);

    std::unordered_map<HWND, WindowState> windows;
    HWND lastWindow = nullptr;
    do {
        ProcessForegroundWindow(windows, lastWindow);
        if (windows.size() >= 64) {
            std::erase_if(windows, [](const auto& entry) {
                return !IsWindow(entry.first);
            });
        }
    } while (WaitForSingleObject(g_stopEvent, kPollIntervalMs) == WAIT_TIMEOUT);
    return 0;
}

}  // namespace

void WhTool_ModSettingsChanged() {
    g_settings.store(
        {std::clamp(Wh_GetIntSetting(L"maximizeThreshold"), 1, 100),
         std::clamp(Wh_GetIntSetting(L"restoredSize"), 1, 100)});
}

BOOL WhTool_ModInit() {
    WhTool_ModSettingsChanged();

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent) {
        Wh_Log(L"CreateEvent failed (error %lu)", GetLastError());
        return FALSE;
    }

    g_workerThread = CreateThread(nullptr, 0, WorkerThreadProc, nullptr, 0,
                                  nullptr);
    if (!g_workerThread) {
        Wh_Log(L"CreateThread failed (error %lu)", GetLastError());
        CloseHandle(g_stopEvent);
        return FALSE;
    }

    return TRUE;
}

void WhTool_ModUninit() {
    SetEvent(g_stopEvent);
    WaitForSingleObject(g_workerThread, INFINITE);
    CloseHandle(g_workerThread);
    CloseHandle(g_stopEvent);
}

////////////////////////////////////////////////////////////////////////////////
// Windhawk tool mod implementation for mods which don't need to inject to other
// processes or hook other functions. Context:
// https://github.com/ramensoftware/windhawk/wiki/Mods-as-tools:-Running-mods-in-a-dedicated-process
//
// The mod will load and run in a dedicated windhawk.exe process.
//
// Paste the code below as part of the mod code, and use these callbacks:
// * WhTool_ModInit
// * WhTool_ModSettingsChanged
// * WhTool_ModUninit
//
// Currently, other callbacks are not supported.

bool g_isToolModProcessLauncher;
HANDLE g_toolModProcessMutex;

void WINAPI EntryPoint_Hook() {
    Wh_Log(L">");
    ExitThread(0);
}

BOOL Wh_ModInit() {
    DWORD sessionId;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) &&
        sessionId == 0) {
        return FALSE;
    }

    bool isExcluded = false;
    bool isToolModProcess = false;
    bool isCurrentToolModProcess = false;
    int argc;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLine(), &argc);
    if (!argv) {
        Wh_Log(L"CommandLineToArgvW failed");
        return FALSE;
    }

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"-service") == 0 ||
            wcscmp(argv[i], L"-service-start") == 0 ||
            wcscmp(argv[i], L"-service-stop") == 0) {
            isExcluded = true;
            break;
        }
    }

    for (int i = 1; i < argc - 1; i++) {
        if (wcscmp(argv[i], L"-tool-mod") == 0) {
            isToolModProcess = true;
            if (wcscmp(argv[i + 1], WH_MOD_ID) == 0) {
                isCurrentToolModProcess = true;
            }
            break;
        }
    }

    LocalFree(argv);

    if (isExcluded) {
        return FALSE;
    }

    if (isCurrentToolModProcess) {
        g_toolModProcessMutex =
            CreateMutex(nullptr, TRUE, L"windhawk-tool-mod_" WH_MOD_ID);
        if (!g_toolModProcessMutex) {
            Wh_Log(L"CreateMutex failed");
            ExitProcess(1);
        }

        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            Wh_Log(L"Tool mod already running (%s)", WH_MOD_ID);
            ExitProcess(1);
        }

        if (!WhTool_ModInit()) {
            ExitProcess(1);
        }

        IMAGE_DOS_HEADER* dosHeader =
            (IMAGE_DOS_HEADER*)GetModuleHandle(nullptr);
        IMAGE_NT_HEADERS* ntHeaders =
            (IMAGE_NT_HEADERS*)((BYTE*)dosHeader + dosHeader->e_lfanew);

        DWORD entryPointRVA = ntHeaders->OptionalHeader.AddressOfEntryPoint;
        void* entryPoint = (BYTE*)dosHeader + entryPointRVA;

        Wh_SetFunctionHook(entryPoint, (void*)EntryPoint_Hook, nullptr);
        return TRUE;
    }

    if (isToolModProcess) {
        return FALSE;
    }

    g_isToolModProcessLauncher = true;
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_isToolModProcessLauncher) {
        return;
    }

    WCHAR currentProcessPath[MAX_PATH];
    switch (GetModuleFileName(nullptr, currentProcessPath,
                              ARRAYSIZE(currentProcessPath))) {
        case 0:
        case ARRAYSIZE(currentProcessPath):
            Wh_Log(L"GetModuleFileName failed");
            return;
    }

    WCHAR
    commandLine[MAX_PATH + 2 +
                (sizeof(L" -tool-mod \"" WH_MOD_ID "\"") / sizeof(WCHAR)) - 1];
    swprintf_s(commandLine, L"\"%s\" -tool-mod \"%s\"", currentProcessPath,
               WH_MOD_ID);

    HMODULE kernelModule = GetModuleHandle(L"kernelbase.dll");
    if (!kernelModule) {
        kernelModule = GetModuleHandle(L"kernel32.dll");
        if (!kernelModule) {
            Wh_Log(L"No kernelbase.dll/kernel32.dll");
            return;
        }
    }

    using CreateProcessInternalW_t = BOOL(WINAPI*)(
        HANDLE hUserToken, LPCWSTR lpApplicationName, LPWSTR lpCommandLine,
        LPSECURITY_ATTRIBUTES lpProcessAttributes,
        LPSECURITY_ATTRIBUTES lpThreadAttributes, WINBOOL bInheritHandles,
        DWORD dwCreationFlags, LPVOID lpEnvironment, LPCWSTR lpCurrentDirectory,
        LPSTARTUPINFOW lpStartupInfo,
        LPPROCESS_INFORMATION lpProcessInformation,
        PHANDLE hRestrictedUserToken);
    CreateProcessInternalW_t pCreateProcessInternalW =
        (CreateProcessInternalW_t)GetProcAddress(kernelModule,
                                                 "CreateProcessInternalW");
    if (!pCreateProcessInternalW) {
        Wh_Log(L"No CreateProcessInternalW");
        return;
    }

    STARTUPINFO si{
        .cb = sizeof(STARTUPINFO),
        .dwFlags = STARTF_FORCEOFFFEEDBACK,
    };
    PROCESS_INFORMATION pi;
    if (!pCreateProcessInternalW(nullptr, currentProcessPath, commandLine,
                                 nullptr, nullptr, FALSE, NORMAL_PRIORITY_CLASS,
                                 nullptr, nullptr, &si, &pi, nullptr)) {
        Wh_Log(L"CreateProcess failed");
        return;
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

void Wh_ModSettingsChanged() {
    if (g_isToolModProcessLauncher) {
        return;
    }

    WhTool_ModSettingsChanged();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) {
        return;
    }

    WhTool_ModUninit();
    ExitProcess(0);
}
