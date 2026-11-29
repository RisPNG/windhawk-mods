// ==WindhawkMod==
// @id              explorer-tab-utility
// @name            Explorer Tab Utility
// @description     Opens Explorer windows as tabs and adds customizable shortcuts to manage them
// @version         1.0.0
// @author          Ris Peng
// @github          https://github.com/RisPNG
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lole32 -loleaut32 -loleacc -lshell32 -lshlwapi -luuid -lcomctl32 -lgdi32
// ==/WindhawkMod==

// clang-format off
// ==WindhawkModReadme==
/*
# Explorer Tab Utility

Open folders as tabs in Windows 11 File Explorer. If the same location is already open, the mod switches to its tab. Hold Ctrl+Shift while opening a folder to keep it in a separate window.

| Shortcut | Where it works | Action |
| --- | --- | --- |
| Win+E | Anywhere | Open or switch to Explorer's default location |
| Ctrl+D | File Explorer | Duplicate the active tab and keep its selection |
| Ctrl+Shift+T | File Explorer | Reopen the most recently closed location |

Edit or add shortcuts in Windhawk. A shortcut can open a path in a tab or window, work globally or only in Explorer, and pass the keystroke through to the active app. Mouse shortcuts can include keyboard modifiers and require a double-click. Use Ctrl, Shift, Alt, Win, letters, digits, function keys, or virtual-key codes such as `0xBA`. Mouse buttons are LeftClick, RightClick, MiddleClick, X1, and X2.

Open paths can be folders, files, programs, URLs, or Shell folder identifiers. Environment variables such as `%USERPROFILE%` are expanded. Leave a path empty to use Explorer's default location.

The tab search shortcut opens a searchable list of current and recently closed tabs. Use the arrow keys or Tab to move through the list. Press Enter to open or switch to the selected location. Hold Shift to open a separate window or Ctrl to duplicate the location.

The tray icon gives quick access to the tab search and the keyboard, mouse, window routing, and tab reuse switches. Windhawk manages installation, updates, and activation. Stop the standalone Explorer Tab Utility and disable other mods that intercept the same shortcuts or route new Explorer windows before enabling this mod.

Based on the behavior of [Explorer Tab Utility 2.5.0](https://github.com/w4po/ExplorerTabUtility/tree/v2.5.0) by w4po.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- keyboardHook: true
  $name: Keyboard shortcuts
- mouseHook: false
  $name: Mouse shortcuts
- windowHook: true
  $name: Open new windows as tabs
- reuseTabs: true
  $name: Reuse open tabs for matching locations
- saveClosedHistory: true
  $name: Save closed tab history
- restorePreviousWindows: false
  $name: Offer to restore previous tabs
- preserveTheme: true
  $name: Preserve custom Explorer themes
  $description: Move new windows off-screen during routing to avoid changing their transparency.
- hideTrayIcon: false
  $name: Hide tray icon
- shortcuts:
  - - name: Home
      $name: Name
    - keys: Win+E
      $name: Keys or mouse button
    - scope: global
      $name: Scope
      $options:
      - global: Anywhere
      - explorer: File Explorer
    - action: open
      $name: Action
      $options:
      - open: Open location
      - duplicate: Duplicate active tab
      - reopen: Reopen closed tab
      - search: Search tabs
      - back: Navigate back
      - forward: Navigate forward
      - up: Navigate up
      - target: Set target window
      - toggleWindowHook: Toggle window routing
      - toggleReuse: Toggle tab reuse
      - toggleVisibility: Show or hide controls
      - detach: Detach active tab
      - snapLeft: Snap left
      - snapRight: Snap right
      - snapUp: Snap up
      - snapDown: Snap down
    - path: ""
      $name: Location to open
    - enabled: true
      $name: Enabled
    - handled: true
      $name: Consume keyboard shortcut
    - asTab: true
      $name: Open as tab
    - doubleClick: false
      $name: Require double-click for mouse shortcuts
    - delay: 0
      $name: Open or snap delay (ms)
  - - name: Duplicate
    - keys: Ctrl+D
    - scope: explorer
    - action: duplicate
    - path: ""
    - enabled: true
    - handled: true
    - asTab: true
    - doubleClick: false
    - delay: 0
  - - name: ReopenClosed
    - keys: Ctrl+Shift+T
    - scope: explorer
    - action: reopen
    - path: ""
    - enabled: true
    - handled: true
    - asTab: true
    - doubleClick: false
    - delay: 0
  $name: Shortcuts
*/
// ==/WindhawkModSettings==
// clang-format on

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <exdisp.h>
#include <exdispid.h>
#include <oleacc.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <windhawk_api.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kNewTab = 0xA21B;
constexpr UINT kCloseTab = 0xA021;
constexpr UINT kSelectTab = 0xA221;
constexpr UINT kWork = WM_APP + 1;
constexpr UINT kSettingsChanged = WM_APP + 2;
constexpr UINT kTray = WM_APP + 3;
constexpr UINT kEndInteraction = WM_APP + 4;
constexpr UINT kShellRegistered = WM_APP + 5;
constexpr UINT kTabChanged = WM_APP + 6;
constexpr ULONG_PTR kInputMarker = 0x45545531;
constexpr UINT_PTR kTimer = 1;
constexpr wchar_t kWorkerClass[] = L"Windhawk.ExplorerTabUtility";
constexpr wchar_t kSearchClass[] = L"Windhawk.ExplorerTabUtility.Search";
constexpr wchar_t kControlsClass[] = L"Windhawk.ExplorerTabUtility.Controls";
constexpr wchar_t kTabClass[] = L"ShellTabWindowClass";
constexpr wchar_t kControlPanel[] = L"::{26EE0668-A00A-44D7-9371-BEB064C98683}";

enum class Action {
    Open,
    Duplicate,
    Reopen,
    Search,
    Back,
    Forward,
    Up,
    Target,
    ToggleWindowHook,
    ToggleReuse,
    ToggleVisibility,
    Detach,
    SnapLeft,
    SnapRight,
    SnapUp,
    SnapDown,
};

constexpr std::pair<std::wstring_view, Action> kActions[] = {
    {L"open", Action::Open},
    {L"duplicate", Action::Duplicate},
    {L"reopen", Action::Reopen},
    {L"search", Action::Search},
    {L"back", Action::Back},
    {L"forward", Action::Forward},
    {L"up", Action::Up},
    {L"target", Action::Target},
    {L"toggleWindowHook", Action::ToggleWindowHook},
    {L"toggleReuse", Action::ToggleReuse},
    {L"toggleVisibility", Action::ToggleVisibility},
    {L"detach", Action::Detach},
    {L"snapLeft", Action::SnapLeft},
    {L"snapRight", Action::SnapRight},
    {L"snapUp", Action::SnapUp},
    {L"snapDown", Action::SnapDown},
};

using Keys = std::array<bool, 256>;

struct Shortcut {
    std::wstring name;
    std::wstring label;
    std::wstring storageKey;
    Keys keys{};
    int mouseButton = 0;
    Action action = Action::Open;
    std::wstring path;
    bool explorer = false;
    bool enabledByDefault = false;
    bool enabled = false;
    bool handled = false;
    bool asTab = false;
    bool doubleClick = false;
    unsigned delay = 0;
};

struct Settings {
    bool keyboardHook;
    bool mouseHook;
    bool windowHook;
    bool reuseTabs;
    bool saveClosedHistory;
    bool restorePreviousWindows;
    bool preserveTheme;
    bool hideTrayIcon;
    std::vector<Shortcut> shortcuts;
};

struct Command {
    Shortcut shortcut;
    HWND frame = nullptr;
    bool mouse = false;
    POINT point{};
    ULONGLONG due = 0;
};

std::shared_ptr<const Settings> g_settings;
std::mutex g_settingsMutex;
std::atomic<HWND> g_workerWindow;
std::atomic<DWORD> g_inputThreadId;
std::atomic<bool> g_keyboardHook;
std::atomic<bool> g_mouseHook;
HANDLE g_stop;
HANDLE g_workerThread;
std::mutex g_commandMutex;
std::deque<Command> g_commands;

Keys g_pressedKeys;
Keys g_swallowedKeys;
int g_lastMouseButton;
ULONGLONG g_lastMouseClick;

int ParseKey(std::wstring key) {
    size_t begin = key.find_first_not_of(L" \t");
    if (begin == std::wstring::npos) {
        return 0;
    }
    key = key.substr(begin, key.find_last_not_of(L" \t") - begin + 1);
    for (wchar_t& ch : key) {
        ch = towupper(ch);
    }
    if (key.size() == 1 &&
        ((key[0] >= L'A' && key[0] <= L'Z') ||
         (key[0] >= L'0' && key[0] <= L'9'))) {
        return key[0];
    }
    constexpr std::pair<std::wstring_view, int> namedKeys[] = {
        {L"CTRL", VK_CONTROL}, {L"CONTROL", VK_CONTROL}, {L"SHIFT", VK_SHIFT},
        {L"ALT", VK_MENU}, {L"WIN", VK_LWIN}, {L"LEFTCLICK", VK_LBUTTON},
        {L"RIGHTCLICK", VK_RBUTTON}, {L"MIDDLECLICK", VK_MBUTTON},
        {L"X1", VK_XBUTTON1}, {L"X2", VK_XBUTTON2}, {L"LEFT", VK_LEFT},
        {L"RIGHT", VK_RIGHT}, {L"UP", VK_UP}, {L"DOWN", VK_DOWN},
        {L"ESC", VK_ESCAPE}, {L"ESCAPE", VK_ESCAPE}, {L"ENTER", VK_RETURN},
        {L"RETURN", VK_RETURN}, {L"SPACE", VK_SPACE}, {L"TAB", VK_TAB},
        {L"BACKSPACE", VK_BACK}, {L"DELETE", VK_DELETE}, {L"INSERT", VK_INSERT},
        {L"HOME", VK_HOME}, {L"END", VK_END}, {L"PAGEUP", VK_PRIOR},
        {L"PAGEDOWN", VK_NEXT}, {L"CAPSLOCK", VK_CAPITAL},
        {L"NUMLOCK", VK_NUMLOCK}, {L"SCROLLLOCK", VK_SCROLL},
    };
    for (const auto& [name, vk] : namedKeys) {
        if (key == name) {
            return vk;
        }
    }
    wchar_t* end = nullptr;
    if (key.starts_with(L"0X") && key.size() > 2) {
        unsigned long value = wcstoul(key.c_str() + 2, &end, 16);
        return !*end && value < 256 ? static_cast<int>(value) : 0;
    }
    if (key[0] == L'F' && key.size() > 1) {
        long value = wcstol(key.c_str() + 1, &end, 10);
        if (!*end && value >= 1 && value <= 24) {
            return VK_F1 + static_cast<int>(value) - 1;
        }
    }
    return 0;
}

void LoadSettings() {
    std::lock_guard lock(g_settingsMutex);
    auto settings = std::make_shared<Settings>();
    settings->keyboardHook = Wh_GetIntSetting(L"keyboardHook");
    settings->mouseHook = Wh_GetIntSetting(L"mouseHook");
    settings->windowHook = Wh_GetIntSetting(L"windowHook");
    settings->reuseTabs = Wh_GetIntSetting(L"reuseTabs");
    settings->saveClosedHistory = Wh_GetIntSetting(L"saveClosedHistory");
    settings->restorePreviousWindows = Wh_GetIntSetting(L"restorePreviousWindows");
    settings->preserveTheme = Wh_GetIntSetting(L"preserveTheme");
    settings->hideTrayIcon = Wh_GetIntSetting(L"hideTrayIcon");
    for (int i = 0;; i++) {
        PCWSTR action = Wh_GetStringSetting(L"shortcuts[%d].action", i);
        if (!*action) {
            Wh_FreeStringSetting(action);
            break;
        }
        auto found = std::ranges::find_if(kActions, [action](const auto& entry) {
            return entry.first == action;
        });
        Wh_FreeStringSetting(action);
        if (found == std::end(kActions)) {
            continue;
        }
        PCWSTR keys = Wh_GetStringSetting(L"shortcuts[%d].keys", i);
        Shortcut shortcut;
        shortcut.label = keys;
        Wh_FreeStringSetting(keys);
        if (shortcut.label.empty()) {
            continue;
        }

        std::wistringstream chord(shortcut.label);
        std::wstring token;
        bool valid = true;
        while (std::getline(chord, token, L'+')) {
            int key = ParseKey(std::move(token));
            if (!key) {
                valid = false;
                break;
            }
            if (key <= VK_XBUTTON2 && key != VK_CANCEL) {
                shortcut.mouseButton = key;
            }
            shortcut.keys[key] = true;
        }
        if (!valid) {
            Wh_Log(L"Unrecognized shortcut: %s", shortcut.label.c_str());
            continue;
        }

        PCWSTR scope = Wh_GetStringSetting(L"shortcuts[%d].scope", i);
        shortcut.explorer = wcscmp(scope, L"explorer") == 0;
        Wh_FreeStringSetting(scope);
        shortcut.action = found->second;
        PCWSTR name = Wh_GetStringSetting(L"shortcuts[%d].name", i);
        shortcut.name = *name ? name : shortcut.label;
        Wh_FreeStringSetting(name);
        PCWSTR path = Wh_GetStringSetting(L"shortcuts[%d].path", i);
        shortcut.path = path;
        Wh_FreeStringSetting(path);
        shortcut.enabledByDefault = Wh_GetIntSetting(L"shortcuts[%d].enabled", i);
        shortcut.enabled = shortcut.enabledByDefault;
        uint64_t profile = 14695981039346656037ULL;
        for (std::wstring_view field :
             {std::wstring_view(shortcut.name), std::wstring_view(shortcut.label),
              found->first}) {
            for (wchar_t character : field) {
                profile = (profile ^ character) * 1099511628211ULL;
            }
            profile = (profile ^ 0xFF) * 1099511628211ULL;
        }
        shortcut.storageKey = L"shortcut-" + std::to_wstring(profile) + L"-" +
                              std::to_wstring(i);
        int saved = Wh_GetIntValue(shortcut.storageKey.c_str(), -1);
        if (saved >= 0 && (saved >> 1) == shortcut.enabledByDefault) {
            shortcut.enabled = saved & 1;
        } else if (saved >= 0) {
            Wh_DeleteValue(shortcut.storageKey.c_str());
        }
        shortcut.handled = Wh_GetIntSetting(L"shortcuts[%d].handled", i);
        shortcut.asTab = Wh_GetIntSetting(L"shortcuts[%d].asTab", i);
        shortcut.doubleClick = Wh_GetIntSetting(L"shortcuts[%d].doubleClick", i);
        shortcut.delay = std::clamp(Wh_GetIntSetting(L"shortcuts[%d].delay", i),
                                    0, 60000);
        settings->shortcuts.push_back(std::move(shortcut));
    }
    std::atomic_store(&g_settings, std::shared_ptr<const Settings>(std::move(settings)));
}

bool IsExplorerFrame(HWND window) {
    wchar_t name[32];
    return GetClassNameW(window, name, ARRAYSIZE(name)) &&
           wcscmp(name, L"CabinetWClass") == 0;
}

std::vector<HWND> GetTabs(HWND frame) {
    std::vector<HWND> tabs;
    for (HWND tab = nullptr;
         (tab = FindWindowExW(frame, tab, kTabClass, nullptr));) {
        tabs.push_back(tab);
    }
    return tabs;
}

bool QueueShortcuts(Keys keys, int mouseButton, bool doubleClick, POINT point) {
    for (auto [generic, left, right] :
         {std::array{VK_SHIFT, VK_LSHIFT, VK_RSHIFT},
          std::array{VK_CONTROL, VK_LCONTROL, VK_RCONTROL},
          std::array{VK_MENU, VK_LMENU, VK_RMENU},
          std::array{VK_LWIN, VK_LWIN, VK_RWIN}}) {
        keys[generic] = keys[generic] || keys[left] || keys[right];
        keys[right] = false;
        if (left != generic) {
            keys[left] = false;
        }
    }
    HWND receiver = g_workerWindow;
    if (!receiver) {
        return false;
    }
    HWND foreground = GetForegroundWindow();
    bool handled = false;
    std::vector<Command> commands;
    auto settings = std::atomic_load(&g_settings);
    for (const Shortcut& shortcut : settings->shortcuts) {
        if (!shortcut.enabled || shortcut.mouseButton != mouseButton ||
            shortcut.keys != keys || (shortcut.doubleClick && mouseButton && !doubleClick) ||
            (shortcut.explorer && !IsExplorerFrame(foreground))) {
            continue;
        }
        Command command{shortcut, shortcut.explorer ? foreground : nullptr,
                        mouseButton != 0, point, GetTickCount64()};
        if (shortcut.action == Action::Open ||
            (shortcut.action >= Action::SnapLeft && shortcut.action <= Action::SnapDown)) {
            command.due += shortcut.delay;
        }
        commands.push_back(std::move(command));
        handled = !mouseButton && shortcut.handled;
    }
    if (commands.empty()) {
        return false;
    }
    std::lock_guard lock(g_commandMutex);
    if (!PostMessageW(receiver, kWork, 0, 0)) {
        return false;
    }
    for (auto& command : commands) {
        g_commands.push_back(std::move(command));
    }
    return handled;
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM message, LPARAM param) {
    if (code == HC_ACTION) {
        const auto& event = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(param);
        const UINT key = event.vkCode;
        if (event.dwExtraInfo != kInputMarker && key < g_pressedKeys.size() &&
            key != VK_PACKET && key != VK_PROCESSKEY) {
            bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            g_pressedKeys[key] = down;
            if (g_swallowedKeys[key]) {
                g_swallowedKeys[key] = down;
                return 1;
            }
            if (down && g_keyboardHook && QueueShortcuts(g_pressedKeys, 0, false, {})) {
                g_swallowedKeys[key] = true;
                if (g_pressedKeys[VK_LWIN] || g_pressedKeys[VK_RWIN]) {
                    INPUT markWinUsed[2]{};
                    markWinUsed[0].type = markWinUsed[1].type = INPUT_KEYBOARD;
                    markWinUsed[0].ki.wVk = markWinUsed[1].ki.wVk = 0xFF;
                    markWinUsed[0].ki.dwExtraInfo = markWinUsed[1].ki.dwExtraInfo = kInputMarker;
                    markWinUsed[1].ki.dwFlags = KEYEVENTF_KEYUP;
                    SendInput(ARRAYSIZE(markWinUsed), markWinUsed, sizeof(INPUT));
                }
                return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, code, message, param);
}

LRESULT CALLBACK MouseHook(int code, WPARAM message, LPARAM param) {
    if (code == HC_ACTION && g_mouseHook) {
        const auto& event = *reinterpret_cast<const MSLLHOOKSTRUCT*>(param);
        int button = 0;
        if (event.dwExtraInfo != kInputMarker) {
            switch (message) {
                case WM_LBUTTONDOWN: button = VK_LBUTTON; break;
                case WM_RBUTTONDOWN: button = VK_RBUTTON; break;
                case WM_MBUTTONDOWN: button = VK_MBUTTON; break;
                case WM_XBUTTONDOWN:
                    button = HIWORD(event.mouseData) == XBUTTON1 ? VK_XBUTTON1
                                                                 : VK_XBUTTON2;
                    break;
            }
        }
        if (button) {
            auto keys = g_pressedKeys;
            keys[button] = true;
            ULONGLONG now = GetTickCount64();
            QueueShortcuts(keys, button,
                           button == g_lastMouseButton && now - g_lastMouseClick < 500,
                           event.pt);
            g_lastMouseButton = button;
            g_lastMouseClick = now;
        }
    }
    return CallNextHookEx(nullptr, code, message, param);
}

DWORD WINAPI InputThread(void*) {
    HMODULE module;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<PCWSTR>(&KeyboardHook), &module)) {
        Wh_Log(L"Could not get the input hook module: %u", GetLastError());
        return 0;
    }
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
    g_inputThreadId = GetCurrentThreadId();
    HHOOK keyboard = nullptr;
    HHOOK mouse = nullptr;
    do {
        if (g_keyboardHook || g_mouseHook) {
            if (!keyboard) {
                g_pressedKeys = {};
                for (int key : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT,
                                VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN}) {
                    g_pressedKeys[key] = (GetAsyncKeyState(key) & 0x8000) != 0;
                }
                g_swallowedKeys = {};
                keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, module, 0);
                if (keyboard) {
                    Wh_Log(L"Keyboard hook installed");
                } else {
                    Wh_Log(L"Keyboard hook installation failed: %u", GetLastError());
                }
            }
        } else if (keyboard) {
            UnhookWindowsHookEx(keyboard);
            keyboard = nullptr;
        }
        if (g_mouseHook && !mouse) {
            mouse = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, module, 0);
            if (!mouse) {
                Wh_Log(L"Mouse hook installation failed: %u", GetLastError());
            }
        } else if (!g_mouseHook && mouse) {
            UnhookWindowsHookEx(mouse);
            mouse = nullptr;
        }
        if (MsgWaitForMultipleObjects(1, &g_stop, FALSE, INFINITE, QS_ALLINPUT) ==
            WAIT_OBJECT_0) {
            break;
        }
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
        }
    } while (true);
    if (mouse) {
        UnhookWindowsHookEx(mouse);
    }
    if (keyboard) {
        UnhookWindowsHookEx(keyboard);
    }
    g_inputThreadId = 0;
    return 0;
}

struct FreeShellMemory {
    void operator()(void* ptr) const { CoTaskMemFree(ptr); }
};

using Pidl = std::unique_ptr<ITEMIDLIST, FreeShellMemory>;

struct Location {
    std::wstring path;
    std::wstring name;
    std::vector<std::wstring> selected;
    ULONGLONG closedAt = 0;
    bool restore = false;
};

struct Tab {
    HWND handle = nullptr;
    HWND frame = nullptr;
    ComPtr<IShellBrowser> browser;
    ComPtr<IWebBrowser2> automation;
};

class Utility;

class ExplorerEvents final : public IDispatch {
  public:
    explicit ExplorerEvents(HWND target, Utility* utility,
                            const Tab* tracked = nullptr)
        : target(target), utility(utility),
          tab(tracked ? tracked->handle : nullptr),
          browser(tracked ? tracked->browser : nullptr) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (iid != IID_IUnknown && iid != IID_IDispatch &&
            iid != (tab ? DIID_DWebBrowserEvents2 : DIID_DShellWindowsEvents)) {
            *object = nullptr;
            return E_NOINTERFACE;
        }
        *object = static_cast<IDispatch*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG remaining = --references;
        if (!remaining) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* count) override {
        *count = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID,
                                            DISPID*) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Invoke(DISPID id, REFIID, LCID, WORD,
                                     DISPPARAMS* args, VARIANT*, EXCEPINFO*,
                                     UINT*) override;

  private:
    HWND target;
    Utility* utility;
    HWND tab;
    ComPtr<IShellBrowser> browser;
    std::atomic<ULONG> references{1};
};

Pidl ParseLocation(std::wstring_view path) {
    if (path.starts_with(L"shell:::")) {
        path.remove_prefix(6);
    }
    std::wstring address(path);
    if (address.starts_with(L"file:")) {
        std::wstring filePath(address.size() + 1, L'\0');
        DWORD length = static_cast<DWORD>(filePath.size());
        if (SUCCEEDED(PathCreateFromUrlW(address.c_str(), filePath.data(), &length, 0))) {
            filePath.resize(length);
            address = std::move(filePath);
        }
    }
    PIDLIST_ABSOLUTE raw = nullptr;
    SHParseDisplayName(address.c_str(), nullptr, &raw, 0, nullptr);
    return Pidl(raw);
}

Pidl ReadFolder(IShellView* view) {
    PIDLIST_ABSOLUTE raw = nullptr;
    ComPtr<IFolderView> folderView;
    ComPtr<IPersistFolder2> folder;
    if (view && SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&folderView))) &&
        SUCCEEDED(folderView->GetFolder(IID_PPV_ARGS(&folder)))) {
        folder->GetCurFolder(&raw);
    }
    return Pidl(raw);
}

Location ReadLocation(IShellBrowser* browser, bool withSelection) {
    ComPtr<IShellView> view;
    browser->QueryActiveShellView(&view);
    Pidl folder = ReadFolder(view.Get());
    if (!folder) {
        return {};
    }
    Location location;
    PWSTR text = nullptr;
    if (SUCCEEDED(SHGetNameFromIDList(folder.get(), SIGDN_DESKTOPABSOLUTEPARSING,
                                      &text))) {
        location.path = text;
        CoTaskMemFree(text);
    }
    if (SUCCEEDED(SHGetNameFromIDList(folder.get(), SIGDN_NORMALDISPLAY, &text))) {
        location.name = text;
        CoTaskMemFree(text);
    }
    if (!withSelection) {
        return location;
    }
    ComPtr<IFolderView> folderView;
    ComPtr<IShellFolder> shellFolder;
    ComPtr<IEnumIDList> selected;
    if (SUCCEEDED(view.As(&folderView)) &&
        SUCCEEDED(folderView->GetFolder(IID_PPV_ARGS(&shellFolder))) &&
        SUCCEEDED(folderView->Items(SVGIO_SELECTION, IID_PPV_ARGS(&selected)))) {
        for (PITEMID_CHILD child = nullptr; selected->Next(1, &child, nullptr) == S_OK;) {
            Pidl owned(child);
            STRRET name{};
            LPWSTR item = nullptr;
            if (SUCCEEDED(shellFolder->GetDisplayNameOf(
                    child, SHGDN_INFOLDER | SHGDN_FORPARSING, &name)) &&
                SUCCEEDED(StrRetToStrW(&name, child, &item))) {
                location.selected.emplace_back(item);
                CoTaskMemFree(item);
            }
        }
    }
    return location;
}

void RestoreSelection(IShellView* view, const std::vector<std::wstring>& names) {
    ComPtr<IFolderView> folderView;
    ComPtr<IShellFolder> folder;
    if (names.empty() || !view || FAILED(view->QueryInterface(IID_PPV_ARGS(&folderView))) ||
        FAILED(folderView->GetFolder(IID_PPV_ARGS(&folder)))) {
        return;
    }
    bool first = true;
    for (std::wstring name : names) {
        PITEMID_CHILD item = nullptr;
        if (SUCCEEDED(folder->ParseDisplayName(nullptr, nullptr, name.data(),
                                               nullptr, &item, nullptr))) {
            Pidl owned(item);
            view->SelectItem(item, static_cast<SVSIF>(SVSI_SELECT |
                             (first ? SVSI_DESELECTOTHERS : 0)));
            first = false;
        }
    }
}

bool SameLocation(const std::wstring& a, const std::wstring& b) {
    if (_wcsicmp(a.c_str(), b.c_str()) == 0) {
        return true;
    }
    Pidl aPidl = ParseLocation(a);
    Pidl bPidl = ParseLocation(b);
    if (!aPidl || !bPidl) {
        return false;
    }
    if (ILIsEqual(aPidl.get(), bPidl.get())) {
        return true;
    }
    ComPtr<IShellFolder> desktop;
    return SUCCEEDED(SHGetDesktopFolder(&desktop)) &&
           desktop->CompareIDs(SHCIDS_CANONICALONLY, aPidl.get(), bPidl.get()) == S_OK;
}

std::wstring DefaultLocation() {
    DWORD target = 1;
    DWORD bytes = sizeof(target);
    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                 L"LaunchTo", RRF_RT_REG_DWORD, nullptr, &target, &bytes);
    switch (target) {
        case 2: return L"::{F874310E-B6B7-47DC-BC84-B9E6B38F5903}";
        case 3: return L"::{088E3905-0323-4B02-9826-5D99428E115F}";
        case 4: return L"::{018D5C66-4533-4307-9B53-224DE2ED1FE6}";
        default: return L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
    }
}

bool BypassRouting() {
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
        (GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
        last = now;
    }
    return last && now - last < 1000;
}

void ActivateFrame(HWND frame) {
    if (IsIconic(frame)) {
        ShowWindowAsync(frame, SW_RESTORE);
    }
    if (!SetForegroundWindow(frame)) {
        INPUT input[2]{};
        input[0].type = input[1].type = INPUT_KEYBOARD;
        input[0].ki.wVk = input[1].ki.wVk = VK_F23;
        input[0].ki.dwExtraInfo = input[1].ki.dwExtraInfo = kInputMarker;
        input[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(ARRAYSIZE(input), input, sizeof(INPUT));
        SetForegroundWindow(frame);
    }
}

bool SendExplorerCommand(HWND window, UINT command, LPARAM parameter) {
    return SendMessageTimeoutW(window, WM_COMMAND, command, parameter,
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, nullptr) != 0;
}

bool WaitForExplorer(DWORD timeout) {
    return WaitForSingleObject(g_stop, timeout) == WAIT_TIMEOUT;
}

struct PendingFrame {
    ULONGLONG deadline;
    bool bypass;
    ULONGLONG stableSince = 0;
    std::wstring stablePath;
    RECT original{};
    LONG_PTR exStyle = 0;
    COLORREF key = 0;
    BYTE alpha = 255;
    DWORD flags = 0;
    enum class Presentation { Normal, Offscreen, Transparent } presentation{};

    void Park(HWND frame, bool preserveTheme) {
        if (preserveTheme) {
            if (GetWindowRect(frame, &original) &&
                SetWindowPos(frame, nullptr, -32000, -32000, 0, 0,
                             SWP_HIDEWINDOW | SWP_NOSIZE | SWP_NOZORDER |
                             SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS)) {
                presentation = Presentation::Offscreen;
            }
            return;
        }
        exStyle = GetWindowLongPtrW(frame, GWL_EXSTYLE);
        if (exStyle & WS_EX_LAYERED) {
            if (!GetLayeredWindowAttributes(frame, &key, &alpha, &flags)) {
                return;
            }
        } else {
            SetWindowLongPtrW(frame, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);
        }
        if (SetLayeredWindowAttributes(frame, 0, 0, LWA_ALPHA)) {
            presentation = Presentation::Transparent;
        } else if (!(exStyle & WS_EX_LAYERED)) {
            SetWindowLongPtrW(frame, GWL_EXSTYLE, exStyle);
        }
    }

    void Restore(HWND frame) const {
        if (!IsWindow(frame)) {
            return;
        }
        if (presentation == Presentation::Offscreen) {
            SetWindowPos(frame, nullptr, original.left, original.top, 0, 0,
                         SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS);
        } else if (presentation == Presentation::Transparent) {
            if (exStyle & WS_EX_LAYERED) {
                SetLayeredWindowAttributes(frame, key, alpha, flags);
            } else {
                SetWindowLongPtrW(frame, GWL_EXSTYLE,
                                  GetWindowLongPtrW(frame, GWL_EXSTYLE) &
                                      ~WS_EX_LAYERED);
            }
        }
    }
};

struct TabSubscription {
    ComPtr<IConnectionPoint> events;
    ComPtr<IDispatch> sink;
    DWORD cookie = 0;
    std::unique_ptr<void, decltype(&CloseHandle)> process{nullptr, CloseHandle};
    bool quit = false;
};

struct QuitNotice {
    HWND tab;
    ULONGLONG order;
    Location location;
};

class Utility {
  public:
    HWND window = nullptr;
    HWND search = nullptr;
    HWND controls = nullptr;
    HWND mainFrame = nullptr;
    bool windowHook = false;
    bool reuseTabs = false;

    bool Start();
    void Stop();
    void Reload();
    void Process();
    void WindowEvent(DWORD event, HWND frame, LONG object);
    void WindowRegistered(long cookie);
    void TabQuit(HWND tab, IShellBrowser* browser);
    void TabChanged();
    void ShowSearch();
    void ShowControls();
    void TrayMenu();
    void SaveSession();
    LRESULT SearchMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT ControlsMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

  private:
    ComPtr<IShellWindows> shell;
    ComPtr<IConnectionPoint> shellEvents;
    ComPtr<IDispatch> shellEventsSink;
    DWORD shellEventsCookie = 0;
    HWINEVENTHOOK windowsHook = nullptr;
    HWINEVENTHOOK selectionHook = nullptr;
    HWINEVENTHOOK titleHook = nullptr;
    std::shared_ptr<const Settings> settings;
    std::unordered_map<HWND, Location> knownTabs;
    std::unordered_map<HWND, TabSubscription> tabSubscriptions;
    std::vector<QuitNotice> quitQueue;
    ULONGLONG lastQuitOrder = 0;
    std::unordered_set<HWND> knownFrames;
    std::unordered_set<HWND> ignoredClosedTabs;
    std::unordered_map<HWND, PendingFrame> pending;
    std::vector<std::pair<long, ULONGLONG>> registrationQueue;
    std::unordered_map<HWND, ULONGLONG> registeredTabs;
    std::vector<Location> history;
    std::vector<Location> searchRows;
    std::vector<Command> scheduled;
    std::vector<std::pair<std::wstring, ULONGLONG>> explicitWindows;
    std::filesystem::path historyPath;
    bool hasTray = false;
    bool dirty = false;
    bool busy = false;
    ULONGLONG refreshUntil = 0;
    bool restoreOffered = false;

    std::vector<Tab> Enumerate();
    void Refresh();
    HWND Target(HWND exclude);
    bool SelectTab(const Tab& tab);
    bool OpenAsWindow(Location location);
    bool OpenLocation(Location location, HWND frame, bool asTab,
                      bool duplicate, bool forceReuse = false,
                      HWND exclude = nullptr);
    bool Navigate(const Tab& tab, const Location& location);
    void Execute(const Command& command);
    void Toggle(unsigned id);
    void LoadHistory();
    void SaveHistory();
    void UpdateTray();
    void FillSearch();
    void OpenSearchResult();
};

Utility* g_utility;

HRESULT STDMETHODCALLTYPE ExplorerEvents::Invoke(DISPID id, REFIID, LCID, WORD,
                                                  DISPPARAMS* args, VARIANT*,
                                                  EXCEPINFO*, UINT*) {
    if (!tab && id == DISPID_WINDOWREGISTERED && args && args->cArgs == 1 &&
        args->rgvarg[0].vt == VT_I4) {
        PostMessageW(target, kShellRegistered,
                     static_cast<WPARAM>(args->rgvarg[0].lVal), 0);
    } else if (tab && id == DISPID_ONQUIT) {
        utility->TabQuit(tab, browser.Get());
    } else if (tab && id == DISPID_NAVIGATECOMPLETE2) {
        PostMessageW(target, kTabChanged, 0, 0);
    }
    return S_OK;
}

Tab ReadShellTab(IDispatch* dispatch) {
    ComPtr<IServiceProvider> services;
    Tab tab;
    if (!dispatch || FAILED(dispatch->QueryInterface(IID_PPV_ARGS(&tab.automation))) ||
        FAILED(dispatch->QueryInterface(IID_PPV_ARGS(&services)))) {
        return {};
    }
    if (FAILED(services->QueryService(IID_IShellBrowser, IID_PPV_ARGS(&tab.browser)))) {
        services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&tab.browser));
    }
    if (tab.browser && SUCCEEDED(tab.browser->GetWindow(&tab.handle))) {
        tab.frame = GetAncestor(tab.handle, GA_ROOT);
        if (tab.handle != tab.frame && IsExplorerFrame(tab.frame)) {
            return tab;
        }
    }
    return {};
}

std::vector<Tab> Utility::Enumerate() {
    if (!shell) {
        CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&shell));
        ComPtr<IConnectionPointContainer> container;
        if (shell && SUCCEEDED(shell.As(&container)) &&
            SUCCEEDED(container->FindConnectionPoint(DIID_DShellWindowsEvents,
                                                      &shellEvents))) {
            shellEventsSink.Attach(new ExplorerEvents(window, this));
            if (FAILED(shellEvents->Advise(shellEventsSink.Get(),
                                           &shellEventsCookie))) {
                shellEvents.Reset();
                shellEventsSink.Reset();
            }
        }
    }
    long count = 0;
    if (!shell || FAILED(shell->get_Count(&count))) {
        if (shellEvents) {
            shellEvents->Unadvise(shellEventsCookie);
            CoDisconnectObject(shellEventsSink.Get(), 0);
            shellEvents.Reset();
            shellEventsSink.Reset();
        }
        shell.Reset();
        return {};
    }
    std::vector<Tab> tabs;
    for (long i = 0; i < count; i++) {
        VARIANT index{};
        index.vt = VT_I4;
        index.lVal = i;
        ComPtr<IDispatch> dispatch;
        if (FAILED(shell->Item(index, &dispatch))) {
            continue;
        }
        Tab tab = ReadShellTab(dispatch.Get());
        if (tab.handle && std::ranges::none_of(tabs, [&tab](const Tab& t) {
                return t.handle == tab.handle;
            })) {
            tabs.push_back(std::move(tab));
        }
    }
    return tabs;
}

HWND Utility::Target(HWND exclude) {
    if (mainFrame != exclude && IsExplorerFrame(mainFrame) &&
        !pending.contains(mainFrame) && !GetTabs(mainFrame).empty()) {
        return mainFrame;
    }
    HWND best = nullptr;
    size_t largest = 0;
    for (HWND frame = FindWindowExW(nullptr, nullptr, L"CabinetWClass", nullptr);
         frame;
         frame = FindWindowExW(nullptr, frame, L"CabinetWClass", nullptr)) {
        if (frame == exclude || pending.contains(frame)) {
            continue;
        }
        size_t count = GetTabs(frame).size();
        if (count && count >= largest) {
            best = frame;
            largest = count;
        }
    }
    if (best || !exclude) {
        mainFrame = best;
    }
    return best;
}

bool Utility::SelectTab(const Tab& tab) {
    auto tabs = GetTabs(tab.frame);
    if (std::ranges::find(tabs, tab.handle) == tabs.end()) {
        return false;
    }
    HWND active = tabs.front();
    for (size_t index = 0; active != tab.handle && index < tabs.size(); index++) {
        if (!SendExplorerCommand(tab.frame, kSelectTab, index + 1)) {
            return false;
        }
        ULONGLONG deadline = GetTickCount64() + 100;
        HWND next;
        do {
            next = FindWindowExW(tab.frame, nullptr, kTabClass, nullptr);
        } while (next == active && GetTickCount64() < deadline && WaitForExplorer(15));
        active = next;
    }
    return active == tab.handle;
}

bool Utility::Navigate(const Tab& tab, const Location& location) {
    Pidl target = ParseLocation(location.path);
    if (!target) {
        return false;
    }
    ComPtr<IShellView> view;
    tab.browser->QueryActiveShellView(&view);
    Pidl current = ReadFolder(view.Get());
    if (!current || !ILIsEqual(current.get(), target.get())) {
        VARIANT destination{};
        destination.vt = VT_ARRAY | VT_UI1;
        destination.parray = SafeArrayCreateVector(VT_UI1, 0, ILGetSize(target.get()));
        if (!destination.parray) {
            return false;
        }
        void* bytes = nullptr;
        HRESULT result = SafeArrayAccessData(destination.parray, &bytes);
        if (SUCCEEDED(result)) {
            memcpy(bytes, target.get(), ILGetSize(target.get()));
            SafeArrayUnaccessData(destination.parray);
            VARIANT empty{};
            result = tab.automation->Navigate2(&destination, &empty, &empty, &empty, &empty);
        }
        VariantClear(&destination);
        if (FAILED(result)) {
            return false;
        }
        ULONGLONG deadline = GetTickCount64() + 3500;
        do {
            view.Reset();
            tab.browser->QueryActiveShellView(&view);
            current = ReadFolder(view.Get());
            if (current && ILIsEqual(current.get(), target.get())) {
                break;
            }
        } while (GetTickCount64() < deadline && WaitForExplorer(40));
    }

    if ((!current || !ILIsEqual(current.get(), target.get())) &&
        !SameLocation(ReadLocation(tab.browser.Get(), false).path, location.path)) {
        return false;
    }
    RestoreSelection(view.Get(), location.selected);
    return true;
}

bool Utility::OpenAsWindow(Location location) {
    explicitWindows.emplace_back(location.path, GetTickCount64() + 4000);
    std::unordered_set<HWND> oldFrames;
    for (const auto& tab : Enumerate()) {
        oldFrames.insert(tab.frame);
    }
    Pidl target = ParseLocation(location.path);
    if (!target) {
        explicitWindows.pop_back();
        return false;
    }
    SHELLEXECUTEINFOW execution{sizeof(execution)};
    execution.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    execution.lpVerb = L"opennewwindow";
    execution.lpIDList = target.get();
    execution.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execution)) {
        execution.lpVerb = L"open";
        if (!ShellExecuteExW(&execution)) {
            explicitWindows.pop_back();
            return false;
        }
    }
    refreshUntil = GetTickCount64() + 2500;
    SetTimer(window, kTimer, 80, nullptr);
    if (location.selected.empty()) {
        return true;
    }
    ULONGLONG deadline = GetTickCount64() + 2000;
    do {
        for (const auto& tab : Enumerate()) {
            if (!oldFrames.contains(tab.frame) &&
                SameLocation(ReadLocation(tab.browser.Get(), false).path, location.path)) {
                ComPtr<IShellView> view;
                if (SUCCEEDED(tab.browser->QueryActiveShellView(&view))) {
                    RestoreSelection(view.Get(), location.selected);
                }
                return true;
            }
        }
    } while (GetTickCount64() < deadline && WaitForExplorer(45));
    return true;
}

bool Utility::OpenLocation(Location location, HWND frame, bool asTab,
                           bool duplicate, bool forceReuse, HWND exclude) {
    if (location.path.empty()) {
        location.path = DefaultLocation();
    }
    if (!asTab) {
        return OpenAsWindow(std::move(location));
    }
    if ((reuseTabs || forceReuse) && !duplicate) {
        for (const Tab& tab : Enumerate()) {
            if (tab.frame != exclude && !pending.contains(tab.frame) &&
                SameLocation(ReadLocation(tab.browser.Get(), false).path, location.path) &&
                SelectTab(tab)) {
                ActivateFrame(tab.frame);
                return true;
            }
        }
    }
    if (!IsExplorerFrame(frame) || frame == exclude) {
        frame = Target(exclude);
    }
    if (!frame) {
        return exclude ? false : OpenAsWindow(std::move(location));
    }
    auto previous = GetTabs(frame);
    if (previous.empty() || !PostMessageW(previous.front(), WM_COMMAND, kNewTab, 0)) {
        return false;
    }
    ULONGLONG deadline = GetTickCount64() + 2600;
    do {
        for (const Tab& tab : Enumerate()) {
            if (tab.frame != frame ||
                std::ranges::find(previous, tab.handle) != previous.end()) {
                continue;
            }
            if (!Navigate(tab, location)) {
                ignoredClosedTabs.insert(tab.handle);
                PostMessageW(tab.handle, WM_COMMAND, kCloseTab, 1);
                return false;
            }
            ActivateFrame(frame);
            refreshUntil = GetTickCount64() + 800;
            SetTimer(window, kTimer, 80, nullptr);
            return true;
        }
    } while (GetTickCount64() < deadline && WaitForExplorer(35));
    return false;
}

void Utility::LoadHistory() {
    wchar_t storage[MAX_PATH];
    if (!Wh_GetModStoragePath(storage, ARRAYSIZE(storage))) {
        return;
    }
    historyPath = std::filesystem::path(storage) / L"history.txt";
    std::ifstream file(historyPath, std::ios::binary | std::ios::ate);
    if (!file) {
        return;
    }
    auto length = file.tellg();
    if (length <= 0 || length % sizeof(wchar_t) || length > 8 * 1024 * 1024) {
        return;
    }
    std::wstring contents(static_cast<size_t>(length) / sizeof(wchar_t), L'\0');
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(contents.data()), length)) {
        return;
    }
    std::wistringstream input(std::move(contents));
    for (std::wstring row; std::getline(input, row) && history.size() < 100;) {
        std::wistringstream fields(std::move(row));
        Location location;
        if (!(fields >> location.restore >> std::quoted(location.path) >>
              std::quoted(location.name)) ||
            location.path.empty()) {
            continue;
        }
        for (std::wstring item; fields >> std::quoted(item);) {
            location.selected.push_back(std::move(item));
        }
        if (settings->saveClosedHistory || location.restore) {
            history.push_back(std::move(location));
        }
    }
}

void Utility::SaveHistory() {
    if (historyPath.empty()) {
        return;
    }
    std::vector<Location> records;
    if (settings->saveClosedHistory) {
        records = history;
    } else {
        std::ranges::copy_if(history, std::back_inserter(records),
                             [](const Location& location) { return location.restore; });
    }
    if (settings->restorePreviousWindows) {
        for (const auto& [handle, location] : knownTabs) {
            records.push_back(location);
            records.back().restore = true;
        }
    }

    std::unordered_set<std::wstring> seen;
    std::vector<const Location*> unique;
    for (auto it = records.rbegin(); it != records.rend() && unique.size() < 100; ++it) {
        if (seen.insert(it->path).second) {
            unique.push_back(&*it);
        }
    }
    std::wostringstream output;
    for (auto it = unique.rbegin(); it != unique.rend(); ++it) {
        const Location& location = **it;
        output << location.restore << L' ' << std::quoted(location.path) << L' '
               << std::quoted(location.name);
        for (const auto& item : location.selected) {
            output << L' ' << std::quoted(item);
        }
        output << L'\n';
    }
    auto text = std::move(output).str();
    auto temp = historyPath;
    temp += L".tmp";
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(text.data()),
               text.size() * sizeof(wchar_t));
    file.close();
    if (!file || !MoveFileExW(temp.c_str(), historyPath.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
    }
    dirty = false;
}

void Utility::SaveSession() {
    if (settings->restorePreviousWindows) {
        SaveHistory();
    }
}

void Utility::Refresh() {
    auto tabs = Enumerate();
    ULONGLONG now = GetTickCount64();
    auto registrations = std::move(registrationQueue);
    registrationQueue.clear();
    for (const auto& [cookie, expires] : registrations) {
        VARIANT token{};
        token.vt = VT_I4;
        token.lVal = cookie;
        long hwnd = 0;
        ComPtr<IDispatch> dispatch;
        if (shell) {
            shell->FindWindowSW(&token, nullptr, SWC_EXPLORER, &hwnd,
                                SWFO_COOKIEPASSED | SWFO_NEEDDISPATCH, &dispatch);
        }
        Tab tab = ReadShellTab(dispatch.Get());
        if (tab.handle) {
            registeredTabs[tab.handle] = now + 2500;
        } else if (expires > now) {
            registrationQueue.emplace_back(cookie, expires);
        }
    }
    std::erase_if(registeredTabs, [now](const auto& item) {
        return item.second <= now || !IsWindow(item.first);
    });

    auto quitNotices = std::move(quitQueue);
    quitQueue.clear();
    std::ranges::sort(quitNotices, {}, &QuitNotice::order);
    for (auto& notice : quitNotices) {
        auto subscription = tabSubscriptions.find(notice.tab);
        if (subscription == tabSubscriptions.end() || subscription->second.quit) {
            continue;
        }
        subscription->second.quit = true;
        if (!ignoredClosedTabs.contains(notice.tab)) {
            history.push_back(std::move(notice.location));
            dirty = true;
        }
    }
    for (auto it = knownTabs.begin(); it != knownTabs.end();) {
        if (IsWindow(it->first)) {
            ++it;
            continue;
        }
        auto subscription = tabSubscriptions.find(it->first);
        if (subscription != tabSubscriptions.end()) {
            auto& state = subscription->second;
            if (settings->restorePreviousWindows && !state.quit &&
                !ignoredClosedTabs.contains(it->first) && state.process &&
                WaitForSingleObject(state.process.get(), 0) == WAIT_OBJECT_0) {
                Location closed = std::move(it->second);
                closed.selected.clear();
                closed.restore = tabs.empty();
                if (closed.restore) {
                    restoreOffered = false;
                }
                history.push_back(std::move(closed));
                dirty = true;
            }
            if (state.events) {
                state.events->Unadvise(state.cookie);
                CoDisconnectObject(state.sink.Get(), 0);
            }
            tabSubscriptions.erase(subscription);
        }
        ignoredClosedTabs.erase(it->first);
        it = knownTabs.erase(it);
    }
    if (history.size() > 100) {
        history.erase(history.begin(), history.end() - 100);
    }
    std::erase_if(ignoredClosedTabs, [](HWND tab) { return !IsWindow(tab); });

    for (const Tab& tab : tabs) {
        bool active = FindWindowExW(tab.frame, nullptr, kTabClass, nullptr) == tab.handle;
        Location location = ReadLocation(tab.browser.Get(), active);
        if (location.path.empty()) {
            continue;
        }
        auto old = knownTabs.find(tab.handle);
        if (!active && old != knownTabs.end() && old->second.path == location.path) {
            location.selected = std::move(old->second.selected);
        }
        if (settings->restorePreviousWindows &&
            (old == knownTabs.end() || old->second.path != location.path ||
             (active && old->second.selected != location.selected))) {
            dirty = true;
        }
        knownTabs.insert_or_assign(tab.handle, std::move(location));
        auto [subscription, inserted] = tabSubscriptions.try_emplace(tab.handle);
        if (inserted) {
            auto& state = subscription->second;
            DWORD process = 0;
            GetWindowThreadProcessId(tab.frame, &process);
            if (process && process != GetCurrentProcessId()) {
                state.process.reset(OpenProcess(SYNCHRONIZE, FALSE, process));
            }
            ComPtr<IConnectionPointContainer> container;
            if (SUCCEEDED(tab.automation.As(&container)) &&
                SUCCEEDED(container->FindConnectionPoint(DIID_DWebBrowserEvents2,
                                                          &state.events))) {
                state.sink.Attach(new ExplorerEvents(window, this, &tab));
                if (FAILED(state.events->Advise(state.sink.Get(), &state.cookie))) {
                    state.events.Reset();
                    state.sink.Reset();
                }
            }
        }
    }
    if (!restoreOffered && !tabs.empty()) {
        restoreOffered = true;
        std::vector<Location> previous;
        for (auto& location : history) {
            if (location.restore) {
                previous.push_back(location);
                location.restore = false;
            }
        }
        if (!previous.empty()) {
            if (settings->restorePreviousWindows && WaitForExplorer(0) &&
                MessageBoxW(nullptr, L"Restore previously opened Explorer tabs?",
                            L"Explorer Tab Utility", MB_YESNO | MB_ICONQUESTION |
                            MB_SETFOREGROUND) == IDYES) {
                for (auto& location : previous) {
                    OpenLocation(std::move(location), nullptr, true, false);
                }
            }
            dirty = true;
        }
    }

    now = GetTickCount64();
    std::erase_if(explicitWindows, [now](const auto& item) { return item.second < now; });
    std::vector<HWND> candidates;
    for (const auto& [frame, state] : pending) {
        candidates.push_back(frame);
    }
    for (HWND frame : candidates) {
        auto found = pending.find(frame);
        if (found == pending.end()) {
            continue;
        }
        PendingFrame state = found->second;
        if (!IsWindow(frame)) {
            pending.erase(found);
            continue;
        }
        auto tab = std::ranges::find(tabs, frame, &Tab::frame);
        if (state.deadline <= now) {
            pending.erase(found);
            state.Restore(frame);
            continue;
        }
        if (tab == tabs.end()) {
            continue;
        }
        auto location = knownTabs.find(tab->handle);
        if (location == knownTabs.end()) {
            continue;
        }
        bool handled = false;
        if (location != knownTabs.end() && (windowHook || reuseTabs) &&
            !state.bypass && GetTabs(frame).size() == 1 && Target(frame) &&
            location->second.path.find(kControlPanel) == std::wstring::npos) {
            const Location request = location->second;
            auto explicitWindow = std::ranges::find_if(explicitWindows, [&](const auto& item) {
                return SameLocation(item.first, request.path);
            });
            if (explicitWindow != explicitWindows.end()) {
                explicitWindows.erase(explicitWindow);
            } else {
                VARIANT_BOOL busy = VARIANT_FALSE;
                BSTR url = nullptr;
                tab->automation->get_Busy(&busy);
                tab->automation->get_LocationURL(&url);
                bool coherent = !url || !*url || SameLocation(url, request.path);
                SysFreeString(url);
                if (busy != VARIANT_FALSE || !coherent) {
                    pending[frame].stableSince = 0;
                    continue;
                }
                if (!state.stableSince || state.stablePath != request.path) {
                    auto& settling = pending[frame];
                    settling.stableSince = now;
                    settling.stablePath = request.path;
                    continue;
                }
                auto detached = std::find_if(history.rbegin(), history.rend(),
                                            [&](const Location& item) {
                    return item.closedAt && now - item.closedAt <= 2000 &&
                           SameLocation(item.path, request.path);
                });
                // A new frame can register before its final location or the old tab's
                // close becomes visible. Give both a chance to settle before routing.
                ULONGLONG settling = registeredTabs.contains(tab->handle) ? 700 : 950;
                if (now - state.stableSince < (detached != history.rend() ? 100 : settling)) {
                    continue;
                }
                if (detached != history.rend()) {
                    ComPtr<IShellView> view;
                    if (SUCCEEDED(tab->browser->QueryActiveShellView(&view))) {
                        RestoreSelection(view.Get(), detached->selected);
                    }
                    history.erase(std::next(detached).base());
                    dirty = true;
                } else {
                    handled = OpenLocation(request, nullptr, true, false, false, frame) &&
                              PostMessageW(frame, WM_CLOSE, 0, 0);
                    if (handled) {
                        ignoredClosedTabs.insert(tab->handle);
                        auto& closing = pending[frame];
                        closing.deadline = GetTickCount64() + 1000;
                        closing.bypass = true;
                        continue;
                    }
                }
            }
        }
        if (state.bypass && state.deadline > now &&
            state.presentation != PendingFrame::Presentation::Normal) {
            continue;
        }
        pending.erase(frame);
        state.Restore(frame);
    }
    if (dirty) {
        SaveHistory();
    }
}

void Utility::WindowRegistered(long cookie) {
    auto now = GetTickCount64();
    registrationQueue.emplace_back(cookie, now + 2500);
    refreshUntil = std::max(refreshUntil, now + 700);
    SetTimer(window, kTimer, 80, nullptr);
}

void Utility::TabQuit(HWND tab, IShellBrowser* browser) {
    auto found = knownTabs.find(tab);
    if (found == knownTabs.end() || ignoredClosedTabs.contains(tab)) {
        return;
    }
    QuitNotice notice{tab, ++lastQuitOrder, found->second};
    ULONGLONG now = GetTickCount64();
    if (browser) {
        Location latest = ReadLocation(browser, true);
        if (!latest.path.empty()) {
            notice.location = std::move(latest);
        }
    }
    notice.location.closedAt = now;
    quitQueue.push_back(std::move(notice));
    TabChanged();
}

void Utility::TabChanged() {
    refreshUntil = std::max(refreshUntil, GetTickCount64() + 260);
    SetTimer(window, kTimer, 80, nullptr);
}

void Utility::WindowEvent(DWORD event, HWND handle, LONG object) {
    if (event == EVENT_OBJECT_NAMECHANGE) {
        if (object == OBJID_WINDOW && knownFrames.contains(handle)) {
            refreshUntil = std::max(refreshUntil, GetTickCount64() + 260);
            SetTimer(window, kTimer, 80, nullptr);
        }
        return;
    }
    if (event >= EVENT_OBJECT_SELECTION && event <= EVENT_OBJECT_SELECTIONWITHIN) {
        if (IsExplorerFrame(GetAncestor(handle, GA_ROOT))) {
            refreshUntil = std::max(refreshUntil, GetTickCount64() + 150);
            SetTimer(window, kTimer, 80, nullptr);
        }
        return;
    }
    if (object != OBJID_WINDOW) {
        return;
    }
    if (event == EVENT_OBJECT_DESTROY && knownFrames.erase(handle)) {
        pending.erase(handle);
        if (mainFrame == handle) {
            mainFrame = nullptr;
        }
    } else if (event == EVENT_OBJECT_SHOW && IsExplorerFrame(handle) &&
               knownFrames.insert(handle).second) {
        if (mainFrame == nullptr) {
            mainFrame = handle;
        } else if (windowHook || reuseTabs) {
            bool bypass = BypassRouting();
            auto& state = pending.emplace(handle, PendingFrame{
                GetTickCount64() + 2500, bypass,
            }).first->second;
            if (windowHook && !bypass && explicitWindows.empty()) {
                state.Park(handle, settings->preserveTheme);
            }
        }
    } else if (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW) {
        HWND frame = GetAncestor(handle, GA_ROOT);
        if (!knownFrames.contains(frame)) {
            return;
        }
        wchar_t name[32];
        if (!GetClassNameW(handle, name, ARRAYSIZE(name)) ||
            (wcscmp(name, kTabClass) != 0 && wcscmp(name, L"SHELLDLL_DefView") != 0)) {
            return;
        }
    } else if (event == EVENT_OBJECT_DESTROY) {
        auto subscription = tabSubscriptions.find(handle);
        if (subscription == tabSubscriptions.end()) {
            return;
        }
        auto& state = subscription->second;
        if (!state.events && (!state.process ||
            WaitForSingleObject(state.process.get(), 0) == WAIT_TIMEOUT)) {
            TabQuit(handle, nullptr);
        }
    }
    refreshUntil = std::max(refreshUntil, GetTickCount64() + 600);
    SetTimer(window, kTimer, 80, nullptr);
}

void Utility::Process() {
    if (busy) {
        return;
    }
    busy = true;
    {
        std::lock_guard lock(g_commandMutex);
        while (!g_commands.empty()) {
            scheduled.push_back(std::move(g_commands.front()));
            g_commands.pop_front();
        }
    }
    ULONGLONG now = GetTickCount64();
    for (auto it = scheduled.begin(); it != scheduled.end();) {
        if (it->due > now) {
            ++it;
            continue;
        }
        Command command = std::move(*it);
        it = scheduled.erase(it);
        Execute(command);
    }
    if (refreshUntil || !pending.empty()) {
        Refresh();
        if (pending.empty() && GetTickCount64() >= refreshUntil) {
            refreshUntil = 0;
        }
    }
    if (refreshUntil || !pending.empty() || !scheduled.empty()) {
        ULONGLONG next = 80;
        if (pending.empty() && !refreshUntil && !scheduled.empty()) {
            now = GetTickCount64();
            next = std::min_element(scheduled.begin(), scheduled.end(),
                                    [](const auto& a, const auto& b) {
                return a.due < b.due;
            })->due;
            next = next > now ? next - now : 1;
        }
        SetTimer(window, kTimer, static_cast<UINT>(next), nullptr);
    } else {
        KillTimer(window, kTimer);
    }
    busy = false;
    std::lock_guard lock(g_commandMutex);
    if (!g_commands.empty()) {
        PostMessageW(window, kWork, 0, 0);
    }
}

void SendShortcut(WORD modifier, WORD key, bool alt = false) {
    constexpr WORD modifierKeys[] = {
        VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT,
        VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN,
    };
    std::vector<INPUT> input;
    std::vector<WORD> held;
    auto add = [&input](WORD vk, bool released) {
        INPUT event{};
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = vk;
        event.ki.dwExtraInfo = kInputMarker;
        if (released) {
            event.ki.dwFlags = KEYEVENTF_KEYUP;
        }
        if (vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_LWIN ||
            vk == VK_RWIN || (vk >= VK_LEFT && vk <= VK_DOWN)) {
            event.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        input.push_back(event);
    };
    for (WORD vk : modifierKeys) {
        if (GetAsyncKeyState(vk) & 0x8000) {
            held.push_back(vk);
            add(vk, true);
        }
    }
    add(modifier, false);
    if (alt) {
        add(VK_MENU, false);
    }
    add(key, false);
    add(key, true);
    if (alt) {
        add(VK_MENU, true);
    }
    add(modifier, true);
    for (WORD vk : held) {
        add(vk, false);
    }
    SendInput(static_cast<UINT>(input.size()), input.data(), sizeof(INPUT));
}

void Utility::Execute(const Command& command) {
    const Shortcut& shortcut = command.shortcut;
    Wh_Log(L"Executing shortcut action %u for frame %p",
           static_cast<unsigned>(shortcut.action), command.frame);
    HWND frame = command.frame;
    if (!frame && shortcut.action != Action::Open && shortcut.action != Action::Reopen) {
        HWND foreground = GetForegroundWindow();
        if (IsExplorerFrame(foreground)) {
            frame = foreground;
        }
    }
    switch (shortcut.action) {
        case Action::Open: {
            auto path = shortcut.path;
            if (!path.empty()) {
                DWORD size = ExpandEnvironmentStringsW(path.c_str(), nullptr, 0);
                if (size) {
                    std::wstring expanded(size, L'\0');
                    if (ExpandEnvironmentStringsW(path.c_str(), expanded.data(), size) <= size) {
                        expanded.resize(size - 1);
                        path = std::move(expanded);
                    }
                }
                auto end = path.find_last_not_of(L" \t\r\n\"'");
                if (end != std::wstring::npos) {
                    path = path.substr(0, end + 1);
                    path.erase(0, path.find_first_not_of(L" \t\r\n\"'"));
                } else {
                    path.clear();
                }
                DWORD attributes = GetFileAttributesW(path.c_str());
                if (PathIsURLW(path.c_str()) || path.starts_with(L"www.") ||
                    (attributes != INVALID_FILE_ATTRIBUTES &&
                     !(attributes & FILE_ATTRIBUTE_DIRECTORY))) {
                    ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    return;
                }
                if (path.starts_with(L"{")) {
                    path.insert(0, L"::");
                }
            }
            OpenLocation({std::move(path)}, frame, shortcut.asTab, false);
            break;
        }
        case Action::Duplicate:
        case Action::Detach:
        case Action::Back:
        case Action::Forward:
        case Action::Up: {
            if (!IsExplorerFrame(frame)) {
                break;
            }
            HWND active = FindWindowExW(frame, nullptr, kTabClass, nullptr);
            if (!active) {
                break;
            }
            if (shortcut.action == Action::Back || shortcut.action == Action::Forward ||
                shortcut.action == Action::Up) {
                if (command.mouse) {
                    ComPtr<IAccessible> accessible;
                    VARIANT child{};
                    VARIANT role{};
                    bool empty = SUCCEEDED(AccessibleObjectFromPoint(
                                     command.point, &accessible, &child)) &&
                                 child.vt == VT_I4 && child.lVal == CHILDID_SELF &&
                                 SUCCEEDED(accessible->get_accRole(child, &role)) &&
                                 role.vt == VT_I4 && role.lVal == ROLE_SYSTEM_LIST;
                    VariantClear(&role);
                    VariantClear(&child);
                    if (!empty) {
                        break;
                    }
                }
                if (shortcut.action == Action::Up || command.mouse) {
                    SendShortcut(VK_MENU, shortcut.action == Action::Up ? VK_UP :
                                 shortcut.action == Action::Forward ? VK_RIGHT : VK_LEFT);
                    break;
                }
            }
            for (const Tab& tab : Enumerate()) {
                if (tab.handle != active) {
                    continue;
                }
                if (shortcut.action == Action::Back) {
                    tab.automation->GoBack();
                } else if (shortcut.action == Action::Forward) {
                    tab.automation->GoForward();
                } else if (shortcut.action == Action::Detach && GetTabs(frame).size() > 1) {
                    Location location = ReadLocation(tab.browser.Get(), true);
                    if (!location.path.empty() && OpenAsWindow(location)) {
                        ignoredClosedTabs.insert(tab.handle);
                        PostMessageW(tab.handle, WM_COMMAND, kCloseTab, 1);
                    }
                } else if (shortcut.action == Action::Duplicate) {
                    Location location = ReadLocation(tab.browser.Get(), true);
                    if (location.path.empty() ||
                        !OpenLocation(std::move(location), frame, shortcut.asTab, true)) {
                        Wh_Log(L"Could not duplicate the active tab");
                    }
                }
                break;
            }
            break;
        }
        case Action::Reopen: {
            Refresh();
            std::wstring defaultLocation = DefaultLocation();
            auto last = std::find_if(history.rbegin(), history.rend(), [&](const Location& location) {
                return !location.restore && !SameLocation(location.path, defaultLocation);
            });
            if (last != history.rend() &&
                OpenLocation(*last, frame, shortcut.asTab, false)) {
                history.erase(std::next(last).base());
                SaveHistory();
            }
            break;
        }
        case Action::Search:
            ShowSearch();
            break;
        case Action::Target:
            if (IsExplorerFrame(frame)) {
                mainFrame = frame;
            }
            break;
        case Action::ToggleWindowHook:
            Toggle(3);
            break;
        case Action::ToggleReuse:
            Toggle(4);
            break;
        case Action::ToggleVisibility:
            if (controls && IsWindowVisible(controls)) {
                DestroyWindow(controls);
            } else {
                ShowControls();
            }
            break;
        case Action::SnapLeft:
        case Action::SnapRight:
        case Action::SnapUp:
        case Action::SnapDown: {
            constexpr WORD keys[] = {VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN};
            unsigned index = static_cast<unsigned>(shortcut.action) -
                             static_cast<unsigned>(Action::SnapLeft);
            SendShortcut(VK_LWIN, keys[index], index >= 2);
            break;
        }
    }
    refreshUntil = GetTickCount64() + 400;
}

constexpr UINT kTaskMenuBase = 100;
constexpr UINT kProfileMenuBase = 1000;
constexpr UINT kSearchEdit = 1;
constexpr UINT kSearchList = 2;
constexpr UINT kClearHistory = 3;

void Utility::UpdateTray() {
    NOTIFYICONDATAW icon{sizeof(icon)};
    icon.hWnd = window;
    icon.uID = 1;
    if (settings->hideTrayIcon) {
        if (hasTray) {
            Shell_NotifyIconW(NIM_DELETE, &icon);
            hasTray = false;
        }
        return;
    }
    if (!hasTray) {
        icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        icon.uCallbackMessage = kTray;
        icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcscpy_s(icon.szTip, L"Explorer Tab Utility");
        hasTray = Shell_NotifyIconW(NIM_ADD, &icon);
    }
}

void Utility::Reload() {
    auto next = std::atomic_load(&g_settings);
    if (!settings || settings->windowHook != next->windowHook) {
        windowHook = next->windowHook;
        Wh_DeleteValue(L"windowHookOverride");
    }
    if (!settings || settings->reuseTabs != next->reuseTabs) {
        reuseTabs = next->reuseTabs;
        Wh_DeleteValue(L"reuseTabsOverride");
    }
    if (!settings || settings->keyboardHook != next->keyboardHook) {
        g_keyboardHook = next->keyboardHook;
        Wh_DeleteValue(L"keyboardHookOverride");
    }
    if (!settings || settings->mouseHook != next->mouseHook) {
        g_mouseHook = next->mouseHook;
        Wh_DeleteValue(L"mouseHookOverride");
    }
    bool saveHistoryChanged = settings &&
                              settings->saveClosedHistory != next->saveClosedHistory;
    settings = std::move(next);
    if (saveHistoryChanged) {
        SaveHistory();
    }
    DWORD input = g_inputThreadId;
    if (input) {
        PostThreadMessageW(input, WM_NULL, 0, 0);
    }
    UpdateTray();
    if (controls) {
        DestroyWindow(controls);
        ShowControls();
    }
}

void Utility::Toggle(unsigned id) {
    switch (id) {
        case 1:
            g_keyboardHook = !g_keyboardHook;
            Wh_SetIntValue(L"keyboardHookOverride", g_keyboardHook);
            break;
        case 2:
            g_mouseHook = !g_mouseHook;
            Wh_SetIntValue(L"mouseHookOverride", g_mouseHook);
            break;
        case 3:
            windowHook = !windowHook;
            Wh_SetIntValue(L"windowHookOverride", windowHook);
            break;
        case 4:
            reuseTabs = !reuseTabs;
            Wh_SetIntValue(L"reuseTabsOverride", reuseTabs);
            break;
        default:
            return;
    }
    DWORD input = g_inputThreadId;
    if (input) {
        PostThreadMessageW(input, WM_NULL, 0, 0);
    }
}

void Utility::TrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    AppendMenuW(menu, MF_STRING, kTaskMenuBase + 1, L"Search tabs");
    AppendMenuW(menu, MF_STRING, kTaskMenuBase + 2, L"Open controls");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g_keyboardHook ? MF_CHECKED : 0), 1,
                L"Keyboard shortcuts");
    AppendMenuW(menu, MF_STRING | (g_mouseHook ? MF_CHECKED : 0), 2,
                L"Mouse shortcuts");
    AppendMenuW(menu, MF_STRING | (windowHook ? MF_CHECKED : 0), 3,
                L"Open new windows as tabs");
    AppendMenuW(menu, MF_STRING | (reuseTabs ? MF_CHECKED : 0), 4,
                L"Reuse matching open tabs");
    HMENU profiles = nullptr;
    if (!settings->shortcuts.empty()) {
        profiles = CreatePopupMenu();
        if (profiles) {
            UINT id = kProfileMenuBase;
            for (const Shortcut& shortcut : settings->shortcuts) {
                std::wstring label = shortcut.name;
                if (label != shortcut.label) {
                    label += L"\t" + shortcut.label;
                }
                AppendMenuW(profiles, MF_STRING | (shortcut.enabled ? MF_CHECKED : 0),
                            id++, label.c_str());
            }
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(profiles), L"Shortcuts");
        }
    }
    POINT position;
    GetCursorPos(&position);
    SetForegroundWindow(window);
    UINT selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                   position.x, position.y, 0, window, nullptr);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (selected == kTaskMenuBase + 1) {
        ShowSearch();
    } else if (selected == kTaskMenuBase + 2) {
        ShowControls();
    } else if (selected >= kProfileMenuBase) {
        std::lock_guard lock(g_settingsMutex);
        auto current = std::atomic_load(&g_settings);
        size_t index = selected - kProfileMenuBase;
        if (current == settings && index < current->shortcuts.size()) {
            auto updated = std::make_shared<Settings>(*current);
            Shortcut& shortcut = updated->shortcuts[index];
            shortcut.enabled = !shortcut.enabled;
            Wh_SetIntValue(shortcut.storageKey.c_str(),
                           (shortcut.enabledByDefault << 1) | shortcut.enabled);
            settings = std::move(updated);
            std::atomic_store(&g_settings, settings);
        }
    } else {
        Toggle(selected);
    }
}

void SetControlFont(HWND control) {
    SendMessageW(control, WM_SETFONT,
                 reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
}

LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (message == WM_KEYDOWN) {
        HWND parent = GetParent(hwnd);
        HWND list = GetDlgItem(parent, kSearchList);
        if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
            PostMessageW(parent, WM_KEYDOWN, wParam, 0);
            return 0;
        }
        if (wParam == VK_UP || wParam == VK_DOWN || wParam == VK_TAB) {
            int count = static_cast<int>(SendMessageW(list, LB_GETCOUNT, 0, 0));
            if (count > 0) {
                int selection = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
                bool previous = wParam == VK_UP ||
                                (wParam == VK_TAB && (GetKeyState(VK_SHIFT) & 0x8000));
                SendMessageW(list, LB_SETCURSEL,
                             (selection + (previous ? count - 1 : 1)) % count, 0);
            }
            return 0;
        }
    }
    if (message == WM_CHAR &&
        (wParam == VK_ESCAPE || wParam == VK_RETURN || wParam == VK_TAB)) {
        return 0;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

void Utility::FillSearch() {
    HWND edit = GetDlgItem(search, kSearchEdit);
    HWND list = GetDlgItem(search, kSearchList);
    if (!edit || !list) {
        return;
    }
    std::wstring query(GetWindowTextLengthW(edit) + 1, L'\0');
    query.resize(GetWindowTextW(edit, query.data(), static_cast<int>(query.size())));
    auto matches = [&](const std::wstring& value) {
        return query.empty() || StrStrIW(value.c_str(), query.c_str());
    };
    searchRows.clear();
    for (const Tab& tab : Enumerate()) {
        auto location = knownTabs.find(tab.handle);
        if (location != knownTabs.end() &&
            (matches(location->second.name) || matches(location->second.path))) {
            searchRows.push_back(location->second);
        }
    }
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        if (matches(it->name) || matches(it->path)) {
            searchRows.push_back(*it);
        }
    }
    std::stable_partition(searchRows.begin(), searchRows.end(), [&](const Location& location) {
        return matches(location.name);
    });
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const auto& row : searchRows) {
        std::wstring label = row.name != row.path && !row.name.empty()
                             ? row.name + L"   " + row.path : row.path;
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

void Utility::OpenSearchResult() {
    LRESULT selected = SendDlgItemMessageW(search, kSearchList, LB_GETCURSEL, 0, 0);
    if (selected == LB_ERR || static_cast<size_t>(selected) >= searchRows.size()) {
        return;
    }
    const bool inTab = !(GetKeyState(VK_SHIFT) & 0x8000);
    const bool duplicate = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    Location location = searchRows[selected];
    HWND source = nullptr;
    for (const auto& [handle, openLocation] : knownTabs) {
        if (openLocation.path == location.path) {
            source = GetAncestor(handle, GA_ROOT);
            break;
        }
    }
    DestroyWindow(search);
    OpenLocation(std::move(location), source, inTab, duplicate, true);
}

LRESULT Utility::SearchMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_CREATE: {
            search = hwnd;
            HINSTANCE instance = GetModuleHandleW(nullptr);
            HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"Edit", L"",
                                        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                        0, 0, 0, 0, hwnd,
                                        reinterpret_cast<HMENU>(kSearchEdit), instance, nullptr);
            SendMessageW(edit, EM_SETCUEBANNER, TRUE,
                         reinterpret_cast<LPARAM>(L"Search by tab name or path"));
            SetWindowSubclass(edit, SearchEditProc, 1, 0);
            SetControlFont(edit);
            SetControlFont(CreateWindowExW(
                WS_EX_CLIENTEDGE, L"ListBox", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(kSearchList), instance, nullptr));
            SetControlFont(CreateWindowExW(
                0, L"Button", L"Clear history", WS_CHILD | WS_VISIBLE,
                0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(kClearHistory), instance, nullptr));
            return 0;
        }
        case WM_SIZE: {
            int width = LOWORD(lParam);
            int height = HIWORD(lParam);
            MoveWindow(GetDlgItem(hwnd, kSearchEdit), 10, 10, width - 20, 26, TRUE);
            MoveWindow(GetDlgItem(hwnd, kSearchList), 10, 44, width - 20, height - 88, TRUE);
            MoveWindow(GetDlgItem(hwnd, kClearHistory), 10, height - 34, 114, 24, TRUE);
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == kSearchEdit && HIWORD(wParam) == EN_CHANGE) {
                FillSearch();
            } else if (LOWORD(wParam) == kSearchList && HIWORD(wParam) == LBN_DBLCLK) {
                OpenSearchResult();
            } else if (LOWORD(wParam) == kClearHistory && HIWORD(wParam) == BN_CLICKED) {
                if (MessageBoxW(hwnd, L"Clear closed tab history?", L"Explorer Tab Utility",
                                MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
                    history.clear();
                    SaveHistory();
                    FillSearch();
                }
                SetFocus(GetDlgItem(hwnd, kSearchEdit));
            }
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
            } else if (wParam == VK_RETURN) {
                OpenSearchResult();
            }
            return 0;
        case WM_DESTROY:
            search = nullptr;
            return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void Utility::ShowSearch() {
    if (!search) {
        HWND foreground = GetForegroundWindow();
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST), &monitor);
        constexpr int width = 652;
        constexpr int height = 380;
        CreateWindowExW(WS_EX_TOOLWINDOW, kSearchClass, L"Search Explorer tabs",
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
                        (monitor.rcWork.left + monitor.rcWork.right - width) / 2,
                        (monitor.rcWork.top + monitor.rcWork.bottom - height) / 2,
                        width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (search) {
        Refresh();
        FillSearch();
        ShowWindow(search, SW_SHOW);
        ActivateFrame(search);
        SetFocus(GetDlgItem(search, kSearchEdit));
    }
}

LRESULT Utility::ControlsMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_CREATE: {
            controls = hwnd;
            const std::pair<PCWSTR, bool> states[] = {
                {L"Keyboard shortcuts", g_keyboardHook},
                {L"Mouse shortcuts", g_mouseHook},
                {L"Open new windows as tabs", windowHook},
                {L"Reuse matching open tabs", reuseTabs},
            };
            for (int i = 0; i < static_cast<int>(std::size(states)); i++) {
                HWND checkbox = CreateWindowExW(
                    0, L"Button", states[i].first,
                    WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                    12, 10 + i * 27, 240, 22, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(i + 1)),
                    GetModuleHandleW(nullptr), nullptr);
                Button_SetCheck(checkbox, states[i].second ? BST_CHECKED : BST_UNCHECKED);
                SetControlFont(checkbox);
            }
            SetControlFont(CreateWindowExW(
                0, L"Button", L"Search tabs", WS_CHILD | WS_VISIBLE,
                12, 121, 110, 27, hwnd,
                reinterpret_cast<HMENU>(kTaskMenuBase + 1), GetModuleHandleW(nullptr), nullptr));
            return 0;
        }
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED) {
                if (LOWORD(wParam) == kTaskMenuBase + 1) {
                    ShowSearch();
                } else {
                    Toggle(LOWORD(wParam));
                }
            }
            return 0;
        case WM_DESTROY:
            controls = nullptr;
            return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void Utility::ShowControls() {
    if (!controls) {
        CreateWindowExW(WS_EX_TOOLWINDOW, kControlsClass, L"Explorer Tab Utility",
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT,
                        CW_USEDEFAULT, 280, 195, nullptr, nullptr,
                        GetModuleHandleW(nullptr), nullptr);
    }
    if (controls) {
        ShowWindow(controls, SW_SHOW);
        ActivateFrame(controls);
    }
}

LRESULT CALLBACK UtilityProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_TIMER:
        case kWork:
            g_utility->Process();
            return 0;
        case kSettingsChanged:
            g_utility->Reload();
            return 0;
        case kShellRegistered:
            g_utility->WindowRegistered(static_cast<long>(wParam));
            return 0;
        case kTabChanged:
            g_utility->TabChanged();
            return 0;
        case kEndInteraction:
            EndMenu();
            EnumThreadWindows(GetCurrentThreadId(), [](HWND other, LPARAM) -> BOOL {
                wchar_t name[16];
                if (GetClassNameW(other, name, ARRAYSIZE(name)) &&
                    wcscmp(name, L"#32770") == 0) {
                    PostMessageW(other, WM_CLOSE, 0, 0);
                }
                return TRUE;
            }, 0);
            return 0;
        case kTray:
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                g_utility->TrayMenu();
            } else if (lParam == WM_LBUTTONDBLCLK) {
                g_utility->ShowControls();
            }
            return 0;
        case WM_QUERYENDSESSION:
            g_utility->SaveSession();
            return TRUE;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void CALLBACK ExplorerWinEvent(HWINEVENTHOOK, DWORD event, HWND hwnd,
                               LONG object, LONG child, DWORD, DWORD) {
    if (hwnd && (child == CHILDID_SELF ||
                 (event >= EVENT_OBJECT_SELECTION && event <= EVENT_OBJECT_SELECTIONWITHIN))) {
        g_utility->WindowEvent(event, hwnd, object);
    }
}

bool Utility::Start() {
    struct {
        PCWSTR name;
        WNDPROC procedure;
    } classes[] = {
        {kWorkerClass, UtilityProc},
        {kSearchClass, [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
            return g_utility->SearchMessage(hwnd, msg, wParam, lParam);
        }},
        {kControlsClass, [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
            return g_utility->ControlsMessage(hwnd, msg, wParam, lParam);
        }},
    };
    HINSTANCE instance = GetModuleHandleW(nullptr);
    for (const auto& [name, procedure] : classes) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = procedure;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = name;
        if (!RegisterClassW(&wc)) {
            return false;
        }
    }
    window = CreateWindowExW(WS_EX_TOOLWINDOW, kWorkerClass, L"", WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!window) {
        return false;
    }
    settings = std::atomic_load(&g_settings);
    windowHook = Wh_GetIntValue(L"windowHookOverride", settings->windowHook);
    reuseTabs = Wh_GetIntValue(L"reuseTabsOverride", settings->reuseTabs);
    g_keyboardHook = Wh_GetIntValue(L"keyboardHookOverride", settings->keyboardHook);
    g_mouseHook = Wh_GetIntValue(L"mouseHookOverride", settings->mouseHook);
    LoadHistory();
    for (HWND frame = FindWindowExW(nullptr, nullptr, L"CabinetWClass", nullptr);
         frame; frame = FindWindowExW(nullptr, frame, L"CabinetWClass", nullptr)) {
        knownFrames.insert(frame);
    }
    restoreOffered = !knownFrames.empty();
    if (restoreOffered) {
        for (auto& location : history) {
            location.restore = false;
        }
    }
    Target(nullptr);
    windowsHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr,
                                  ExplorerWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    selectionHook = SetWinEventHook(EVENT_OBJECT_SELECTION, EVENT_OBJECT_SELECTIONWITHIN,
                                   nullptr, ExplorerWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    titleHook = SetWinEventHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE,
                               nullptr, ExplorerWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (!windowsHook) {
        return false;
    }
    UpdateTray();
    refreshUntil = GetTickCount64() + 650;
    SetTimer(window, kTimer, 80, nullptr);
    g_workerWindow = window;
    return true;
}

void Utility::Stop() {
    g_workerWindow = nullptr;
    if (settings) {
        SaveHistory();
    }
    if (windowsHook) {
        UnhookWinEvent(windowsHook);
    }
    if (selectionHook) {
        UnhookWinEvent(selectionHook);
    }
    if (titleHook) {
        UnhookWinEvent(titleHook);
    }
    if (shellEvents) {
        shellEvents->Unadvise(shellEventsCookie);
        CoDisconnectObject(shellEventsSink.Get(), 0);
        shellEvents.Reset();
        shellEventsSink.Reset();
    }
    for (auto& [tab, state] : tabSubscriptions) {
        if (state.events) {
            state.events->Unadvise(state.cookie);
            CoDisconnectObject(state.sink.Get(), 0);
        }
    }
    tabSubscriptions.clear();
    for (const auto& [frame, state] : pending) {
        state.Restore(frame);
    }
    if (hasTray) {
        NOTIFYICONDATAW icon{sizeof(icon)};
        icon.hWnd = window;
        icon.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &icon);
    }
    for (HWND hwnd : {search, controls, window}) {
        if (hwnd) {
            DestroyWindow(hwnd);
        }
    }
    for (PCWSTR name : {kSearchClass, kControlsClass, kWorkerClass}) {
        UnregisterClassW(name, GetModuleHandleW(nullptr));
    }
}

DWORD WINAPI WorkerThread(void*) {
    DWORD shellProcess = 0;
    while (!GetWindowThreadProcessId(GetShellWindow(), &shellProcess)) {
        if (!WaitForExplorer(150)) {
            return 0;
        }
    }
    if (shellProcess != GetCurrentProcessId() || FAILED(OleInitialize(nullptr))) {
        return 0;
    }
    {
        Utility utility;
        g_utility = &utility;
        if (utility.Start()) {
            HANDLE input = CreateThread(nullptr, 0, InputThread, nullptr, 0, nullptr);
            if (!input) {
                Wh_Log(L"Could not start the input thread: %u", GetLastError());
            }
            MSG msg;
            while (MsgWaitForMultipleObjects(1, &g_stop, FALSE, INFINITE, QS_ALLINPUT) !=
                   WAIT_OBJECT_0) {
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            if (input) {
                WaitForSingleObject(input, INFINITE);
                CloseHandle(input);
            }
        } else {
            Wh_Log(L"Explorer Tab Utility could not initialize its window watcher");
        }
        utility.Stop();
        g_utility = nullptr;
    }
    OleUninitialize();
    return 0;
}

}  // namespace

BOOL Wh_ModInit() {
    wchar_t build[16]{};
    DWORD size = sizeof(build);
    if (RegGetValueW(HKEY_LOCAL_MACHINE,
                     L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                     L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, build, &size) != ERROR_SUCCESS ||
        wcstoul(build, nullptr, 10) < 22621) {
        return FALSE;
    }
    LoadSettings();
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return g_stop != nullptr;
}

void Wh_ModAfterInit() {
    g_workerThread = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
}

void Wh_ModSettingsChanged() {
    LoadSettings();
    HWND window = g_workerWindow;
    if (window) {
        PostMessageW(window, kSettingsChanged, 0, 0);
    }
}

void Wh_ModUninit() {
    SetEvent(g_stop);
    if (g_workerThread) {
        HWND window = g_workerWindow;
        if (window) {
            PostMessageW(window, kEndInteraction, 0, 0);
        }
        WaitForSingleObject(g_workerThread, INFINITE);
        CloseHandle(g_workerThread);
    }
    CloseHandle(g_stop);
}
