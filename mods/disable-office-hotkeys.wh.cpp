// ==WindhawkMod==
// @id              disable-office-hotkeys
// @name            Disable Office Hotkeys
// @description     Disables the office hotkeys (Ctrl+Shift+Alt+Win combinations) in Windows
// @version         1.0.0
// @author          ItsProfessional
// @github          https://github.com/ItsProfessional
// @include         explorer.exe
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Disable Office Hotkeys
This mod disables the office hotkeys (Ctrl+Shift+Alt+Win combinations) in Windows.
*/
// ==/WindhawkModReadme==

#include <atomic>
#include <windhawk_utils.h>

decltype(&RegisterHotKey) pOriginalRegisterHotKey;
HHOOK g_messageHook;
std::atomic<int> g_hookCalls;

bool IsOfficeHotkey(UINT modifiers, UINT vk)
{
    if ((modifiers & ~MOD_NOREPEAT) != (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN))
        return false;

    constexpr UINT keys[] = { 0, 'W', 'T', 'Y', 'O', 'P', 'D', 'L', 'X', 'N', VK_SPACE };
    return std::ranges::contains(keys, vk);
}

extern "C" BOOL WINAPI RegisterHotKeyHook(HWND hWnd, int id, UINT fsModifiers, UINT vk)
{
    if (IsOfficeHotkey(fsModifiers, vk))
    {
        SetLastError(ERROR_HOTKEY_ALREADY_REGISTERED);
        return FALSE;
    }

    return pOriginalRegisterHotKey(hWnd, id, fsModifiers, vk);
}

extern "C" LRESULT CALLBACK GetMessageProc(int code, WPARAM wParam, LPARAM lParam)
{
    g_hookCalls++;
    auto* msg = reinterpret_cast<MSG*>(lParam);
    if (code == HC_ACTION && wParam == PM_REMOVE && msg->message == WM_HOTKEY &&
        IsOfficeHotkey(LOWORD(msg->lParam), HIWORD(msg->lParam)))
    {
        msg->message = WM_NULL;
    }

    LRESULT result = CallNextHookEx(nullptr, code, wParam, lParam);
    g_hookCalls--;
    return result;
}

BOOL Wh_ModInit()
{
    if (!WindhawkUtils::SetFunctionHook(RegisterHotKey, RegisterHotKeyHook, &pOriginalRegisterHotKey))
        return FALSE;

    HWND window = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD processId = 0;
    DWORD threadId = GetWindowThreadProcessId(window, &processId);
    if (processId == GetCurrentProcessId() && threadId)
    {
        g_messageHook = SetWindowsHookExW(WH_GETMESSAGE, GetMessageProc, nullptr, threadId);
        if (!g_messageHook)
            return FALSE;
    }

    return TRUE;
}

void Wh_ModUninit()
{
    if (g_messageHook)
    {
        UnhookWindowsHookEx(g_messageHook);
        while (g_hookCalls > 0)
            Sleep(1);
    }
}
