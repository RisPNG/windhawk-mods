// ==WindhawkMod==
// @id              desktop-media
// @name            Desktop Media
// @description     Adds desktop links for mounted drives and removes them when the drives are disconnected
// @version         1.0.0
// @author          Ris Peng
// @github          https://github.com/RisPNG
// @include         windhawk.exe
// @compilerOptions -lole32 -lshell32 -luuid -ladvapi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Desktop Media

Adds a desktop link for each selected drive with readable media. The name contains the volume label and drive letter. The link is removed when the media is removed, the drive is disconnected, or the mod stops.

Choose the drive types and drive letters to include in Windhawk settings. Shortcut mode creates Windows shortcuts. Junction mode creates NTFS directory junctions to local drives. The maximized option applies to shortcuts.

The tray icon opens Windhawk for settings. Its Exit command stops Desktop Media for the current run. Disable and enable the mod in Windhawk to start it again.

When diagnostic logging is enabled, the mod writes to `debug.log` in its Windhawk storage directory.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- linkMode: shortcut
  $name: Link mode
  $options:
  - shortcut: Shortcut
  - junction: Junction
- removable: true
  $name: Removable drives
- fixed: true
  $name: Fixed drives
- network: true
  $name: Network drives
- optical: true
  $name: CD and DVD drives
- ramDisk: true
  $name: RAM disks
- ignoredDrives: ""
  $name: Drive letters to ignore
  $description: Enter the letters of any drives to skip, for example C, D, E.
- showTrayIcon: true
  $name: Show tray icon
- saveIconPositions: true
  $name: Save icon positions
  $description: Restores the last desktop position for each drive letter when it returns.
- enableDebugLog: false
  $name: Enable debug log
- showMaximized: false
  $name: Open shortcuts maximized
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <dbt.h>
#include <exdisp.h>
#include <shlguid.h>
#include <shlobj.h>
#include <winioctl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

using Microsoft::WRL::ComPtr;

constexpr wchar_t kWindowClass[] = L"Windhawk.DesktopMedia";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT_PTR kScanTimer = 1;
constexpr UINT_PTR kPositionTimer = 2;
constexpr UINT kTrayIcon = 1;
constexpr UINT kOptionsCommand = 1;
constexpr UINT kExitCommand = 2;

struct DriveTypeOption {
    const wchar_t* setting;
    const wchar_t* fallbackLabel;
};

constexpr std::array<DriveTypeOption, 5> kDriveTypes{{
    {L"removable", L"Removable Disk"},
    {L"fixed", L"Local Disk"},
    {L"network", L"Network Drive"},
    {L"optical", L"CD-ROM"},
    {L"ramDisk", L"RAM Disk"},
}};

struct Settings {
    std::array<bool, kDriveTypes.size()> driveTypes;
    DWORD ignoredDrives;
    bool junction;
    bool showTrayIcon;
    bool saveIconPositions;
    bool enableDebugLog;
    bool showMaximized;
};

struct LinkIdentity {
    DWORD volumeSerial;
    DWORD indexHigh;
    DWORD indexLow;
    DWORD creationHigh;
    DWORD creationLow;

    bool operator==(const LinkIdentity&) const = default;
};

struct Drive {
    std::wstring path;
    LinkIdentity identity{};
    std::optional<POINT> position;
    bool maximized = false;
    int positionAttempts = 0;
};

struct DesktopMedia {
    Settings settings{};
    std::wstring desktopPath;
    std::wstring logPath;
    std::array<Drive, 26> drives;
    UINT taskbarCreated;
    bool trayVisible = false;
};

HANDLE g_stopEvent;
HANDLE g_settingsEvent;
HANDLE g_worker;
std::atomic<HWND> g_window;
bool g_toolLauncher;
HANDLE g_toolMutex;

Settings LoadSettings() {
    Settings settings{};
    for (size_t i = 0; i < kDriveTypes.size(); ++i) {
        settings.driveTypes[i] = Wh_GetIntSetting(kDriveTypes[i].setting) != 0;
    }

    PCWSTR ignoredDrives = Wh_GetStringSetting(L"ignoredDrives");
    for (wchar_t letter : std::wstring_view(ignoredDrives)) {
        if (letter >= L'a' && letter <= L'z') {
            letter -= L'a' - L'A';
        }
        if (letter >= L'A' && letter <= L'Z') {
            settings.ignoredDrives |= 1u << (letter - L'A');
        }
    }
    Wh_FreeStringSetting(ignoredDrives);

    PCWSTR linkMode = Wh_GetStringSetting(L"linkMode");
    settings.junction = std::wstring_view(linkMode) == L"junction";
    Wh_FreeStringSetting(linkMode);

    settings.showTrayIcon = Wh_GetIntSetting(L"showTrayIcon") != 0;
    settings.saveIconPositions = Wh_GetIntSetting(L"saveIconPositions") != 0;
    settings.enableDebugLog = Wh_GetIntSetting(L"enableDebugLog") != 0;
    settings.showMaximized = Wh_GetIntSetting(L"showMaximized") != 0;
    return settings;
}

void LogEvent(const DesktopMedia& media, const wchar_t* event, wchar_t letter) {
    if (!media.settings.enableDebugLog || media.logPath.empty()) {
        return;
    }

    FILE* log = _wfopen(media.logPath.c_str(), L"a, ccs=UTF-8");
    if (log) {
        SYSTEMTIME timestamp;
        GetLocalTime(&timestamp);
        fwprintf(log, L"%04u-%02u-%02u %02u:%02u:%02u %ls %lc\n",
                 timestamp.wYear, timestamp.wMonth, timestamp.wDay,
                 timestamp.wHour, timestamp.wMinute, timestamp.wSecond, event,
                 letter ? letter : L' ');
        fclose(log);
    }
}

std::optional<LinkIdentity> GetLinkIdentity(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) {
        return {};
    }
    return LinkIdentity{
        info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
        info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime};
}

bool WriteShortcut(const std::wstring& path,
                   const wchar_t* root,
                   bool maximized) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                      CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link->SetPath(root)) &&
           SUCCEEDED(link->SetWorkingDirectory(root)) &&
           SUCCEEDED(link->SetShowCmd(maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL)) &&
           SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Save(path.c_str(), TRUE));
}

std::optional<LinkIdentity> CreateDriveLink(const DesktopMedia& media,
                                            const std::wstring& path,
                                            const wchar_t* root,
                                            UINT type) {
    if (media.settings.junction) {
        if (type == DRIVE_REMOTE || !CreateDirectoryW(path.c_str(), nullptr)) {
            return {};
        }

        struct {
            DWORD tag;
            WORD dataLength;
            WORD reserved;
            WORD targetOffset;
            WORD targetLength;
            WORD displayOffset;
            WORD displayLength;
            wchar_t target[8];
            wchar_t display[4];
        } junction{
            IO_REPARSE_TAG_MOUNT_POINT, 0, 0, 0, 0, 0, 0,
            {L'\\', L'?', L'?', L'\\', root[0], L':', L'\\', 0},
            {root[0], L':', L'\\', 0},
        };
        junction.dataLength = sizeof(junction) - offsetof(decltype(junction), targetOffset);
        junction.targetLength = sizeof(junction.target) - sizeof(wchar_t);
        junction.displayOffset = sizeof(junction.target);
        junction.displayLength = sizeof(junction.display) - sizeof(wchar_t);

        std::optional<LinkIdentity> identity;
        HANDLE file = CreateFileW(
            path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
            nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD bytesReturned;
            identity = GetLinkIdentity(file);
            if (!identity ||
                !DeviceIoControl(file, FSCTL_SET_REPARSE_POINT, &junction,
                                 sizeof(junction), nullptr, 0, &bytesReturned,
                                 nullptr)) {
                identity.reset();
            }
            CloseHandle(file);
        }
        if (!identity) {
            RemoveDirectoryW(path.c_str());
        }
        return identity;
    }

    wchar_t stagingPath[MAX_PATH];
    if (!GetTempFileNameW(media.desktopPath.c_str(), L"wdm", 0, stagingPath)) {
        return {};
    }

    std::optional<LinkIdentity> identity;
    if (WriteShortcut(stagingPath, root, media.settings.showMaximized)) {
        HANDLE file = CreateFileW(stagingPath, FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                                  nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            identity = GetLinkIdentity(file);
            CloseHandle(file);
        }
        if (identity && MoveFileW(stagingPath, path.c_str())) {
            return identity;
        }
    }

    DeleteFileW(stagingPath);
    return {};
}

bool RemoveDriveLink(DesktopMedia& media, size_t index) {
    auto& drive = media.drives[index];
    if (drive.path.empty()) {
        return true;
    }

    wchar_t letter = static_cast<wchar_t>(L'A' + index);
    HANDLE file = CreateFileW(
        drive.path.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            LogEvent(media, L"Could not open desktop link for removal", letter);
            return false;
        }
    } else {
        auto identity = GetLinkIdentity(file);
        FILE_DISPOSITION_INFO deletion{TRUE};
        bool removed = identity &&
                       (*identity != drive.identity ||
                        SetFileInformationByHandle(file, FileDispositionInfo,
                                                   &deletion, sizeof(deletion)));
        CloseHandle(file);
        if (!removed) {
            LogEvent(media, L"Could not remove desktop link", letter);
            return false;
        }
    }

    wchar_t linkKey[] = L"link.A";
    wchar_t idKey[] = L"identity.A";
    linkKey[5] = idKey[9] = letter;
    Wh_DeleteValue(linkKey);
    Wh_DeleteValue(idKey);
    LogEvent(media, L"Removed desktop link", letter);
    drive.path.clear();
    drive.positionAttempts = 0;
    return true;
}

ComPtr<IFolderView> GetDesktopView() {
    ComPtr<IShellWindows> windows;
    ComPtr<IDispatch> dispatch;
    ComPtr<IServiceProvider> provider;
    ComPtr<IShellBrowser> browser;
    ComPtr<IShellView> shellView;
    ComPtr<IFolderView> folderView;
    VARIANT desktop{};
    desktop.vt = VT_I4;
    desktop.lVal = CSIDL_DESKTOP;
    VARIANT empty{};
    long shellWindow;

    if (SUCCEEDED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&windows))) &&
        windows->FindWindowSW(&desktop, &empty, SWC_DESKTOP, &shellWindow,
                              SWFO_NEEDDISPATCH, &dispatch) == S_OK &&
        dispatch &&
        SUCCEEDED(dispatch.As(&provider)) &&
        SUCCEEDED(provider->QueryService(SID_STopLevelBrowser,
                                         IID_PPV_ARGS(&browser))) &&
        SUCCEEDED(browser->QueryActiveShellView(&shellView))) {
        shellView.As(&folderView);
    }
    return folderView;
}

bool SetOrSavePosition(DesktopMedia& media,
                       IFolderView* view,
                       size_t index,
                       const std::wstring& path,
                       bool restore) {
    if (!view) {
        return false;
    }

    PIDLIST_ABSOLUTE item;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr))) {
        return false;
    }
    std::unique_ptr<ITEMIDLIST, decltype(&CoTaskMemFree)> ownedItem(item, CoTaskMemFree);
    PCUITEMID_CHILD child = ILFindLastID(item);
    POINT point;
    if (FAILED(view->GetItemPosition(child, &point))) {
        return false;
    }

    auto& drive = media.drives[index];
    if (restore) {
        if (view->GetAutoArrange() != S_FALSE) {
            return true;
        }
        return SUCCEEDED(view->SelectAndPositionItems(
            1, &child, &*drive.position, SVSI_POSITIONITEM));
    }

    if (!drive.position || point.x != drive.position->x || point.y != drive.position->y) {
        drive.position = point;
        wchar_t key[] = L"position.A";
        key[9] = static_cast<wchar_t>(L'A' + index);
        Wh_SetBinaryValue(key, &point, sizeof(point));
    }
    return true;
}

void ClearDriveLinks(DesktopMedia& media) {
    auto view = media.settings.saveIconPositions ? GetDesktopView() : nullptr;
    for (size_t i = 0; i < media.drives.size(); ++i) {
        auto& drive = media.drives[i];
        if (!drive.path.empty()) {
            if (view && !drive.positionAttempts) {
                SetOrSavePosition(media, view.Get(), i, drive.path, false);
            }
            RemoveDriveLink(media, i);
        }
    }
}

void SyncDrives(HWND window, DesktopMedia& media, DWORD disconnected = 0) {
    DWORD connected = GetLogicalDrives();
    ComPtr<IFolderView> view;
    if (media.settings.saveIconPositions) {
        view = GetDesktopView();
    }

    for (size_t i = 0; i < media.drives.size(); ++i) {
        auto& drive = media.drives[i];
        wchar_t letter = static_cast<wchar_t>(L'A' + i);
        wchar_t root[] = {letter, L':', L'\\', 0};
        DWORD bit = 1u << i;
        std::wstring path;
        UINT type = DRIVE_UNKNOWN;
        if ((connected & bit) && !(disconnected & bit) &&
            !(media.settings.ignoredDrives & bit)) {
            type = GetDriveTypeW(root);
            if (type >= DRIVE_REMOVABLE && type <= DRIVE_RAMDISK &&
                media.settings.driveTypes[type - DRIVE_REMOVABLE]) {
                wchar_t label[MAX_PATH + 1];
                if (GetVolumeInformationW(root, label, ARRAYSIZE(label), nullptr,
                                          nullptr, nullptr, nullptr, 0)) {
                    std::wstring name = label[0] ? label : kDriveTypes[type - DRIVE_REMOVABLE].fallbackLabel;
                    for (wchar_t& c : name) {
                        if (c < L' ' || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos) {
                            c = L'_';
                        }
                    }
                    path = media.desktopPath + L"\\" + name + L" (" + letter + L")";
                    if (!media.settings.junction) {
                        path += L".lnk";
                    }
                }
            }
        }

        if (!drive.path.empty()) {
            if (!drive.positionAttempts) {
                SetOrSavePosition(media, view.Get(), i, drive.path, false);
            }
            bool sameLink = drive.path == path &&
                            (media.settings.junction ||
                             drive.maximized == media.settings.showMaximized);
            if (sameLink || !RemoveDriveLink(media, i)) {
                continue;
            }
        }
        if (path.empty()) {
            continue;
        }

        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!media.settings.junction && view) {
                ComPtr<IShellLinkW> link;
                ComPtr<IPersistFile> file;
                wchar_t target[MAX_PATH]{};
                if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                               CLSCTX_INPROC_SERVER,
                                               IID_PPV_ARGS(&link))) &&
                    SUCCEEDED(link.As(&file)) &&
                    SUCCEEDED(file->Load(path.c_str(), STGM_READ)) &&
                    SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr,
                                            SLGP_RAWPATH)) &&
                    CompareStringOrdinal(target, -1, root, -1, TRUE) == CSTR_EQUAL) {
                    SetOrSavePosition(media, view.Get(), i, path, false);
                }
            }
            continue;
        }

        auto identity = CreateDriveLink(media, path, root, type);
        if (!identity) {
            LogEvent(media, L"Could not create desktop link", letter);
            continue;
        }

        drive.identity = *identity;
        drive.path = std::move(path);
        drive.maximized = media.settings.showMaximized;
        wchar_t linkKey[] = L"link.A";
        wchar_t idKey[] = L"identity.A";
        linkKey[5] = idKey[9] = letter;
        Wh_SetBinaryValue(idKey, &drive.identity, sizeof(drive.identity));
        Wh_SetStringValue(linkKey, drive.path.c_str());
        LogEvent(media, L"Created desktop link", letter);
        if (media.settings.saveIconPositions && drive.position) {
            drive.positionAttempts = 8;
            SetTimer(window, kPositionTimer, 250, nullptr);
        }
    }
}

void UpdateTrayIcon(HWND window, DesktopMedia& media) {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = kTrayIcon;
    if (media.trayVisible && !media.settings.showTrayIcon) {
        Shell_NotifyIconW(NIM_DELETE, &icon);
        media.trayVisible = false;
    } else if (!media.trayVisible && media.settings.showTrayIcon) {
        icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        icon.uCallbackMessage = kTrayMessage;
        SHSTOCKICONINFO stockIcon{};
        stockIcon.cbSize = sizeof(stockIcon);
        if (SUCCEEDED(SHGetStockIconInfo(SIID_DRIVEFIXED, SHGSI_ICON | SHGSI_SMALLICON,
                                         &stockIcon))) {
            icon.hIcon = stockIcon.hIcon;
        } else {
            icon.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        }
        wcscpy_s(icon.szTip, L"Desktop Media");
        media.trayVisible = Shell_NotifyIconW(NIM_ADD, &icon);
        if (stockIcon.hIcon) {
            DestroyIcon(stockIcon.hIcon);
        }
    }
}

LRESULT CALLBACK DesktopMediaWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* media = reinterpret_cast<DesktopMedia*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!media) {
        return DefWindowProcW(window, message, wParam, lParam);
    }

    if (message == media->taskbarCreated) {
        media->trayVisible = false;
        UpdateTrayIcon(window, *media);
        return 0;
    }

    switch (message) {
        case WM_TIMER:
            if (wParam == kScanTimer) {
                SyncDrives(window, *media);
                UpdateTrayIcon(window, *media);
            } else if (wParam == kPositionTimer) {
                bool pending = false;
                if (media->settings.saveIconPositions) {
                    auto view = GetDesktopView();
                    for (size_t i = 0; i < media->drives.size(); ++i) {
                        auto& drive = media->drives[i];
                        if (drive.positionAttempts &&
                            SetOrSavePosition(*media, view.Get(), i, drive.path, true)) {
                            drive.positionAttempts = 0;
                        }
                        if (drive.positionAttempts && --drive.positionAttempts) {
                            pending = true;
                        }
                    }
                } else {
                    for (auto& drive : media->drives) {
                        drive.positionAttempts = 0;
                    }
                }
                if (!pending) {
                    KillTimer(window, kPositionTimer);
                }
            }
            return 0;

        case WM_DEVICECHANGE:
            if ((wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE) &&
                lParam && reinterpret_cast<const DEV_BROADCAST_HDR*>(lParam)->dbch_devicetype == DBT_DEVTYP_VOLUME) {
                auto* volume = reinterpret_cast<const DEV_BROADCAST_VOLUME*>(lParam);
                LogEvent(*media, wParam == DBT_DEVICEARRIVAL ? L"Volume arrived" : L"Volume removed", 0);
                SyncDrives(window, *media,
                           wParam == DBT_DEVICEREMOVECOMPLETE ? volume->dbcv_unitmask : 0);
            }
            return TRUE;

        case kTrayMessage: {
            UINT command = lParam == WM_LBUTTONDBLCLK ? kOptionsCommand : 0;
            if (lParam == WM_RBUTTONUP) {
                HMENU menu = CreatePopupMenu();
                if (menu) {
                    AppendMenuW(menu, MF_STRING, kOptionsCommand, L"&Options...");
                    AppendMenuW(menu, MF_STRING, kExitCommand, L"E&xit");
                    SetMenuDefaultItem(menu, kOptionsCommand, FALSE);
                    POINT cursor;
                    GetCursorPos(&cursor);
                    SetForegroundWindow(window);
                    command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                             cursor.x, cursor.y, 0, window, nullptr);
                    DestroyMenu(menu);
                    PostMessageW(window, WM_NULL, 0, 0);
                }
            }

            if (command == kOptionsCommand) {
                wchar_t windhawkPath[MAX_PATH];
                DWORD length = GetModuleFileNameW(nullptr, windhawkPath, ARRAYSIZE(windhawkPath));
                if (length && length < ARRAYSIZE(windhawkPath)) {
                    ShellExecuteW(window, L"open", windhawkPath, L"-run-ui", nullptr, SW_SHOWNORMAL);
                }
            } else if (command == kExitCommand) {
                PostQuitMessage(0);
            }
            return 0;
        }

        case WM_CLOSE:
            PostQuitMessage(0);
            return 0;

        case WM_ENDSESSION:
            if (wParam) {
                ClearDriveLinks(*media);
                PostQuitMessage(0);
            }
            return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

DWORD WINAPI RunDesktopMedia(void*) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        return 1;
    }

    PWSTR desktopPath;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktopPath))) {
        CoUninitialize();
        return 1;
    }
    DesktopMedia media{};
    media.desktopPath = desktopPath;
    CoTaskMemFree(desktopPath);
    wchar_t storagePath[MAX_PATH];
    if (Wh_GetModStoragePath(storagePath, ARRAYSIZE(storagePath))) {
        media.logPath = std::wstring(storagePath) + L"\\debug.log";
    }
    media.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    media.settings = LoadSettings();
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, nullptr);

    for (size_t i = 0; i < media.drives.size(); ++i) {
        auto& drive = media.drives[i];
        wchar_t letter = static_cast<wchar_t>(L'A' + i);
        wchar_t linkKey[] = L"link.A";
        wchar_t idKey[] = L"identity.A";
        wchar_t positionKey[] = L"position.A";
        linkKey[5] = idKey[9] = positionKey[9] = letter;
        wchar_t path[MAX_PATH * 2];
        if (Wh_GetStringValue(linkKey, path, ARRAYSIZE(path)) &&
            Wh_GetBinaryValue(idKey, &drive.identity, sizeof(drive.identity)) ==
                sizeof(drive.identity)) {
            drive.path = path;
            drive.maximized = Wh_GetIntValue(L"lastMaximized", 0) != 0;
        }

        POINT point;
        if (Wh_GetBinaryValue(positionKey, &point, sizeof(point)) == sizeof(point)) {
            drive.position = point;
        } else {
            wchar_t legacyValue[] = {letter, 0};
            wchar_t location[32];
            DWORD bytes = sizeof(location);
            if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\DesktopMedia\\IconPos",
                             legacyValue, RRF_RT_REG_SZ, nullptr, location,
                             &bytes) == ERROR_SUCCESS &&
                swscanf(location, L"%ld,%ld", &point.x, &point.y) == 2) {
                drive.position = point;
            }
        }
    }

    HMODULE module;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<PCWSTR>(&DesktopMediaWindowProc), &module)) {
        CoUninitialize();
        return 1;
    }
    WNDCLASSW windowClass{};
    windowClass.style = CS_DBLCLKS;
    windowClass.lpfnWndProc = DesktopMediaWindowProc;
    windowClass.hInstance = module;
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassW(&windowClass)) {
        CoUninitialize();
        return 1;
    }

    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"Desktop Media",
                                  WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                  module, &media);
    if (window) {
        g_window = window;
        UpdateTrayIcon(window, media);
        SyncDrives(window, media);
        Wh_SetIntValue(L"lastMaximized", media.settings.showMaximized);
        SetTimer(window, kScanTimer, 4000, nullptr);
        const HANDLE events[] = {g_stopEvent, g_settingsEvent};
        bool running = true;
        while (running) {
            switch (MsgWaitForMultipleObjectsEx(ARRAYSIZE(events), events, INFINITE,
                                                QS_ALLINPUT, MWMO_INPUTAVAILABLE)) {
                case WAIT_OBJECT_0 + 1:
                    media.settings = LoadSettings();
                    UpdateTrayIcon(window, media);
                    SyncDrives(window, media);
                    Wh_SetIntValue(L"lastMaximized", media.settings.showMaximized);
                    break;

                case WAIT_OBJECT_0 + 2: {
                    MSG message;
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                        if (message.message == WM_QUIT) {
                            running = false;
                            break;
                        }
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                    break;
                }

                default:
                    running = false;
                    break;
            }
        }

        KillTimer(window, kScanTimer);
        KillTimer(window, kPositionTimer);
        ClearDriveLinks(media);
        media.settings.showTrayIcon = false;
        UpdateTrayIcon(window, media);
        g_window = nullptr;
        DestroyWindow(window);
    }

    UnregisterClassW(kWindowClass, module);
    CoUninitialize();
    return 0;
}

BOOL WhTool_ModInit() {
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_settingsEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_stopEvent && g_settingsEvent) {
        g_worker = CreateThread(nullptr, 0, RunDesktopMedia, nullptr, 0, nullptr);
    }
    if (!g_worker) {
        if (g_stopEvent) {
            CloseHandle(g_stopEvent);
        }
        if (g_settingsEvent) {
            CloseHandle(g_settingsEvent);
        }
    }
    return g_worker != nullptr;
}

void WhTool_ModSettingsChanged() {
    SetEvent(g_settingsEvent);
}

void WhTool_ModUninit() {
    SetEvent(g_stopEvent);
    if (HWND window = g_window.load()) {
        PostMessageW(window, WM_CANCELMODE, 0, 0);
    }
    WaitForSingleObject(g_worker, INFINITE);
    CloseHandle(g_worker);
    CloseHandle(g_settingsEvent);
    CloseHandle(g_stopEvent);
}

// Windhawk 1.7 dedicated tool host.
// https://github.com/ramensoftware/windhawk/wiki/Mods-as-tools:-Running-mods-in-a-dedicated-process

void WINAPI ToolEntryPoint() {
    ExitThread(0);
}

BOOL Wh_ModInit() {
    DWORD sessionId;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) && sessionId == 0) {
        return FALSE;
    }

    int argc;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return FALSE;
    }

    constexpr std::wstring_view excludedFlags[] = {
        L"-service", L"-service-start", L"-service-stop", L"-run-ui",
        L"-run-ui-as-admin", L"-run-ui-in-safe-mode", L"-service-start-and-run-ui",
        L"-check-for-updates", L"-new-updates-found", L"-app-settings-changed",
        L"-exit", L"-restart", L"-restart-bg",
    };
    bool excluded = false;
    bool toolProcess = false;
    bool thisTool = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view flag(argv[i]);
        if (flag.starts_with(L"-x-") ||
            std::ranges::find(excludedFlags, flag) != std::end(excludedFlags)) {
            excluded = true;
            break;
        }
        if (flag == L"-tool-mod" && i + 1 < argc) {
            toolProcess = true;
            thisTool = wcscmp(argv[++i], WH_MOD_ID) == 0;
        }
    }
    LocalFree(argv);

    if (excluded || (toolProcess && !thisTool)) {
        return FALSE;
    }
    if (!thisTool) {
        g_toolLauncher = true;
        return TRUE;
    }

    g_toolMutex = CreateMutexW(nullptr, TRUE, L"windhawk-tool-mod_" WH_MOD_ID);
    if (!g_toolMutex || GetLastError() == ERROR_ALREADY_EXISTS || !WhTool_ModInit()) {
        ExitProcess(1);
    }

    auto* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    auto* dosHeader = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* ntHeaders = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dosHeader->e_lfanew);
    if (!Wh_SetFunctionHook(base + ntHeaders->OptionalHeader.AddressOfEntryPoint,
                            reinterpret_cast<void*>(ToolEntryPoint), nullptr)) {
        WhTool_ModUninit();
        ExitProcess(1);
    }
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_toolLauncher) {
        return;
    }

    wchar_t processPath[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, processPath, ARRAYSIZE(processPath));
    if (!length || length == ARRAYSIZE(processPath)) {
        return;
    }
    std::wstring commandLine = L"\"" + std::wstring(processPath) + L"\" -tool-mod \"" WH_MOD_ID L"\"";

    using CreateProcessInternalW_t = BOOL(WINAPI*)(
        HANDLE, LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
        BOOL, DWORD, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION, PHANDLE);
    auto createProcess = reinterpret_cast<CreateProcessInternalW_t>(GetProcAddress(
        GetModuleHandleW(L"kernelbase.dll"), "CreateProcessInternalW"));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_FORCEOFFFEEDBACK;
    PROCESS_INFORMATION process;
    if (createProcess &&
        createProcess(nullptr, processPath, commandLine.data(), nullptr, nullptr,
                      FALSE, NORMAL_PRIORITY_CLASS, nullptr, nullptr, &startup,
                      &process, nullptr)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

void Wh_ModSettingsChanged() {
    if (!g_toolLauncher) {
        WhTool_ModSettingsChanged();
    }
}

void Wh_ModUninit() {
    if (!g_toolLauncher) {
        WhTool_ModUninit();
        CloseHandle(g_toolMutex);
        ExitProcess(0);
    }
}
