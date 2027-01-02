#include <dwmapi.h>
#include <tlhelp32.h>
#include <uiautomation.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if __has_include("local@system-tray-icon-order.wh.cpp")
#define WH_MOD
#define WH_EDITING
#include <windhawk_api.h>

const wchar_t* trayIni;

PCWSTR ReadTraySetting(PCWSTR format, int index) {
    wchar_t key[64];
    swprintf_s(key, format, index);
    static wchar_t value[1024];
    GetPrivateProfileStringW(L"Settings", key, L"", value, ARRAYSIZE(value),
                             trayIni);
    return value;
}

#define Wh_GetStringSetting ReadTraySetting
#include "local@system-tray-icon-order.wh.cpp"
#undef Wh_GetStringSetting
#endif

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

enum Result { Passed, Failed, Inconclusive };

struct TrayButton {
    RECT bounds;
    std::wstring name;
};

#if __has_include("local@system-tray-icon-order.wh.cpp")
void IdentifyUnnamedTrayButtons(std::vector<TrayButton>& buttons) {
    HKEY settings;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings",
                      0, KEY_READ, &settings) != ERROR_SUCCESS) {
        return;
    }
    std::unordered_multimap<std::wstring, UINT> ids;
    for (DWORD index = 0;; ++index) {
        wchar_t key[64];
        DWORD length = ARRAYSIZE(key);
        if (RegEnumKeyExW(settings, index, key, &length, nullptr, nullptr,
                          nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        DWORD promoted, uid;
        DWORD size = sizeof(DWORD);
        if (RegGetValueW(settings, key, L"IsPromoted", RRF_RT_REG_DWORD,
                         nullptr, &promoted, &size) != ERROR_SUCCESS ||
            !promoted ||
            RegGetValueW(settings, key, L"UID", RRF_RT_REG_DWORD, nullptr, &uid,
                         &size) != ERROR_SUCCESS) {
            continue;
        }
        wchar_t path[1024];
        size = sizeof(path);
        if (RegGetValueW(settings, key, L"ExecutablePath", RRF_RT_REG_SZ,
                         nullptr, path, &size) == ERROR_SUCCESS) {
            ids.emplace(Normalize(fs::path(path).filename().wstring()), uid);
        }
    }
    RegCloseKey(settings);

    HANDLE processes = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (processes == INVALID_HANDLE_VALUE) {
        return;
    }
    std::unordered_multimap<DWORD, HWND> windows;
    auto collect = [](HWND window, LPARAM data) -> BOOL {
        DWORD pid;
        if (GetWindowThreadProcessId(window, &pid)) {
            reinterpret_cast<decltype(windows)*>(data)->emplace(pid, window);
        }
        return TRUE;
    };
    auto data = reinterpret_cast<LPARAM>(&windows);
    EnumWindows(collect, data);
    HWND window = nullptr;
    while ((window = FindWindowExW(HWND_MESSAGE, window, nullptr, nullptr))) {
        collect(window, data);
    }

    PROCESSENTRY32W process{sizeof(process)};
    for (BOOL ok = Process32FirstW(processes, &process); ok;
         ok = Process32NextW(processes, &process)) {
        auto [id, end] = ids.equal_range(Normalize(process.szExeFile));
        for (; id != end; ++id) {
            auto [owner, last] = windows.equal_range(process.th32ProcessID);
            for (; owner != last; ++owner) {
                NOTIFYICONIDENTIFIER icon{sizeof(icon), owner->second,
                                          id->second};
                RECT rect{};
                if (FAILED(Shell_NotifyIconGetRect(&icon, &rect))) {
                    continue;
                }
                for (auto& [bounds, name] : buttons) {
                    if (name.empty() && EqualRect(&rect, &bounds)) {
                        name = fs::path(process.szExeFile).stem().wstring();
                        break;
                    }
                }
            }
        }
    }
    CloseHandle(processes);
}

Result CheckTrayOrder(const wchar_t* ini,
                      std::vector<TrayButton>& buttons,
                      bool rtl) {
    Settings rules{.order = {L"chat?", L"chat*", L"cal*", L"files", L"backup"},
                   .folderPatterns = {L"*sync*", L"photos *"},
                   .picks = {L"backup"}};
    std::vector<Icon> icons{
        {nullptr, L"music"},
        {nullptr, L"calendar"},
        {nullptr, L"files", L"syncing"},
        {nullptr, L"notes"},
        {nullptr, L"backup"},
        {nullptr, L"other"},
        {nullptr, L"", L"chat status"},
        {nullptr, L"chat1"},
        {nullptr, L"chat2"},
        {nullptr, L"chat3", L"syncing"},
        {nullptr, L"calendar", L"ready", L"photos ready"},
        {nullptr, L"files", L"*upload sync"},
    };
    std::vector<size_t> visible{0, 1, 2, 3, 4};
    for (const auto& move : PlanMoves(rules, icons, visible.size())) {
        std::erase(visible, move.icon);
        if (move.location == Location::Taskbar) {
            if (move.index > visible.size()) {
                puts("Invalid position for a returning tray icon");
                return Failed;
            }
            visible.insert(visible.begin() + move.index, move.icon);
        }
    }
    if (visible != std::vector<size_t>{0, 3, 11, 1, 6, 7, 8}) {
        puts("Wrong tray order after applying the saved rows and folder rules");
        return Failed;
    }

    trayIni = ini;
    auto settings = LoadSettings(fs::path(ini).parent_path().parent_path());
    if (std::ranges::any_of(
            buttons, [](const auto& button) { return button.name.empty(); })) {
        IdentifyUnnamedTrayButtons(buttons);
    }
    std::ranges::sort(buttons, [rtl](const auto& a, const auto& b) {
        return rtl ? a.bounds.left < b.bounds.left
                   : a.bounds.left > b.bounds.left;
    });
    std::vector<size_t> positions;
    std::vector<bool> seen(settings.order.size());
    for (const auto& button : buttons) {
        auto label = Normalize(button.name);
        auto row = std::ranges::find_if(
            settings.order,
            [&](const auto& pattern) { return MatchesName(pattern, label); });
        size_t rank = row - settings.order.begin();
        if (row != settings.order.end()) {
            seen[rank] = true;
        }
        positions.push_back(rank);
    }
    size_t matched = std::ranges::count(seen, true);
    printf("Identified %zu of %zu configured rows among %zu tray buttons\n",
           matched, settings.order.size(), buttons.size());
    if (seen.empty() || matched != seen.size()) {
        return Inconclusive;
    }
    auto misplaced = std::ranges::is_sorted_until(positions);
    if (misplaced != positions.end()) {
        printf("Tray button %td should be closer to the system buttons\n",
               misplaced - positions.begin() + 1);
        return Failed;
    }
    return Passed;
}
#endif

Result CheckShellLayout(IUIAutomation* uia,
                        std::wstring_view id,
                        const wchar_t* ini,
                        const wchar_t* library) {
    const bool start =
        id == L"start-menu-all-apps" || id == L"start-menu-open-location";
    const bool explorer = id == L"file-explorer-remove-suffixes";
    const bool overflow = id == L"system-tray-folders";
    const bool trayOrder = id == L"system-tray-icon-order";
    HWND window = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (explorer || overflow) {
        auto cls = explorer ? L"CabinetWClass"
                            : L"TopLevelWindowForOverflowXamlIsland";
        window = nullptr;
        while ((window = FindWindowExW(nullptr, window, cls, nullptr))) {
            DWORD cloaked;
            if (IsWindowVisible(window) && !IsIconic(window) &&
                SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked,
                                                sizeof(cloaked))) &&
                !cloaked) {
                break;
            }
        }
        if (!window) {
            puts(explorer ? "No open Explorer window"
                          : "Tray overflow is closed");
            return Inconclusive;
        }
    } else if (start) {
        window = nullptr;
        while ((window = FindWindowExW(
                    nullptr, window, L"Windows.UI.Core.CoreWindow", nullptr))) {
            DWORD pid;
            GetWindowThreadProcessId(window, &pid);
            HANDLE process =
                OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!process) {
                continue;
            }
            wchar_t path[MAX_PATH];
            DWORD size = ARRAYSIZE(path);
            bool found =
                QueryFullProcessImageNameW(process, 0, path, &size) &&
                fs::path(path).filename() == L"StartMenuExperienceHost.exe";
            CloseHandle(process);
            if (found) {
                break;
            }
        }
    }
    RECT bounds{};
    if (!window || !GetWindowRect(window, &bounds)) {
        return Inconclusive;
    }

    HWND target = id == L"start-menu-open-location"
                      ? FindWindowW(L"Shell_TrayWnd", nullptr)
                      : window;
    DWORD pid;
    if (!target || !GetWindowThreadProcessId(target, &pid)) {
        return Inconclusive;
    }
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return Inconclusive;
    }
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool loaded = false;
    for (BOOL ok = Module32FirstW(snapshot, &entry); ok;
         ok = Module32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szModule, library) == 0) {
            loaded = true;
            break;
        }
    }
    CloseHandle(snapshot);
    if (!loaded) {
        puts("Configured DLL is absent from the shell process");
        return Failed;
    }

    HWND host = start || explorer
                    ? window
                    : FindWindowExW(
                          window, nullptr,
                          L"Windows.UI.Composition.DesktopWindowContentBridge",
                          nullptr);
    ComPtr<IUIAutomationElement> root;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> condition;
    ComPtr<IUIAutomationElementArray> elements;
    if (!host || FAILED(uia->ElementFromHandle(host, &root)) || !root ||
        FAILED(uia->CreateCacheRequest(&cache))) {
        return Inconclusive;
    }
    if ((explorer || overflow || trayOrder) &&
        FAILED(cache->AddProperty(UIA_NamePropertyId))) {
        return Inconclusive;
    }
    if (explorer || overflow) {
        VARIANT type{};
        type.vt = VT_I4;
        type.lVal =
            explorer ? UIA_TabItemControlTypeId : UIA_ButtonControlTypeId;
        if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, type,
                                                &condition))) {
            return Inconclusive;
        }
        if (explorer) {
            VARIANT selected{};
            selected.vt = VT_BOOL;
            selected.boolVal = VARIANT_TRUE;
            ComPtr<IUIAutomationCondition> active;
            ComPtr<IUIAutomationCondition> tab = condition;
            if (FAILED(uia->CreatePropertyCondition(
                    UIA_SelectionItemIsSelectedPropertyId, selected,
                    &active)) ||
                FAILED(uia->CreateAndCondition(tab.Get(), active.Get(),
                                               &condition))) {
                return Inconclusive;
            }
        }
    } else if (FAILED(uia->CreateTrueCondition(&condition))) {
        return Inconclusive;
    }
    for (auto property :
         {UIA_ClassNamePropertyId, UIA_AutomationIdPropertyId,
          UIA_BoundingRectanglePropertyId, UIA_IsOffscreenPropertyId}) {
        if (FAILED(cache->AddProperty(property))) {
            return Inconclusive;
        }
    }
    int count = 0;
    if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, condition.Get(),
                                       cache.Get(), &elements)) ||
        !elements || FAILED(elements->get_Length(&count))) {
        return Inconclusive;
    }
    if (explorer) {
        wchar_t mode[64];
        GetPrivateProfileStringW(L"Settings", L"suffixRemovalMode", L"", mode,
                                 ARRAYSIZE(mode), ini);
        if (count != 1 || wcscmp(mode, L"fileExplorerOnly") != 0) {
            puts("Requires a selected Explorer tab in File Explorer only mode");
            return Inconclusive;
        }
        ComPtr<IUIAutomationElement> tab;
        BSTR name = nullptr;
        BOOL offscreen = TRUE;
        if (FAILED(elements->GetElement(0, &tab)) || !tab ||
            FAILED(tab->get_CachedIsOffscreen(&offscreen)) || offscreen ||
            FAILED(tab->get_CachedName(&name)) || !name) {
            return Inconclusive;
        }
        std::wstring label(name);
        SysFreeString(name);
        wchar_t title[1024];
        HMODULE frame = LoadLibraryExW(
            L"explorerframe.dll", nullptr,
            LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!frame) {
            return Inconclusive;
        }
        wchar_t caption[256]{};
        LoadStringW(frame, 35104, caption, ARRAYSIZE(caption));
        FreeLibrary(frame);
        constexpr std::wstring_view placeholder = L"%1!ws!";
        std::wstring_view format(caption);
        if (!format.starts_with(placeholder) ||
            format.size() == placeholder.size() || label.empty() ||
            !GetWindowTextW(window, title, ARRAYSIZE(title))) {
            return Inconclusive;
        }
        if (title == label) {
            puts("Explorer caption matches the tab without its window suffix");
            return Passed;
        }
        label.append(format.substr(placeholder.size()));
        if (title == label) {
            puts("Explorer caption still has its window suffix");
            return Failed;
        }
        return Inconclusive;
    }
    RECT button{}, desktop{}, search{}, allApps{}, pinned{};
    bool combined = false;
    int folderTiles = 0;
    std::vector<TrayButton> trayButtons;
    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> item;
        if (FAILED(elements->GetElement(i, &item)) || !item) {
            continue;
        }
        BSTR className = nullptr, automationId = nullptr;
        item->get_CachedClassName(&className);
        item->get_CachedAutomationId(&automationId);
        std::wstring_view name(automationId ? automationId : L"");
        combined |= name == L"AllListHeading" || name == L"ViewSelectionButton";
        RECT rect{};
        BOOL offscreen = TRUE;
        if (SUCCEEDED(item->get_CachedIsOffscreen(&offscreen)) && !offscreen &&
            SUCCEEDED(item->get_CachedBoundingRectangle(&rect)) &&
            !IsRectEmpty(&rect)) {
            if (trayOrder && name == L"NotifyItemIcon") {
                BSTR label = nullptr;
                item->get_CachedName(&label);
                trayButtons.push_back({rect, label ? label : L""});
                SysFreeString(label);
            } else if (overflow && className &&
                       wcscmp(className, L"Button") == 0) {
                BSTR label = nullptr;
                item->get_CachedName(&label);
                bool matched = false;
                for (int index = 0; index < 100 && label && !matched; ++index) {
                    auto key = L"folders[" + std::to_wstring(index) + L"].name";
                    wchar_t folder[256];
                    matched = GetPrivateProfileStringW(
                                  L"Settings", key.c_str(), L"", folder,
                                  ARRAYSIZE(folder), ini) &&
                              wcscmp(folder, label) == 0;
                }
                SysFreeString(label);
                folderTiles += matched;
            } else if (name == L"StartButton") {
                button = rect;
            } else if (className &&
                       wcscmp(className, L"SystemTray.ShowDesktopButton") ==
                           0) {
                desktop = rect;
            } else if (name == L"SearchBoxToggleButton") {
                search = rect;
            } else if (name == L"AllListHeading") {
                allApps = rect;
            } else if (name == L"StartMenuPinnedList") {
                pinned = rect;
            }
        }
        SysFreeString(className);
        SysFreeString(automationId);
    }

#if __has_include("local@system-tray-icon-order.wh.cpp")
    if (trayOrder) {
        return CheckTrayOrder(
            ini, trayButtons,
            GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_LAYOUTRTL);
    }
#endif
    if (overflow) {
        printf("Visible configured folder tiles %d\n", folderTiles);
        return folderTiles ? Passed : Inconclusive;
    }
    if (start && combined) {
        puts("Combined Start layout detected");
    }
    UINT dpi = GetDpiForWindow(window);
    if (start) {
        DWORD cloaked = 0;
        if (!IsWindowVisible(window) ||
            FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked,
                                         sizeof(cloaked))) ||
            cloaked) {
            puts("Start is closed");
            return Inconclusive;
        }
        if (id == L"start-menu-open-location") {
            wchar_t monitor[256];
            POINT cursor;
            if (GetPrivateProfileIntW(L"Settings", L"monitor", 0, ini) ||
                GetPrivateProfileStringW(L"Settings", L"monitorInterfaceName",
                                         L"", monitor, ARRAYSIZE(monitor),
                                         ini) ||
                !GetCursorPos(&cursor) || IsRectEmpty(&search)) {
                return Inconclusive;
            }
            bool same = MonitorFromRect(&search, MONITOR_DEFAULTTONULL) ==
                        MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
            printf("Start on the cursor monitor %d\n", same);
            return same ? Passed : Failed;
        }
        if (!combined || IsRectEmpty(&search)) {
            return Inconclusive;
        }
        if (IsRectEmpty(&allApps)) {
            puts("All apps heading is not visible");
            return IsRectEmpty(&pinned) ? Inconclusive : Failed;
        }
        long gap = allApps.top - search.bottom;
        printf("All apps heading is %ld pixels below search\n", gap);
        return gap >= -1 && gap <= search.bottom - search.top &&
                       (IsRectEmpty(&pinned) || pinned.bottom <= search.bottom)
                   ? Passed
                   : Failed;
    }

    if (id == L"taskbar-start-button-position" && !IsRectEmpty(&button)) {
        long inset = button.left - bounds.left;
        printf("Start button left inset %ld pixels\n", inset);
        return inset >= 0 && inset < button.right - button.left ? Passed
                                                                : Failed;
    }
    if (IsRectEmpty(&desktop)) {
        return Inconclusive;
    }
    if (id == L"taskbar-tray-system-icon-tweaks") {
        int width = GetPrivateProfileIntW(L"Settings",
                                          L"showDesktopButtonWidth", 0, ini);
        if (!width) {
            return Inconclusive;
        }
        int expected = MulDiv(width, dpi, 96);
        long actual = desktop.right - desktop.left;
        printf("Show Desktop width %ld pixels, expected %d\n", actual,
               expected);
        return std::abs(actual - expected) <= 1 ? Passed : Failed;
    }
    if (id == L"windows-11-taskbar-styler") {
        wchar_t theme[128];
        GetPrivateProfileStringW(L"Settings", L"theme", L"", theme,
                                 ARRAYSIZE(theme), ini);
        if (wcscmp(theme, L"Matter") != 0) {
            return Inconclusive;
        }
        long top = desktop.top - bounds.top;
        long bottom = bounds.bottom - desktop.bottom;
        long right = bounds.right - desktop.right;
        printf("Matter tray insets %ld top, %ld bottom, %ld right\n", top,
               bottom, right);
        int vertical = MulDiv(5, dpi, 96);
        return std::abs(top - vertical) <= 1 &&
                       std::abs(bottom - vertical) <= 1 &&
                       std::abs(right - MulDiv(12, dpi, 96)) <= 1
                   ? Passed
                   : Failed;
    }
    return Inconclusive;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || !fs::path(argv[1]).is_absolute()) {
        puts("Pass the absolute path of a Windhawk mod INI file");
        return Failed;
    }
    auto ini = argv[1];
    auto name = fs::path(ini).stem().wstring();
    std::wstring_view id(name);
    if (id.starts_with(L"local@")) {
        id.remove_prefix(6);
    }
    wchar_t library[MAX_PATH];
    if (!GetPrivateProfileStringW(L"Mod", L"LibraryFileName", L"", library,
                                  ARRAYSIZE(library), ini) ||
        GetPrivateProfileIntW(L"Mod", L"Disabled", TRUE, ini)) {
        puts("Mod missing or disabled");
        return Failed;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        return Inconclusive;
    }
    ComPtr<IUIAutomation> uia;
    Result result = Inconclusive;
    if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr,
                                   CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia)))) {
        result = CheckShellLayout(uia.Get(), id, ini, library);
    }
    uia.Reset();
    CoUninitialize();
    return result;
}
