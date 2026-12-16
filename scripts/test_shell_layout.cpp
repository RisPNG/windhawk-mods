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

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

enum Result { Passed, Failed, Inconclusive };

Result CheckShellLayout(IUIAutomation* uia,
                        std::wstring_view id,
                        const wchar_t* ini,
                        const wchar_t* library) {
    const bool start =
        id == L"start-menu-all-apps" || id == L"start-menu-open-location";
    const bool explorer = id == L"file-explorer-remove-suffixes";
    const bool overflow = id == L"system-tray-folders";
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
    if (explorer || overflow) {
        VARIANT type{};
        type.vt = VT_I4;
        type.lVal =
            explorer ? UIA_TabItemControlTypeId : UIA_ButtonControlTypeId;
        if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, type,
                                                &condition)) ||
            FAILED(cache->AddProperty(UIA_NamePropertyId))) {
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
            if (overflow && className && wcscmp(className, L"Button") == 0) {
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
