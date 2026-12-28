#include <windows.h>

#include <commctrl.h>
#include <propsys.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <initguid.h>
#include <propkey.h>

#include <cstdio>
#include <filesystem>
#include <string_view>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

enum Result { Passed, Failed, Inconclusive };

Result CheckHotkeys(HMODULE mod, bool office) {
    auto registerKey = reinterpret_cast<decltype(&RegisterHotKey)>(
        GetProcAddress(mod, "RegisterHotKeyHook"));
    auto original = reinterpret_cast<decltype(&RegisterHotKey)*>(
        GetProcAddress(mod, "pOriginalRegisterHotKey"));
    auto onMessage =
        reinterpret_cast<HOOKPROC>(GetProcAddress(mod, "GetMessageProc"));
    if (!registerKey || !original || *original || !onMessage) {
        puts("Cannot isolate the mod's shortcut handlers");
        return Inconclusive;
    }

    *original = [](HWND, int, UINT, UINT) -> BOOL { return TRUE; };
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    DWORD thread = GetCurrentThreadId();
    auto hook = SetWindowsHookExW(WH_GETMESSAGE, onMessage, nullptr, thread);
    if (!hook) {
        printf("Could not attach to the private queue, error %lu\n",
               GetLastError());
        return Failed;
    }
    constexpr UINT officeModifiers =
        MOD_CONTROL | MOD_SHIFT | MOD_ALT | MOD_WIN;
    constexpr std::string_view officeKeys = "WTYOPDLXN ";
    bool passed = true;
    constexpr UINT combinations[] = {MOD_WIN, MOD_WIN | MOD_SHIFT,
                                     officeModifiers};
    for (UINT modifiers : combinations) {
        for (UINT key = 0; key <= 0xFF; ++key) {
            bool blocked =
                office ? modifiers == officeModifiers &&
                             (key == 0 ||
                              officeKeys.contains(static_cast<char>(key)))
                       : modifiers == MOD_WIN && key == 'F';
            for (UINT flags : {modifiers, modifiers | MOD_NOREPEAT}) {
                SetLastError(0);
                BOOL registered = registerKey(nullptr, 1, flags, key);
                if (blocked ? registered || GetLastError() !=
                                                ERROR_HOTKEY_ALREADY_REGISTERED
                            : !registered) {
                    printf("Unexpected registration for modifiers %u, key %u\n",
                           flags, key);
                    passed = false;
                }
            }
            LPARAM chord = MAKELPARAM(modifiers, key);
            if (!PostThreadMessageW(thread, WM_HOTKEY, 1, chord) ||
                !PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY,
                              PM_REMOVE) ||
                message.message != (blocked ? WM_NULL : WM_HOTKEY) ||
                (!blocked && message.lParam != chord)) {
                printf("Unexpected delivery for modifiers %u, key %u\n",
                       modifiers, key);
                passed = false;
            }
        }
    }
    UnhookWindowsHookEx(hook);
    if (passed) {
        puts("Startup registration and private hotkey queue checks passed");
    }
    return passed ? Passed : Failed;
}

Result CheckOpenWith(const wchar_t* path) {
    constexpr CLSID openWith = {0x09799AFB,
                                0xAD67,
                                0x11d1,
                                {0xAB, 0xCD, 0, 0xC0, 0x4F, 0xC3, 0x09, 0x36}};
    ComPtr<IShellExtInit> extension;
    ComPtr<IContextMenu2> context;
    ComPtr<IDataObject> data;
    auto pidl = ILCreateFromPathW(path);
    if (!pidl) {
        return Failed;
    }
    ComPtr<IShellFolder> folder;
    PCUITEMID_CHILD child;
    auto hr = SHBindToParent(pidl, IID_PPV_ARGS(&folder), &child);
    if (SUCCEEDED(hr)) {
        hr = folder->GetUIObjectOf(
            nullptr, 1, &child, IID_IDataObject, nullptr,
            reinterpret_cast<void**>(data.GetAddressOf()));
    }
    ILFree(pidl);
    if (FAILED(hr) ||
        FAILED(CoCreateInstance(openWith, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&extension))) ||
        FAILED(extension->Initialize(nullptr, data.Get(), nullptr)) ||
        FAILED(extension.As(&context))) {
        puts("Could not initialize the shell Open With handler");
        return Inconclusive;
    }

    wchar_t store[80]{};
    if (!LoadStringW(GetModuleHandleW(L"shell32.dll"), 0x1506, store,
                     ARRAYSIZE(store))) {
        puts("Shell has no Store command label");
        return Inconclusive;
    }

    auto menu = CreatePopupMenu();
    hr = context->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL);
    HMENU submenu = GetSubMenu(menu, 0);
    if (FAILED(hr) || !submenu) {
        puts("No Open With submenu for the text file");
        DestroyMenu(menu);
        return Inconclusive;
    }
    context->HandleMenuMsg(WM_INITMENUPOPUP, (WPARAM)submenu, 0);
    int commands = 0;
    bool found = false;
    for (int i = 0; i < GetMenuItemCount(submenu); ++i) {
        wchar_t label[256]{};
        if (GetMenuStringW(submenu, i, label, ARRAYSIZE(label),
                           MF_BYPOSITION)) {
            ++commands;
            found |= wcscmp(label, store) == 0;
        }
    }
    MENUITEMINFOW otherItem{};
    otherItem.cbSize = sizeof(otherItem);
    otherItem.fMask = MIIM_STRING;
    otherItem.dwTypeData = store;
    int count = GetMenuItemCount(menu);
    bool unrelatedItem = InsertMenuItemW(menu, count, TRUE, &otherItem) &&
                         GetMenuItemCount(menu) == count + 1;
    DestroyMenu(menu);
    printf("Open With has %d commands, Store %s\n", commands,
           found ? "present" : "absent");
    if (commands < 2) {
        return Inconclusive;
    }
    return !found && unrelatedItem ? Passed : Failed;
}

Result CheckWindow(const std::wstring_view id, const wchar_t* ini) {
    if (id == L"modernize-folder-picker-dialog") {
        static bool modern = false;
        static bool legacy = false;
        BROWSEINFOW info{};
        info.lpszTitle = L"Windhawk folder picker test";
        info.lpfn = [](HWND, UINT message, LPARAM, LPARAM) -> int {
            legacy |= message == BFFM_INITIALIZED;
            return 0;
        };
        auto timer = SetTimer(nullptr, 0, 200, [](HWND, UINT, UINT_PTR, DWORD) {
            EnumThreadWindows(
                GetCurrentThreadId(),
                [](HWND hwnd, LPARAM) -> BOOL {
                    wchar_t name[64]{};
                    GetClassNameW(hwnd, name, ARRAYSIZE(name));
                    if (wcscmp(name, L"#32770") == 0 && IsWindowVisible(hwnd)) {
                        modern |=
                            FindWindowExW(hwnd, nullptr, L"DUIViewWndClassName",
                                          nullptr) != nullptr;
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    }
                    return TRUE;
                },
                0);
        });
        if (!timer) {
            return Failed;
        }
        auto selected = SHBrowseForFolderW(&info);
        KillTimer(nullptr, timer);
        bool canceled = !selected;
        ILFree(selected);
        printf("Modern picker %d, classic picker %d\n", modern, legacy);
        return modern && !legacy && canceled ? Passed : Failed;
    }

    auto hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
                                nullptr, WS_POPUP, 100, 100, 160, 80, nullptr,
                                nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        printf("Could not create a test window, error %lu\n", GetLastError());
        return Failed;
    }
    Result result = Inconclusive;
    if (id == L"no-flash-window") {
        wchar_t mode[32];
        GetPrivateProfileStringW(L"Settings", L"mode", L"prevent", mode,
                                 ARRAYSIZE(mode), ini);
        if (wcscmp(mode, L"prevent") == 0) {
            FLASHWINFO flash{sizeof(flash), hwnd, FLASHW_ALL, 2, 0};
            BOOL simple = FlashWindow(hwnd, TRUE);
            BOOL extended = FlashWindowEx(&flash);
            printf("Inactive window flash requests intercepted %d, %d\n",
                   simple, extended);
            result = simple && extended ? Passed : Failed;
        } else {
            puts("Flashing is limited instead of prevented");
        }
    } else if (GetPrivateProfileIntW(L"Settings", L"SnapWindowsWhenDragging",
                                     TRUE, ini) &&
               GetPrivateProfileIntW(L"Settings", L"SnapWindowsDistance", 25,
                                     ini) > 0) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        MSG msg{};
        msg.hwnd = hwnd;
        msg.message = WM_NULL;
        DispatchMessageW(&msg);
        RECT work{};
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
            SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
            BOOL moved =
                SetWindowPos(hwnd, nullptr, work.left + 1, work.top + 120, 0, 0,
                             SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
            SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
            RECT rect{};
            if (moved && GetWindowRect(hwnd, &rect)) {
                printf("Gap after snapping from one pixel: %ld\n",
                       rect.left - work.left);
                result = rect.left == work.left ? Passed : Failed;
            }
            if (result == Passed &&
                GetPrivateProfileIntW(L"Settings", L"SlidingAnimation", TRUE,
                                      ini)) {
                constexpr UINT flags =
                    SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER;
                SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
                LONG released = work.left + 100;
                // The mod holds a dragged window to the cursor, which doesn't
                // move here, so restore the requested position after it.
                SUBCLASSPROC hold =
                    [](HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                       UINT_PTR, DWORD_PTR target) -> LRESULT {
                        auto result =
                            DefSubclassProc(hwnd, message, wParam, lParam);
                        auto pos = reinterpret_cast<WINDOWPOS*>(lParam);
                        if (message == WM_WINDOWPOSCHANGING &&
                            !(pos->flags & SWP_NOMOVE)) {
                            pos->x = *reinterpret_cast<const LONG*>(target);
                        }
                        return result;
                    };
                SetWindowSubclass(hwnd, hold, 1,
                                  reinterpret_cast<DWORD_PTR>(&released));
                for (int i = 0; i < 5; ++i) {
                    released += 20;
                    SetWindowPos(hwnd, nullptr, released, work.top + 120, 0, 0,
                                 flags);
                    Sleep(20);
                }
                // An update which doesn't move the window must not stop it
                // from sliding.
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                             flags | SWP_NOMOVE | SWP_FRAMECHANGED);
                RemoveWindowSubclass(hwnd, hold, 1);
                SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
                for (auto end = GetTickCount64() + 500;
                     GetTickCount64() < end; Sleep(10)) {
                    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                        DispatchMessageW(&msg);
                    }
                }
                result = GetWindowRect(hwnd, &rect) && rect.left > released
                             ? Passed
                             : Failed;
                printf("Slid after release: %ld\n", rect.left - released);
            }
        }
    } else {
        puts("Window snapping is disabled");
    }
    DestroyWindow(hwnd);
    return result;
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

    if (id == L"disable-feedback-hub-hotkey" ||
        id == L"disable-office-hotkeys") {
        auto path = fs::path(ini).parent_path() / L"64" / library;
        auto mod = LoadLibraryExW(
            path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) {
            printf("Could not load test library, error %lu\n", GetLastError());
            return Failed;
        }
        auto result = CheckHotkeys(mod, id == L"disable-office-hotkeys");
        FreeLibrary(mod);
        return result;
    }
    for (int i = 0; i < 50 && !GetModuleHandleW(library); ++i) {
        Sleep(100);
    }
    if (!GetModuleHandleW(library)) {
        puts("Configured mod library did not load in the test process");
        return Failed;
    }
    if (id == L"dot-hide" || id == L"remove-ms-store-open-with") {
        auto file = fs::current_path() / L"windhawk-sample.txt";
        auto handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            printf("Could not create a temporary file, error %lu\n",
                   GetLastError());
            return Failed;
        }
        CloseHandle(handle);
        Result result = Failed;
        if (id == L"dot-hide") {
            auto dir = fs::current_path() / L".windhawk-sample";
            if (fs::create_directory(dir)) {
                bool visibleFile = false;
                bool hiddenDir = false;
                WIN32_FIND_DATAW item{};
                auto find = FindFirstFileW(L"*", &item);
                if (find != INVALID_HANDLE_VALUE) {
                    do {
                        bool hidden =
                            item.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN;
                        visibleFile |=
                            file.filename() == item.cFileName && !hidden;
                        hiddenDir |= dir.filename() == item.cFileName && hidden;
                    } while (FindNextFileW(find, &item));
                    FindClose(find);
                }
                bool diskHidden =
                    GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_HIDDEN;
                fs::remove(dir);
                printf(
                    "Regular file visible %d, dot folder hidden %d, disk "
                    "attribute %d\n",
                    visibleFile, hiddenDir, diskHidden);
                result =
                    visibleFile && hiddenDir && !diskHidden ? Passed : Failed;
            }
        } else if (SUCCEEDED(
                       CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            result = CheckOpenWith(file.c_str());
            CoUninitialize();
        }
        fs::remove(file);
        return result;
    }
    if (id == L"explorer-details-better-file-sizes") {
        if (!GetPrivateProfileIntW(L"Settings", L"useIecTerms", FALSE, ini)) {
            puts("IEC size units disabled");
            return Inconclusive;
        }
        PROPVARIANT size{};
        size.vt = VT_UI8;
        size.uhVal.QuadPart = 1024 * 1024;
        wchar_t text[80]{};
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            return Failed;
        }
        auto hr = PSFormatForDisplay(PKEY_Size, size, PDFF_DEFAULT, text,
                                     ARRAYSIZE(text));
        CoUninitialize();
        if (FAILED(hr)) {
            printf("Formatting size failed with HRESULT %lx\n", hr);
            return Failed;
        }
        wprintf(L"One mebibyte formatted as %ls\n", text);
        return std::wstring_view(text).ends_with(L"MiB") ? Passed : Failed;
    }
    if (id == L"modernize-folder-picker-dialog" ||
        id == L"slick-window-arrangement" || id == L"no-flash-window") {
        auto original = GetThreadDesktop(GetCurrentThreadId());
        auto desktop = CreateDesktopW(
            (L"WindhawkTest" + std::to_wstring(GetCurrentProcessId())).c_str(),
            nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        if (!desktop || !SetThreadDesktop(desktop)) {
            printf("Cannot isolate test window, error %lu\n", GetLastError());
            if (desktop) {
                CloseDesktop(desktop);
            }
            return Inconclusive;
        }
        Result result = Failed;
        if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            result = CheckWindow(id, ini);
            CoUninitialize();
        }
        SetThreadDesktop(original);
        CloseDesktop(desktop);
        return result;
    }
    return Inconclusive;
}
