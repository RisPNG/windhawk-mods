// ==WindhawkMod==
// @id              superf4
// @name            SuperF4
// @description     Force-close a program with Ctrl+Alt+F4 or select a window with Win+F4
// @version         1.0.0
// @author          Ris Peng
// @github          https://github.com/RisPNG
// @include         windhawk.exe
// @include         windhawk-mod.exe
// @include         windhawk-mod-elevated.exe
// @compilerOptions -lshell32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# SuperF4

Press left Ctrl+left Alt+F4 to terminate the program that owns the active window. Press left Win+F4, then click a window, to terminate its program. Escape or a right click cancels window selection.

The tray icon pauses or resumes the shortcuts on left click and starts window selection on middle click. Its menu also lets you pause or resume, select a window, or toggle the keyboard polling fallback. Changing the polling setting in Windhawk replaces the tray polling choice.

Force-closing a program discards its unsaved work. The excluded programs setting accepts comma-separated executable names and defaults to `explorer.exe`.

The mod inherits Windhawk's startup and permissions. On Windhawk 1.x, run Windhawk as administrator if you want to force-close programs running as administrator. Windhawk 2.x can provide an elevated tool host when available.

Based on the behavior of [Stefan Sundin's SuperF4](https://github.com/stefansundin/superf4).
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- timerCheck: false
  $name: Poll for Ctrl+Alt+F4
  $description: Also check the left Ctrl+left Alt+F4 shortcut every 50 ms.
- excludedPrograms: explorer.exe
  $name: Excluded programs
  $description: Enter executable names separated by commas. Matching is case-insensitive.
- showTrayIcon: true
  $name: Show tray icon
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr wchar_t kWindowClass[] = L"Windhawk.SuperF4";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kSettingsMessage = WM_APP + 2;
constexpr UINT kTerminateMessage = WM_APP + 3;
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT_PTR kReleaseTimer = 2;

HANDLE g_thread;
HANDLE g_stop;
std::atomic<HWND> g_window;
HHOOK g_keyboard;
HHOOK g_mouse;
UINT g_taskbarCreated;
bool g_selecting;
bool g_eatLeftUp;
bool g_eatRightUp;
bool g_fired;
bool g_ctrl;
bool g_alt;
bool g_win;
bool g_enabled = true;
bool g_timerCheck;
bool g_configuredTimerCheck;
bool g_showTray;
bool g_trayAdded;
HWND g_targetWindow;
DWORD g_targetPid;
std::vector<std::wstring> g_excludedPrograms;

void UpdateTray(HWND window) {
    NOTIFYICONDATAW icon{sizeof(icon)};
    icon.hWnd = window;
    icon.uID = 1;
    if (!g_showTray) {
        if (g_trayAdded) {
            Shell_NotifyIconW(NIM_DELETE, &icon);
            g_trayAdded = false;
        }
        return;
    }

    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = kTrayMessage;
    icon.hIcon = LoadIconW(nullptr, g_enabled ? IDI_ERROR : IDI_INFORMATION);
    wcscpy_s(icon.szTip, g_enabled ? L"SuperF4" : L"SuperF4 (Paused)");
    g_trayAdded = Shell_NotifyIconW(g_trayAdded ? NIM_MODIFY : NIM_ADD, &icon);
}

void UpdatePolling(HWND window) {
    if (g_enabled && g_timerCheck) {
        SetTimer(window, kPollTimer, 50, nullptr);
    } else {
        KillTimer(window, kPollTimer);
    }
}

void LoadSettings(HWND window) {
    g_configuredTimerCheck = Wh_GetIntSetting(L"timerCheck") != 0;
    int timerOverride = Wh_GetIntValue(L"timerCheckOverride", 0);
    if (timerOverride &&
        g_configuredTimerCheck != (Wh_GetIntValue(L"timerCheckSource", 0) != 0)) {
        Wh_SetIntValue(L"timerCheckOverride", 0);
        timerOverride = 0;
    }
    g_timerCheck = timerOverride ? timerOverride == 2 : g_configuredTimerCheck;
    g_showTray = Wh_GetIntSetting(L"showTrayIcon");
    g_excludedPrograms.clear();
    PCWSTR raw = Wh_GetStringSetting(L"excludedPrograms");
    std::wstring_view values(raw);
    for (size_t start = 0; start < values.size();) {
        size_t separator = values.find(L',', start);
        std::wstring_view name = values.substr(start, separator - start);
        size_t first = name.find_first_not_of(L" \t");
        if (first != std::wstring_view::npos) {
            g_excludedPrograms.emplace_back(
                name.substr(first, name.find_last_not_of(L" \t") - first + 1));
        }
        if (separator == std::wstring_view::npos) {
            break;
        }
        start = separator + 1;
    }
    Wh_FreeStringSetting(raw);

    UpdatePolling(window);
    UpdateTray(window);
}

void TerminateWindowProcess(HWND window, DWORD expectedPid) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || pid != expectedPid || pid == GetCurrentProcessId()) {
        return;
    }

    DWORD session = 0;
    DWORD targetSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) ||
        !ProcessIdToSessionId(pid, &targetSession) || session != targetSession) {
        return;
    }

    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE,
                    FALSE, pid);
    if (!process) {
        Wh_Log(L"Cannot open process %lu for termination (%lu)", pid,
               GetLastError());
        return;
    }

    wchar_t path[32768];
    DWORD length = ARRAYSIZE(path);
    BOOL critical = FALSE;
    if (QueryFullProcessImageNameW(process, 0, path, &length) &&
        IsProcessCritical(process, &critical) && !critical) {
        PCWSTR name = wcsrchr(path, L'\\');
        name = name ? name + 1 : path;
        bool excluded = false;
        for (const auto& program : g_excludedPrograms) {
            if (CompareStringOrdinal(name, -1, program.c_str(), -1, TRUE) ==
                CSTR_EQUAL) {
                excluded = true;
                break;
            }
        }
        if (!excluded && !TerminateProcess(process, 1)) {
            Wh_Log(L"Cannot terminate %s (%lu)", name, GetLastError());
        }
    }
    CloseHandle(process);
}

void QueueTermination(HWND target) {
    if (g_fired || !target || g_targetWindow) {
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(target, &pid);
    if (pid && PostMessageW(g_window.load(), kTerminateMessage, 0, 0)) {
        g_targetWindow = target;
        g_targetPid = pid;
        g_fired = true;
    }
}

void ClosePicker(HWND window) {
    g_selecting = false;
    ShowWindow(window, SW_HIDE);
    if (g_eatLeftUp || g_eatRightUp) {
        SetTimer(window, kReleaseTimer, 1000, nullptr);
    } else if (g_mouse) {
        KillTimer(window, kReleaseTimer);
        UnhookWindowsHookEx(g_mouse);
        g_mouse = nullptr;
    }
}

LRESULT CALLBACK MouseHook(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION) {
        HWND window = g_window.load();
        if (message == WM_LBUTTONDOWN && g_selecting) {
            g_eatLeftUp = true;
            ClosePicker(window);
            POINT point = reinterpret_cast<MSLLHOOKSTRUCT*>(data)->pt;
            HWND target = GetAncestor(WindowFromPoint(point), GA_ROOT);
            g_fired = false;
            QueueTermination(target);
            return 1;
        }
        if (message == WM_RBUTTONDOWN && g_selecting) {
            g_eatRightUp = true;
            ClosePicker(window);
            return 1;
        }
        if ((message == WM_LBUTTONUP && g_eatLeftUp) ||
            (message == WM_RBUTTONUP && g_eatRightUp)) {
            g_eatLeftUp = g_eatRightUp = false;
            ClosePicker(window);
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

void OpenPicker(HWND window) {
    if (g_mouse) {
        return;
    }

    g_mouse = SetWindowsHookExW(WH_MOUSE_LL, MouseHook,
                               GetModuleHandleW(nullptr), 0);
    if (!g_mouse) {
        Wh_Log(L"Cannot start window selection (%lu)", GetLastError());
        return;
    }

    g_selecting = true;
    SetWindowPos(window, HWND_TOPMOST, GetSystemMetrics(SM_XVIRTUALSCREEN),
                 GetSystemMetrics(SM_YVIRTUALSCREEN),
                 GetSystemMetrics(SM_CXVIRTUALSCREEN),
                 GetSystemMetrics(SM_CYVIRTUALSCREEN),
                 SWP_SHOWWINDOW | SWP_NOACTIVATE);
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM message, LPARAM data) {
    if (code != HC_ACTION) {
        return CallNextHookEx(nullptr, code, message, data);
    }

    DWORD key = reinterpret_cast<KBDLLHOOKSTRUCT*>(data)->vkCode;
    bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    if (down && key == VK_ESCAPE && g_selecting) {
        ClosePicker(g_window.load());
        return 1;
    }
    if (!g_enabled) {
        return CallNextHookEx(nullptr, code, message, data);
    }

    if (!down) {
        g_fired = false;
    }
    switch (key) {
        case VK_LCONTROL:
            g_ctrl = down;
            break;
        case VK_LMENU:
            g_alt = down;
            break;
        case VK_LWIN:
            g_win = down;
            break;
        case VK_F4:
            if (down && g_ctrl && g_alt &&
                (GetAsyncKeyState(VK_LCONTROL) & 0x8000) &&
                (GetAsyncKeyState(VK_LMENU) & 0x8000)) {
                if (HWND target = GetForegroundWindow()) {
                    QueueTermination(target);
                    return 1;
                }
            } else if (down && g_win && !g_ctrl &&
                       (GetAsyncKeyState(VK_LWIN) & 0x8000) &&
                       !(GetAsyncKeyState(VK_LCONTROL) & 0x8000)) {
                OpenPicker(g_window.load());
                return 1;
            }
            break;
    }
    return CallNextHookEx(nullptr, code, message, data);
}

void SetEnabled(HWND window, bool enabled) {
    if (!enabled) {
        g_ctrl = g_alt = g_win = g_fired = false;
        g_targetWindow = nullptr;
        ClosePicker(window);
    }
    g_enabled = enabled && g_keyboard;
    UpdatePolling(window);
    UpdateTray(window);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam,
                            LPARAM lParam) {
    if (message == g_taskbarCreated) {
        g_trayAdded = false;
        UpdateTray(window);
        return 0;
    }

    switch (message) {
        case kSettingsMessage:
            LoadSettings(window);
            return 0;
        case kTerminateMessage:
            if (g_targetWindow && WaitForSingleObject(g_stop, 0) == WAIT_TIMEOUT) {
                TerminateWindowProcess(g_targetWindow, g_targetPid);
                g_targetWindow = nullptr;
            }
            return 0;
        case kTrayMessage:
            if (lParam == WM_LBUTTONDOWN) {
                SetEnabled(window, !g_enabled);
            } else if (lParam == WM_MBUTTONDOWN) {
                OpenPicker(window);
            } else if (lParam == WM_RBUTTONUP) {
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, 1,
                            g_enabled ? L"Pause shortcuts" : L"Resume shortcuts");
                AppendMenuW(menu, MF_STRING, 2, L"Select a window");
                AppendMenuW(menu, MF_STRING | (g_timerCheck ? MF_CHECKED : 0),
                            3, L"Poll for Ctrl+Alt+F4");
                POINT point;
                GetCursorPos(&point);
                SetForegroundWindow(window);
                UINT selected = TrackPopupMenu(menu, TPM_BOTTOMALIGN |
                    TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                    point.x, point.y, 0, window, nullptr);
                DestroyMenu(menu);
                PostMessageW(window, WM_NULL, 0, 0);
                if (selected == 1) {
                    SetEnabled(window, !g_enabled);
                } else if (selected == 2) {
                    OpenPicker(window);
                } else if (selected == 3) {
                    g_timerCheck = !g_timerCheck;
                    Wh_SetIntValue(L"timerCheckSource", g_configuredTimerCheck);
                    Wh_SetIntValue(L"timerCheckOverride", g_timerCheck ? 2 : 1);
                    UpdatePolling(window);
                }
            }
            return 0;
        case WM_TIMER:
            if (wParam == kPollTimer && g_enabled && g_timerCheck) {
                if ((GetAsyncKeyState(VK_LCONTROL) & 0x8000) &&
                    (GetAsyncKeyState(VK_LMENU) & 0x8000) &&
                    (GetAsyncKeyState(VK_F4) & 0x8000)) {
                    QueueTermination(GetForegroundWindow());
                } else {
                    g_fired = false;
                }
            } else if (wParam == kReleaseTimer) {
                g_eatLeftUp = g_eatRightUp = false;
                ClosePicker(window);
            }
            return 0;
        case WM_NCHITTEST:
            return HTCLIENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_LBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_RBUTTONDOWN:
            ClosePicker(window);
            return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

DWORD WINAPI RunSuperF4(void*) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    if (!RegisterClassW(&wc)) {
        return 1;
    }

    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED |
                                      WS_EX_NOACTIVATE,
                                  kWindowClass, L"SuperF4", WS_POPUP, 0, 0,
                                  0, 0, nullptr, nullptr, instance, nullptr);
    if (!window) {
        UnregisterClassW(kWindowClass, instance);
        return 1;
    }

    g_window.store(window);
    SetLayeredWindowAttributes(window, 0, 1, LWA_ALPHA);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, instance, 0);
    if (!g_keyboard) {
        Wh_Log(L"Cannot watch SuperF4 shortcuts (%lu)", GetLastError());
    }
    SetEnabled(window, true);
    LoadSettings(window);

    while (MsgWaitForMultipleObjects(1, &g_stop, FALSE, INFINITE,
                                     QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    SetEnabled(window, false);
    if (g_keyboard) {
        UnhookWindowsHookEx(g_keyboard);
    }
    if (g_mouse) {
        UnhookWindowsHookEx(g_mouse);
        g_mouse = nullptr;
    }
    g_showTray = false;
    UpdateTray(window);
    g_window.store(nullptr);
    DestroyWindow(window);
    UnregisterClassW(kWindowClass, instance);
    return 0;
}

}  // namespace

BOOL WhTool_ModInit() {
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) {
        return FALSE;
    }
    g_thread = CreateThread(nullptr, 0, RunSuperF4, nullptr, 0, nullptr);
    if (!g_thread) {
        CloseHandle(g_stop);
        return FALSE;
    }
    return TRUE;
}

void WhTool_ModSettingsChanged() {
    if (HWND window = g_window.load()) {
        PostMessageW(window, kSettingsMessage, 0, 0);
    }
}

void WhTool_ModUninit() {
    if (HWND window = g_window.load()) {
        PostMessageW(window, WM_CANCELMODE, 0, 0);
    }
    SetEvent(g_stop);
    WaitForSingleObject(g_thread, INFINITE);
    CloseHandle(g_thread);
    CloseHandle(g_stop);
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
