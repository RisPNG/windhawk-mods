// ==WindhawkMod==
// @id              system-tray-icon-order
// @name            System Tray Icon Order
// @description     Keep selected app icons in order from the right of the Windows 11 system tray
// @version         0.2.0
// @author          Ris Peng
// @github          https://github.com/RisPNG
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -ladvapi32 -lole32 -loleaut32 -lruntimeobject
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# System Tray Icon Order

Under **Icon order**, enter one app name or tooltip per row, starting on the right. The first row goes next to the system buttons. Each subsequent row goes to the left of the previous one. To put Claude immediately to the left of ChatGPT, enter ChatGPT first and Claude second.

Save your settings to apply the order. Other visible app icons stay to the left in their existing order, so new icons can appear there without moving your chosen icons. Other hidden icons stay hidden. Windows still controls the clock and system buttons.

If you're upgrading from 0.1.0, reverse your rows to keep the same order within the group.

When a listed app starts or recreates its icon after an update, the mod brings it out of **Show hidden icons** and puts it back in its place. An app that's closed leaves no gap.

Names match the whole app name or tooltip, ignoring case and extra spaces. Use `*` for any number of characters and `?` for one. For example, `Discord*` also matches a tooltip that starts with Discord and includes a status. The first matching row wins. Icons in the same row keep their relative order. The mod skips a blank row and stops at 2 consecutive blank rows.

If [System Tray Folders](https://windhawk.net/mods/system-tray-folders) also matches an icon, the icon stays in its folder. This includes icons you added with **Add icon...**. Remove the folder assignment to show that icon on the taskbar.

Explorer saves moves as it does when you drag an icon. Removing a row or disabling the mod lets you move the icon yourself and leaves it in its last position.

To check the names Windows uses, set **Debug logging** to **Mod logs** under **Advanced** and save **Icon order**. Open **Show log output** to see each app name and tooltip.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- icons: [""]
  $name: Icon order
  $description: >-
    Start with the rightmost app icon and work left, one app name or tooltip per row. Other visible icons stay to the left. Use * and ? as wildcards. System Tray Folders takes priority.
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#undef GetCurrentTime

#include <winrt/Windows.Foundation.Collections.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

namespace fs = std::filesystem;
namespace wf = winrt::Windows::Foundation;

struct Settings {
    std::vector<std::wstring> order;
    std::vector<std::wstring> folderPatterns;
    std::vector<std::wstring> picks;

    bool operator==(const Settings&) const = default;
};

struct Icon {
    wf::IInspectable item;
    std::wstring app;
    std::wstring tip;
    std::wstring accessible;
};

struct InitialTooltip {
    winrt::weak_ref<wf::IInspectable> item;
    std::wstring text;
};

enum class Location { Taskbar, Overflow };

struct Move {
    size_t icon;
    Location location;
    UINT index;
};

// Shell_NotifyIcon uses 32-bit handles in WM_COPYDATA, including when the sender is a 64-bit app.
struct TrayNotification {
    DWORD signature;
    DWORD operation;
    DWORD size;
    DWORD window;
    UINT id;
    UINT flags;
};

std::mutex g_settingsMutex;
std::shared_ptr<const Settings> g_settings;
std::unordered_map<void*, InitialTooltip> g_initialTooltips;
UINT g_arrangeMessage;
winrt::handle g_stop;
winrt::handle g_reload;
winrt::handle g_iconsChanged;
winrt::handle g_worker;
thread_local bool g_moving;

std::wstring Normalize(std::wstring_view name) {
    std::wstring result;
    result.reserve(name.size());
    bool space = false;
    for (wchar_t c : name) {
        if (iswspace(c)) {
            space = !result.empty();
        } else {
            if (space) {
                result += L' ';
                space = false;
            }
            result += c;
        }
    }
    CharLowerBuffW(result.data(), static_cast<DWORD>(result.size()));
    return result;
}

bool MatchesName(std::wstring_view pattern, std::wstring_view name) {
    if (name.empty()) {
        return false;
    }
    std::wstring_view afterStar;
    std::wstring_view remaining;
    while (!name.empty()) {
        // System Tray Folders checks for an exact character first. If the name itself contains an asterisk, reversing these checks can hide an icon its folder won't accept.
        if (pattern.starts_with(L'?') || pattern.starts_with(name.front())) {
            pattern.remove_prefix(1);
            name.remove_prefix(1);
        } else if (pattern.starts_with(L'*')) {
            pattern.remove_prefix(1);
            afterStar = pattern;
            remaining = name;
        } else if (!remaining.empty()) {
            remaining.remove_prefix(1);
            pattern = afterStar;
            name = remaining;
        } else {
            return false;
        }
    }
    return pattern.find_first_not_of(L'*') == std::wstring_view::npos;
}

std::vector<Move> PlanMoves(const Settings& settings,
                            const std::vector<Icon>& icons,
                            size_t taskbarCount) {
    std::vector<Move> moves;
    std::vector<size_t> remaining;
    std::vector<std::vector<size_t>> rows(settings.order.size());
    UINT overflowCount = static_cast<UINT>(icons.size() - taskbarCount);

    for (size_t i = 0; i < icons.size(); ++i) {
        const auto& icon = icons[i];
        auto matches = [&](std::wstring_view pattern) {
            return MatchesName(pattern, icon.app) ||
                   MatchesName(pattern, icon.tip);
        };
        auto row =
            std::find_if(settings.order.begin(), settings.order.end(), matches);
        if (row != settings.order.end()) {
            const auto& key = icon.app.empty() ? icon.tip : icon.app;
            if (std::ranges::contains(settings.picks, key) ||
                std::ranges::any_of(
                    settings.folderPatterns, [&](const auto& pattern) {
                        return matches(pattern) ||
                               MatchesName(pattern, icon.accessible);
                    })) {
                if (i < taskbarCount) {
                    moves.push_back({i, Location::Overflow, overflowCount++});
                }
                continue;
            }
            rows[row - settings.order.begin()].push_back(i);
        }
        if (i < taskbarCount) {
            remaining.push_back(i);
        }
    }

    for (const auto& row : rows) {
        for (size_t i : std::views::reverse(row)) {
            if (i < taskbarCount) {
                if (remaining.back() == i) {
                    remaining.pop_back();
                    continue;
                }
                std::erase(remaining, i);
            }
            moves.push_back(
                {i, Location::Taskbar, static_cast<UINT>(remaining.size())});
        }
    }
    return moves;
}

constexpr PCWSTR kRegistryRoot = L"SOFTWARE\\Windhawk\\Engine\\";

Settings LoadSettings(const fs::path& engine) {
    auto loadPatterns = [](std::vector<std::wstring>& patterns, auto get) {
        for (int i = 0, blanks = 0; i < 500 && blanks < 2; ++i) {
            auto pattern = Normalize(get(i));
            if (pattern.empty()) {
                ++blanks;
            } else {
                blanks = 0;
                patterns.push_back(std::move(pattern));
            }
        }
    };
    Settings settings;
    loadPatterns(settings.order, [](int i) {
        return std::wstring(
            WindhawkUtils::StringSetting::make(L"icons[%d]", i).get());
    });
    if (settings.order.empty()) {
        return settings;
    }

    // Windhawk only exposes the calling mod's settings. Read the enabled copy of System Tray Folders, including its separate picker storage.
    for (PCWSTR id : {L"local@system-tray-folders", L"system-tray-folders"}) {
        auto read = [&](PCWSTR section, const std::wstring& name) {
            bool storage = wcscmp(section, L"LocalStorage") == 0;
            PCWSTR folder = storage ? L"ModsWritable" : L"Mods";
            WCHAR value[1024]{};
            if (!engine.empty()) {
                auto ini = engine / folder / (std::wstring(id) + L".ini");
                GetPrivateProfileStringW(section, name.c_str(), L"", value,
                                         ARRAYSIZE(value), ini.c_str());
            } else {
                auto key = std::wstring(kRegistryRoot) + folder + L"\\" + id;
                if (wcscmp(section, L"Mod") != 0) {
                    key += L"\\";
                    key += section;
                }
                DWORD type, size = sizeof(value);
                if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name.c_str(),
                                 RRF_RT_REG_DWORD | RRF_RT_REG_SZ, &type, value,
                                 &size) != ERROR_SUCCESS) {
                    return std::wstring{};
                }
                if (type == REG_DWORD) {
                    DWORD number;
                    memcpy(&number, value, sizeof(number));
                    return std::to_wstring(number);
                }
            }
            return std::wstring(value);
        };

        if (read(L"Mod", L"LibraryFileName").empty() ||
            read(L"Mod", L"Disabled") == L"1") {
            continue;
        }

        std::vector<std::wstring> folders;
        for (int i = 0, blanks = 0; i < 100 && blanks < 2; ++i) {
            auto prefix = L"folders[" + std::to_wstring(i) + L"].";
            auto name = Normalize(read(L"Settings", prefix + L"name"));
            size_t before = settings.folderPatterns.size();
            loadPatterns(settings.folderPatterns, [&](int j) {
                return read(L"Settings",
                            prefix + L"icons[" + std::to_wstring(j) + L"]");
            });
            if (name.empty() && before == settings.folderPatterns.size() &&
                Normalize(read(L"Settings", prefix + L"glyph")).empty()) {
                ++blanks;
                continue;
            }
            blanks = 0;
            if (name.empty()) {
                name = L"folder";
            }
            auto key = name;
            for (int suffix = 2; std::ranges::contains(folders, key);
                 ++suffix) {
                key = name + L"#" + std::to_wstring(suffix);
            }
            folders.push_back(std::move(key));
        }

        int count = _wtoi(read(L"LocalStorage", L"pickCount").c_str());
        for (int i = 0; i < count && i < 1000; ++i) {
            auto pick = read(L"LocalStorage", L"pick" + std::to_wstring(i));
            auto tab = pick.find(L'\t');
            if (tab != std::wstring::npos && tab + 1 < pick.size() &&
                std::ranges::contains(folders, pick.substr(0, tab))) {
                settings.picks.push_back(pick.substr(tab + 1));
            }
        }
    }
    return settings;
}

// These are WindowsUdk.UI.Shell interfaces from WindowsUdk.winmd. Query each version before using its methods. The promoted list is the 21st method on ITaskbarModel3.
constexpr winrt::guid kTaskbarModel3{"25e803a1-4a61-5f7c-9c25-aaee7cad794f"};
constexpr winrt::guid kTaskbarModel5{"22fe2d45-26c1-569c-b17e-42626ac39375"};
constexpr winrt::guid kTaskbarModel6{"67d74d37-abfc-54c9-91bd-cd40ba11db58"};
constexpr winrt::guid kIcon6{"d76cad80-3103-54f4-9abe-5f047cbfe85c"};

using GetTaskbarModel = HRESULT(WINAPI*)(void*, void**);
using WindowProc = LRESULT(WINAPI*)(void*, HWND, UINT, WPARAM, LPARAM, bool*);
using AddVisibleIcon = void(WINAPI*)(void*, void*);
using ModifyIcon = void(WINAPI*)(void*, TrayNotification*, bool);
using MoveIcon = HRESULT(WINAPI*)(void*, void*, Location, UINT);

void* g_componentHostVtable;
HMODULE g_taskbar;
GetTaskbarModel g_getTaskbarModel;
WindowProc g_windowProc;
AddVisibleIcon g_addVisibleIcon;
ModifyIcon g_modifyIcon;
MoveIcon g_moveIcon;

void ArrangeIcons(void* host, const Settings& settings) {
    wf::IUnknown model{nullptr};
    winrt::check_hresult(g_getTaskbarModel(host, winrt::put_abi(model)));
    if (!model) {
        return;
    }

    wf::IUnknown mover{nullptr};
    winrt::check_hresult(model.as(kTaskbarModel5, winrt::put_abi(mover)));

    using Getter = HRESULT(WINAPI*)(void*, void**);
    auto readName = [](const wf::IUnknown& object) {
        auto abi = winrt::get_abi(object);
        auto get = reinterpret_cast<Getter>((*static_cast<void***>(abi))[6]);
        winrt::hstring name;
        if (SUCCEEDED(get(abi, winrt::put_abi(name)))) {
            return Normalize(name);
        }
        return std::wstring{};
    };

    std::erase_if(g_initialTooltips,
                  [](const auto& entry) { return !entry.second.item.get(); });
    std::vector<Icon> icons;
    size_t taskbarCount = 0;
    for (auto location : {Location::Taskbar, Location::Overflow}) {
        bool visible = location == Location::Taskbar;
        wf::IUnknown source{nullptr};
        winrt::check_hresult(model.as(visible ? kTaskbarModel3 : kTaskbarModel6,
                                      winrt::put_abi(source)));
        auto table = *static_cast<void***>(winrt::get_abi(source));
        auto getIcons = reinterpret_cast<Getter>(table[visible ? 26 : 6]);
        wf::Collections::IVectorView<wf::IInspectable> view{nullptr};
        winrt::check_hresult(
            getIcons(winrt::get_abi(source), winrt::put_abi(view)));
        if (!view) {
            return;
        }

        UINT count = view.Size();
        icons.reserve(icons.size() + count);
        if (visible) {
            taskbarCount = count;
        }
        for (UINT i = 0; i < count; ++i) {
            auto item = view.GetAt(i);
            wf::IUnknown icon6{nullptr};
            std::wstring app;
            if (SUCCEEDED(item.as(kIcon6, winrt::put_abi(icon6)))) {
                app = readName(icon6);
            }
            auto tip = readName(item);
            // System Tray Folders also checks the accessible name. When a tooltip changes, Windows can prefix it with the original tooltip. A weak reference lets Explorer retire the icon when the app exits.
            auto [entry, added] =
                g_initialTooltips.try_emplace(winrt::get_abi(item));
            auto& initial = entry->second;
            std::wstring accessible;
            if (added) {
                initial = {winrt::make_weak(item), tip};
            } else if (!initial.text.empty() && initial.text != tip) {
                accessible =
                    tip.empty() ? initial.text : initial.text + L" " + tip;
            }
            Wh_Log(L"Icon: app=\"%s\" tooltip=\"%s\" taskbar=%d", app.c_str(),
                   tip.c_str(), visible);
            icons.push_back({std::move(item), std::move(app), std::move(tip),
                             std::move(accessible)});
        }
    }

    // A move invalidates both views. Keep the live icons alive and finish reading the lists before asking Explorer to move anything.
    auto moves = PlanMoves(settings, icons, taskbarCount);
    auto abi = winrt::get_abi(mover);
    auto moveIcon = reinterpret_cast<MoveIcon>((*static_cast<void***>(abi))[6]);
    for (const auto& move : moves) {
        g_moving = true;
        HRESULT hr = moveIcon(abi, winrt::get_abi(icons[move.icon].item),
                              move.location, move.index);
        g_moving = false;
        Wh_Log(L"Move icon %zu to %s index %u (0x%08X)", move.icon,
               move.location == Location::Taskbar ? L"taskbar" : L"overflow",
               move.index, static_cast<UINT>(hr));
        winrt::check_hresult(hr);
    }
}

LRESULT WINAPI WindowProcHook(void* tray,
                              HWND window,
                              UINT message,
                              WPARAM wParam,
                              LPARAM lParam,
                              bool* handled) {
    if (message == g_arrangeMessage) {
        std::shared_ptr<const Settings> settings;
        {
            std::lock_guard lock(g_settingsMutex);
            settings = g_settings;
        }
        if (settings && !settings->order.empty()) {
            // WndProc gets ITrayUI. GetTaskbarModel needs the adjacent ITrayComponentHost on the same TrayUI object.
            auto host = static_cast<void**>(tray) + 1;
            if (*host == g_componentHostVtable) {
                try {
                    ArrangeIcons(host, *settings);
                } catch (const winrt::hresult_error& error) {
                    Wh_Log(L"Explorer couldn't arrange the icons (0x%08X)",
                           static_cast<UINT>(error.code()));
                }
            } else {
                Wh_Log(L"Couldn't locate ITrayComponentHost");
            }
        }
        *handled = true;
        return 0;
    }
    if (message == WM_CREATE) {
        SetEvent(g_iconsChanged.get());
    }
    return g_windowProc(tray, window, message, wParam, lParam, handled);
}

void WINAPI AddVisibleIconHook(void* manager, void* icon) {
    g_addVisibleIcon(manager, icon);
    if (!g_moving) {
        SetEvent(g_iconsChanged.get());
    }
}

void WINAPI ModifyIconHook(void* manager, TrayNotification* data, bool add) {
    g_modifyIcon(manager, data, add);
    if (data->flags & NIF_TIP) {
        SetEvent(g_iconsChanged.get());
    }
}

HRESULT WINAPI MoveIconHook(void* model,
                            void* icon,
                            Location location,
                            UINT index) {
    HRESULT hr = g_moveIcon(model, icon, location, index);
    if (!g_moving && SUCCEEDED(hr)) {
        SetEvent(g_iconsChanged.get());
    }
    return hr;
}

DWORD WINAPI WatchTray(void*) {
    WCHAR path[32768];
    GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path,
                       ARRAYSIZE(path));
    auto mods = fs::path(path).parent_path().parent_path();
    fs::path engine;
    if (GetFileAttributesW(
            (mods / (std::wstring(WH_MOD_ID) + L".ini")).c_str()) !=
        INVALID_FILE_ATTRIBUTES) {
        engine = mods.parent_path();
    }

    HANDLE events[5] = {g_stop.get(), g_reload.get(), g_iconsChanged.get()};
    HKEY keys[5]{};
    constexpr DWORD firstWatch = 3;
    DWORD count = firstWatch;
    for (PCWSTR directory : {L"Mods", L"ModsWritable"}) {
        if (!engine.empty()) {
            HANDLE changed = FindFirstChangeNotificationW(
                (engine / directory).c_str(), FALSE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (changed != INVALID_HANDLE_VALUE) {
                events[count++] = changed;
            }
        } else {
            auto subkey = std::wstring(kRegistryRoot) + directory;
            HKEY key;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_NOTIFY,
                              &key) == ERROR_SUCCESS) {
                HANDLE changed = CreateEventW(nullptr, FALSE, TRUE, nullptr);
                if (changed) {
                    keys[count] = key;
                    events[count++] = changed;
                } else {
                    RegCloseKey(key);
                }
            }
        }
    }

    for (;;) {
        DWORD signal = WaitForMultipleObjects(count, events, FALSE, INFINITE);
        if (signal == WAIT_OBJECT_0 || signal == WAIT_FAILED) {
            break;
        }
        // Explorer can remove and add several icons during a single drag or app update. Let it finish before reading the two lists.
        if (WaitForSingleObject(g_stop.get(), 100) != WAIT_TIMEOUT) {
            break;
        }

        bool reload = false;
        bool arrange = false;
        for (DWORD i = 1; i < count; ++i) {
            if (WaitForSingleObject(events[i], 0) != WAIT_OBJECT_0 &&
                i != signal) {
                continue;
            }
            if (events[i] == g_iconsChanged.get()) {
                arrange = true;
                continue;
            }
            reload = true;
            if (events[i] == g_reload.get()) {
                arrange = true;
            } else if (keys[i]) {
                RegNotifyChangeKeyValue(
                    keys[i], TRUE,
                    REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET,
                    events[i], TRUE);
            } else {
                FindNextChangeNotification(events[i]);
            }
        }
        if (reload) {
            auto settings = std::make_shared<Settings>(LoadSettings(engine));
            std::lock_guard lock(g_settingsMutex);
            if (!g_settings || *settings != *g_settings) {
                g_settings = std::move(settings);
                arrange = true;
            }
        }
        if (arrange && g_settings && !g_settings->order.empty()) {
            HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
            DWORD process;
            if (tray && GetWindowThreadProcessId(tray, &process) &&
                process == GetCurrentProcessId()) {
                PostMessageW(tray, g_arrangeMessage, 0, 0);
            }
        }
    }
    for (DWORD i = firstWatch; i < count; ++i) {
        if (keys[i]) {
            RegCloseKey(keys[i]);
            CloseHandle(events[i]);
        } else {
            FindCloseChangeNotification(events[i]);
        }
    }
    return 0;
}

}  // namespace

BOOL Wh_ModInit() {
    g_arrangeMessage =
        RegisterWindowMessageW(L"Windhawk.ArrangeIcons." WH_MOD_ID);
    g_stop.attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    g_reload.attach(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    g_iconsChanged.attach(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!g_arrangeMessage || !g_stop || !g_reload || !g_iconsChanged) {
        return FALSE;
    }
    g_taskbar =
        LoadLibraryExW(L"taskbar.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!g_taskbar) {
        return FALSE;
    }

    WindhawkUtils::SYMBOL_HOOK taskbarDllHooks[] = {
        {
            {LR"(const TrayUI::`vftable'{for `ITrayComponentHost'})"},
            &g_componentHostVtable,
        },
        {
            {LR"(public: virtual long __cdecl TrayUI::GetTaskbarModel(struct IUnknown * *))"},
            &g_getTaskbarModel,
        },
        {
            {LR"(public: virtual __int64 __cdecl TrayUI::WndProc(struct HWND__ *,unsigned int,unsigned __int64,__int64,bool *))"},
            &g_windowProc,
            WindowProcHook,
        },
        {
            {LR"(private: void __cdecl NotificationAreaIconManager2::AddIconToVisibleCollection(struct winrt::WindowsUdk::UI::Shell::implementation::NotificationAreaIcon2 *))"},
            &g_addVisibleIcon,
            AddVisibleIconHook,
        },
        {
            {LR"(private: void __cdecl NotificationAreaIconManager2::ModifyIcon(struct _TRAYNOTIFYDATAW * const,bool))"},
            &g_modifyIcon,
            ModifyIconHook,
        },
        {
            {LR"(public: virtual int __cdecl winrt::impl::produce<struct winrt::WindowsUdk::UI::Shell::implementation::TaskbarModel,struct winrt::WindowsUdk::UI::Shell::ITaskbarModel5>::MoveNotificationAreaIcon(void *,int,unsigned int))"},
            &g_moveIcon,
            MoveIconHook,
        },
    };
    if (WindhawkUtils::HookSymbols(g_taskbar, taskbarDllHooks,
                                   ARRAYSIZE(taskbarDllHooks))) {
        g_worker.attach(
            CreateThread(nullptr, 0, WatchTray, nullptr, 0, nullptr));
    }
    if (!g_worker) {
        FreeLibrary(g_taskbar);
        return FALSE;
    }
    return TRUE;
}

void Wh_ModAfterInit() {
    SetEvent(g_reload.get());
}

void Wh_ModSettingsChanged() {
    SetEvent(g_reload.get());
}

void Wh_ModBeforeUninit() {
    SetEvent(g_stop.get());
    WaitForSingleObject(g_worker.get(), INFINITE);
}

void Wh_ModUninit() {
    FreeLibrary(g_taskbar);
}
