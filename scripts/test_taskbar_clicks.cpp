#define WH_MOD
#define WH_EDITING
#include <windhawk_utils.h>

#include <psapi.h>
#include <windowsx.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <unordered_map>

#if __has_include("local@pinned-items-double-click.wh.cpp")
namespace pinned {
ULONGLONG now = 1;
DWORD position = MAKELONG(12, 12);
#define GetTickCount64() now
#define GetMessagePos() position
#include "local@pinned-items-double-click.wh.cpp"
#undef GetMessagePos
#undef GetTickCount64

bool CheckDoubleClicks() {
    static int opened;
    int first = 2, second = 2, running = 1;
    CTaskBtnGroup_GetGroupType_Original = [](void* group) {
        return *static_cast<int*>(group);
    };
    CTaskListWnd__HandleClick_Original = [](void*, void*, int, int, int, int) {
        ++opened;
    };
    CTaskListWnd__HandleClick_Hook(nullptr, &first, 0, 0, 0, 0);
    CTaskListWnd__HandleClick_Hook(nullptr, &second, 0, 0, 0, 0);
    now += GetDoubleClickTime() + 1;
    CTaskListWnd__HandleClick_Hook(nullptr, &second, 0, 0, 0, 0);
    position = MAKELONG(12 + GetSystemMetrics(SM_CXDOUBLECLK) + 1, 12);
    CTaskListWnd__HandleClick_Hook(nullptr, &second, 0, 0, 0, 0);
    if (opened != 0)
        return false;
    ++now;
    CTaskListWnd__HandleClick_Hook(nullptr, &second, 0, 0, 0, 0);
    if (opened != 1)
        return false;
    CTaskListWnd__HandleClick_Hook(nullptr, &second, 0, 0, 0, 0);
    if (opened != 1)
        return false;
    CTaskListWnd__HandleClick_Hook(nullptr, &running, 0, 0, 0, 0);
    CTaskListWnd__HandleClick_Hook(nullptr, &second, 0, 3, 0, 0);
    return opened == 3;
}
}  // namespace pinned
#endif

#if __has_include("local@taskbar-button-click.wh.cpp")
namespace middle {
SHORT keys[256]{};
#define GetKeyState(key) keys[key]
#define GetCursorPos(point) \
    *(point) = POINT {}
#include "local@taskbar-button-click.wh.cpp"
#undef GetCursorPos
#undef GetKeyState

bool CheckMiddleClicks() {
    static int launches, closes, forced;
    static HWND closed;
    static void* items[2]{};
    int list, single = 1, pinned = 2, combined = 3;
    g_winVersion = WinVersion::Win11;
    g_settings.multipleItemsBehavior = MULTIPLE_ITEMS_BEHAVIOR_CLOSE_ALL;
    CImmersiveTaskItem_vftable = &list;
    CTaskBtnGroup_GetGroupType_Original = [](void* group) {
        return *static_cast<int*>(group);
    };
    CTaskBtnGroup_GetGroup_Original = [](void* group) { return group; };
    CTaskBtnGroup_GetNumItems_Original = [](void*) { return 2; };
    CTaskBtnGroup_GetTaskItem_Original = [](void*, int index) -> void* {
        return &items[index];
    };
    CWindowTaskItem_GetWindow_Original = [](void* item) {
        return static_cast<HWND>(item);
    };
    CTaskListWnd__SetActiveItem_Original = [](void*, void*, int) {};
    CTaskListWnd_HandleClick_Original = [](void* list, void* group, void*,
                                           void*) {
        CTaskListWnd__HandleClick_Hook(list, group, 0, 3, 0, 0);
        return 0L;
    };
    CTaskListWnd__HandleClick_Original = [](void*, void* group, int, int, int,
                                            int) {
        CTaskBand_Launch_Hook(nullptr, group, nullptr, 0);
    };
    CTaskBand_Launch_Original = [](void*, void*, void*, int) {
        ++launches;
        return 0L;
    };
    CTaskBand__EndTask_Original = [](void*, HWND, BOOL) { ++forced; };
    CTaskListWnd_ProcessJumpViewCloseWindow_Original = [](void*, HWND window,
                                                          void*, HMONITOR) {
        closed = window;
        ++closes;
    };

    CTaskListWnd_HandleClick_Hook(&list, &single, nullptr, nullptr);
    if (closes != 1 || closed != reinterpret_cast<HWND>(&items[0]))
        return false;
    CTaskListWnd_HandleClick_Hook(&list, &combined, nullptr, nullptr);
    if (closes != 2 || closed != nullptr)
        return false;
    g_settings.multipleItemsBehavior = MULTIPLE_ITEMS_BEHAVIOR_CLOSE_FOREGROUND;
    CTaskListWnd_HandleClick_Hook(&list, &combined, nullptr, nullptr);
    if (closes != 2)
        return false;
    CTaskListWnd__SetActiveItem_Hook(&list, &combined, 1);
    CTaskListWnd_HandleClick_Hook(&list, &combined, nullptr, nullptr);
    if (closes != 3 || closed != reinterpret_cast<HWND>(&items[1]))
        return false;
    CTaskListWnd_HandleClick_Hook(&list, &pinned, nullptr, nullptr);
    keys[VK_SHIFT] = -1;
    CTaskListWnd_HandleClick_Hook(&list, &single, nullptr, nullptr);
    return closes == 3 && launches == 2 && forced == 0;
}
}  // namespace middle
#endif

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || !std::filesystem::path(argv[1]).is_absolute()) {
        puts("Pass the absolute INI path for a Windhawk mod");
        return 1;
    }
    auto name = std::filesystem::path(argv[1]).stem();
    if (!name.native().starts_with(L"local@")) {
        puts("Only local taskbar click mods are covered");
        return 2;
    }
    if (GetPrivateProfileIntW(L"Mod", L"Disabled", TRUE, argv[1])) {
        puts("Mod missing or disabled");
        return 1;
    }
#if __has_include("local@pinned-items-double-click.wh.cpp")
    if (name == L"local@pinned-items-double-click") {
        bool passed = pinned::CheckDoubleClicks();
        printf("Isolated pinned-item double-click checks %s\n",
               passed ? "passed" : "failed");
        return passed ? 0 : 1;
    }
#endif
#if __has_include("local@taskbar-button-click.wh.cpp")
    if (name == L"local@taskbar-button-click") {
        bool passed = middle::CheckMiddleClicks();
        printf("Isolated single and grouped middle-click checks %s\n",
               passed ? "passed" : "failed");
        return passed ? 0 : 1;
    }
#endif
    puts("Missing local taskbar click source");
    return 2;
}
