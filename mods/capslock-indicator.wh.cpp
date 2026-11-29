// ==WindhawkMod==
// @id              capslock-indicator
// @name            CapsLock Indicator
// @description     Show the state of Caps Lock, Num Lock, and Scroll Lock in an overlay or the notification area
// @version         1.0.0
// @author          Ris Peng
// @github          https://github.com/RisPNG
// @include         windhawk.exe
// @compilerOptions -lshell32 -lshcore -lgdi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# CapsLock Indicator

Shows a click-through notification after Caps Lock, Num Lock, or Scroll Lock changes. By default, Caps Lock on, Num Lock off, and Scroll Lock on stay visible until another notification replaces them. The other states fade out after 500 ms.

The overlay follows the pointer's monitor by default. The mod's settings control its position, opacity, text, font, and colors, as well as which key states appear in the notification area. To use your own tray icons, enter a folder containing `caps0.ico`, `caps1.ico`, `num0.ico`, `num1.ico`, `scroll0.ico`, and `scroll1.ico`. The 0 and 1 files correspond to the off and on states.

The tray icon opens Windhawk. Startup, settings, and updates use Windhawk's controls.

Based on the behavior of [Jonas Kohl's CapsLock Indicator](https://github.com/jonaskohl/CapsLockIndicator).
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- notifications: true
  $name: Show notifications
- keyIcons: false
  $name: Show individual tray icons
  $description: Use the per-key tray icons selected below.
- generalIcon: true
  $name: Show the general tray icon
  $description: Show the general icon when no individual key icon is visible.
- customIconFolder: ''
  $name: Custom tray icon folder
- caps:
  - notification: true
    $name: Notify when Caps Lock changes
  - icon: false
    $name: Show a Caps Lock tray icon
  - iconOnlyWhenOn: false
    $name: Show the key icon only when on
  - persistentOff: false
    $name: Keep the off notification visible
  - persistentOn: true
    $name: Keep the on notification visible
  - messageOff: ''
    $name: Off message
  - messageOn: ''
    $name: On message
  $name: Caps Lock
- num:
  - notification: true
    $name: Notify when Num Lock changes
  - icon: false
    $name: Show a Num Lock tray icon
  - iconOnlyWhenOn: false
    $name: Show the key icon only when on
  - persistentOff: true
    $name: Keep the off notification visible
  - persistentOn: false
    $name: Keep the on notification visible
  - messageOff: ''
    $name: Off message
  - messageOn: ''
    $name: On message
  $name: Num Lock
- scroll:
  - notification: true
    $name: Notify when Scroll Lock changes
  - icon: false
    $name: Show a Scroll Lock tray icon
  - iconOnlyWhenOn: false
    $name: Show the key icon only when on
  - persistentOff: false
    $name: Keep the off notification visible
  - persistentOn: true
    $name: Keep the on notification visible
  - messageOff: ''
    $name: Off message
  - messageOn: ''
    $name: On message
  $name: Scroll Lock
- duration: 500
  $name: Duration (ms)
  $description: Enter -1 to keep every notification visible.
- persistAllOn: false
  $name: Keep all on notifications visible
- allMonitors: false
  $name: Show notifications on all monitors
- position: bottomCenter
  $name: Position
  $options:
  - topLeft: Top left
  - topCenter: Top center
  - topRight: Top right
  - middleLeft: Middle left
  - middleCenter: Middle center
  - middleRight: Middle right
  - bottomLeft: Bottom left
  - bottomCenter: Bottom center
  - bottomRight: Bottom right
- opacity: 100
  $name: Opacity (%)
- borderSize: 4
  $name: Border width (px)
- fontFamily: Microsoft Sans Serif
  $name: Font family
- fontSize: '8.25'
  $name: Font size (pt)
- fontBold: false
  $name: Bold
- fontItalic: false
  $name: Italic
- padding:
  - left: 24
    $name: Left (px)
  - top: 12
    $name: Top (px)
  - right: 24
    $name: Right (px)
  - bottom: 12
    $name: Bottom (px)
  $name: Padding
- colorsOff:
  - background: '#424242'
    $name: Background
  - text: '#FFFFFF'
    $name: Text
  - border: '#B4344D'
    $name: Border
  $name: Colors when off (#RRGGBB)
- colorsOn:
  - background: '#424242'
    $name: Background
  - text: '#FFFFFF'
    $name: Text
  - border: '#4DB434'
    $name: Border
  $name: Colors when on (#RRGGBB)
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <shellapi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kControllerClass[] = L"Windhawk.CapsLockIndicator";
constexpr wchar_t kOverlayClass[] = L"Windhawk.CapsLockIndicator.Overlay";
constexpr UINT kSettingsMessage = WM_APP + 1;
constexpr UINT kTrayMessage = WM_APP + 2;
constexpr UINT_PTR kUpdateTimer = 1;
constexpr UINT_PTR kOverlayTimer = 2;
constexpr UINT kGeneralIcon = 4;

struct KeyDefinition {
    int code;
    PCWSTR setting;
    PCWSTR name;
    wchar_t glyph;
};

constexpr std::array kKeys{
    KeyDefinition{VK_NUMLOCK, L"num", L"Num Lock", L'N'},
    KeyDefinition{VK_CAPITAL, L"caps", L"Caps Lock", L'C'},
    KeyDefinition{VK_SCROLL, L"scroll", L"Scroll Lock", L'S'},
};

constexpr std::array kPositions{
    L"topLeft", L"topCenter", L"topRight", L"middleLeft", L"middleCenter",
    L"middleRight", L"bottomLeft", L"bottomCenter", L"bottomRight",
};

struct KeySettings {
    bool notification;
    bool icon;
    bool iconOnlyWhenOn;
    std::array<bool, 2> persistent;
    std::array<std::wstring, 2> messages;
};

struct Colors {
    COLORREF background;
    COLORREF text;
    COLORREF border;
};

constexpr std::array kDefaultColors{
    Colors{RGB(66, 66, 66), RGB(255, 255, 255), RGB(180, 52, 77)},
    Colors{RGB(66, 66, 66), RGB(255, 255, 255), RGB(77, 180, 52)},
};

struct Settings {
    std::array<KeySettings, kKeys.size()> keys;
    std::array<Colors, 2> colors;
    bool notifications;
    bool keyIcons;
    bool generalIcon;
    bool persistAllOn;
    bool allMonitors;
    int position;
    int duration;
    int opacity;
    int borderSize;
    RECT padding;
    std::wstring fontFamily;
    double fontSize;
    bool fontBold;
    bool fontItalic;
    std::filesystem::path iconFolder;
};

struct OverlayWindow {
    HWND handle;
    HMONITOR monitor;
    int alpha;
};

struct Overlay {
    size_t key;
    bool on;
    bool visible;
    std::wstring text;
    ULONGLONG started;
    std::vector<OverlayWindow> windows;
};

HANDLE g_thread;
HANDLE g_stop;
std::atomic<HWND> g_controller;
UINT g_taskbarCreated;
Settings g_settings;
Overlay g_overlay;
std::array<bool, kKeys.size()> g_keyStates;
std::array<std::array<HICON, 2>, kKeys.size()> g_keyIcons;
std::array<HICON, kGeneralIcon> g_trayIcons;

void LoadSettings() {
    for (size_t i = 0; i < kKeys.size(); ++i) {
        const auto& key = kKeys[i];
        auto& settings = g_settings.keys[i];
        settings.notification = Wh_GetIntSetting(L"%s.notification", key.setting);
        settings.icon = Wh_GetIntSetting(L"%s.icon", key.setting);
        settings.iconOnlyWhenOn =
            Wh_GetIntSetting(L"%s.iconOnlyWhenOn", key.setting);
        for (bool on : {false, true}) {
            PCWSTR suffix = on ? L"On" : L"Off";
            settings.persistent[on] =
                Wh_GetIntSetting(L"%s.persistent%s", key.setting, suffix);
            PCWSTR text =
                Wh_GetStringSetting(L"%s.message%s", key.setting, suffix);
            settings.messages[on] = text;
            Wh_FreeStringSetting(text);
        }
    }

    for (bool on : {false, true}) {
        PCWSTR section = on ? L"colorsOn" : L"colorsOff";
        auto readColor = [section](PCWSTR setting, COLORREF fallback) {
            PCWSTR text = Wh_GetStringSetting(L"%s.%s", section, setting);
            COLORREF color = fallback;
            if (wcslen(text) == 7 && text[0] == L'#' &&
                wcsspn(text + 1, L"0123456789abcdefABCDEF") == 6) {
                unsigned long value = wcstoul(text + 1, nullptr, 16);
                color = RGB((value >> 16) & 255, (value >> 8) & 255, value & 255);
            }
            Wh_FreeStringSetting(text);
            return color;
        };
        g_settings.colors[on] = {
            readColor(L"background", kDefaultColors[on].background),
            readColor(L"text", kDefaultColors[on].text),
            readColor(L"border", kDefaultColors[on].border),
        };
    }

    g_settings.notifications = Wh_GetIntSetting(L"notifications");
    g_settings.keyIcons = Wh_GetIntSetting(L"keyIcons");
    g_settings.generalIcon = Wh_GetIntSetting(L"generalIcon");
    g_settings.persistAllOn = Wh_GetIntSetting(L"persistAllOn");
    g_settings.allMonitors = Wh_GetIntSetting(L"allMonitors");
    g_settings.duration = Wh_GetIntSetting(L"duration");
    g_settings.opacity = std::clamp(Wh_GetIntSetting(L"opacity"), 0, 100);
    g_settings.borderSize = std::clamp(Wh_GetIntSetting(L"borderSize"), 0, 64);
    g_settings.padding = {
        std::clamp(Wh_GetIntSetting(L"padding.left"), 0, 256),
        std::clamp(Wh_GetIntSetting(L"padding.top"), 0, 256),
        std::clamp(Wh_GetIntSetting(L"padding.right"), 0, 256),
        std::clamp(Wh_GetIntSetting(L"padding.bottom"), 0, 256),
    };

    PCWSTR position = Wh_GetStringSetting(L"position");
    auto entry = std::find_if(kPositions.begin(), kPositions.end(),
        [position](PCWSTR value) { return wcscmp(position, value) == 0; });
    g_settings.position = entry == kPositions.end() ? 7 : entry - kPositions.begin();
    Wh_FreeStringSetting(position);

    PCWSTR family = Wh_GetStringSetting(L"fontFamily");
    g_settings.fontFamily = family;
    Wh_FreeStringSetting(family);
    PCWSTR size = Wh_GetStringSetting(L"fontSize");
    double points = wcstod(size, nullptr);
    g_settings.fontSize = points >= 4 && points <= 144 ? points : 8.25;
    Wh_FreeStringSetting(size);
    g_settings.fontBold = Wh_GetIntSetting(L"fontBold");
    g_settings.fontItalic = Wh_GetIntSetting(L"fontItalic");

    PCWSTR iconFolder = Wh_GetStringSetting(L"customIconFolder");
    g_settings.iconFolder = iconFolder;
    Wh_FreeStringSetting(iconFolder);
}

HFONT CreateOverlayFont(UINT dpi) {
    return CreateFontW(-static_cast<int>(g_settings.fontSize * dpi / 72 + 0.5),
                       0, 0, 0, g_settings.fontBold ? FW_BOLD : FW_NORMAL,
                       g_settings.fontItalic, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, g_settings.fontFamily.c_str());
}

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wParam,
                             LPARAM lParam) {
    switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(window, &paint);
            RECT area;
            GetClientRect(window, &area);
            const auto& colors = g_settings.colors[g_overlay.on];
            HBRUSH brush = CreateSolidBrush(colors.background);
            FillRect(dc, &area, brush);
            DeleteObject(brush);
            UINT dpi = GetDpiForWindow(window);
            int border = (MulDiv(g_settings.borderSize, dpi, 96) + 1) / 2;
            if (border > 0) {
                brush = CreateSolidBrush(colors.border);
                RECT frame = area;
                for (int i = 0; i < border && !IsRectEmpty(&frame); ++i) {
                    FrameRect(dc, &frame, brush);
                    InflateRect(&frame, -1, -1);
                }
                DeleteObject(brush);
            }
            area.left += MulDiv(g_settings.padding.left, dpi, 96);
            area.top += MulDiv(g_settings.padding.top, dpi, 96);
            area.right -= MulDiv(g_settings.padding.right, dpi, 96);
            area.bottom -= MulDiv(g_settings.padding.bottom, dpi, 96);
            HFONT font = CreateOverlayFont(dpi);
            HGDIOBJ previous = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, colors.text);
            DrawTextW(dc, g_overlay.text.c_str(), -1, &area,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                          DT_END_ELLIPSIS);
            SelectObject(dc, previous);
            DeleteObject(font);
            EndPaint(window, &paint);
            return 0;
        }
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void PlaceOverlay(OverlayWindow& overlay, HMONITOR monitor) {
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitor, &info)) {
        return;
    }

    UINT dpi = 96;
    UINT verticalDpi = 96;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &verticalDpi);
    HDC dc = GetDC(overlay.handle);
    HFONT font = CreateOverlayFont(dpi);
    HGDIOBJ previous = SelectObject(dc, font);
    RECT text{};
    DrawTextW(dc, g_overlay.text.c_str(), -1, &text,
              DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, previous);
    DeleteObject(font);
    ReleaseDC(overlay.handle, dc);

    const RECT& work = info.rcWork;
    const RECT& padding = g_settings.padding;
    int margin = MulDiv(16, dpi, 96);
    int width = std::min<int>(text.right + MulDiv(padding.left + padding.right, dpi, 96) +
                             MulDiv(3, dpi, 96), work.right - work.left - 2 * margin);
    int height = text.bottom + MulDiv(padding.top + padding.bottom, dpi, 96);
    const std::array<int, 3> x{
        work.left + margin, work.left + (work.right - work.left) / 2 - width / 2,
        work.right - width - margin,
    };
    const std::array<int, 3> y{
        work.top + margin, work.top + (work.bottom - work.top) / 2 - height / 2,
        work.bottom - height - margin,
    };
    overlay.monitor = monitor;
    SetWindowPos(overlay.handle, HWND_TOPMOST, x[g_settings.position % 3],
                 y[g_settings.position / 3], width, height, SWP_NOACTIVATE);
    InvalidateRect(overlay.handle, nullptr, FALSE);
}

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
    reinterpret_cast<std::vector<HMONITOR>*>(context)->push_back(monitor);
    return TRUE;
}

bool IsPersistentNotification(size_t key, bool on) {
    return g_settings.duration < 0 || (on && g_settings.persistAllOn) ||
           g_settings.keys[key].persistent[on];
}

void HideNotification(HWND controller) {
    for (const auto& overlay : g_overlay.windows) {
        ShowWindow(overlay.handle, SW_HIDE);
    }
    g_overlay.visible = false;
    KillTimer(controller, kOverlayTimer);
}

void UpdateOverlay(HWND controller, bool relayout) {
    if (!g_overlay.visible) {
        return;
    }

    ULONGLONG elapsed = GetTickCount64() - g_overlay.started;
    int duration = std::max(1, g_settings.duration);
    bool persistent = IsPersistentNotification(g_overlay.key, g_overlay.on);
    if (!persistent && elapsed >= static_cast<ULONGLONG>(duration)) {
        HideNotification(controller);
        return;
    }

    std::vector<HMONITOR> monitors;
    if (g_settings.allMonitors) {
        EnumDisplayMonitors(nullptr, nullptr, CollectMonitor,
                            reinterpret_cast<LPARAM>(&monitors));
    } else {
        POINT point;
        GetCursorPos(&point);
        monitors.push_back(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST));
    }
    while (g_overlay.windows.size() > monitors.size()) {
        DestroyWindow(g_overlay.windows.back().handle);
        g_overlay.windows.pop_back();
    }

    double fade = persistent ? 1.0 : std::min(1.0, 2.0 - 2.0 * elapsed / duration);
    BYTE alpha = static_cast<BYTE>(g_settings.opacity * 255 * fade / 100);
    for (size_t i = 0; i < monitors.size(); ++i) {
        if (i == g_overlay.windows.size()) {
            HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                    WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                kOverlayClass, L"CapsLock Indicator Overlay", WS_POPUP,
                0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!window) {
                break;
            }
            g_overlay.windows.push_back({window, nullptr, -1});
        }
        auto& overlay = g_overlay.windows[i];
        if (relayout || overlay.monitor != monitors[i]) {
            PlaceOverlay(overlay, monitors[i]);
        }
        if (overlay.alpha != alpha) {
            SetLayeredWindowAttributes(overlay.handle, 0, alpha, LWA_ALPHA);
            overlay.alpha = alpha;
        }
        if (!IsWindowVisible(overlay.handle)) {
            ShowWindow(overlay.handle, SW_SHOWNOACTIVATE);
        }
    }
}

void NotifyKeyChange(HWND controller, size_t key, bool on) {
    g_overlay.key = key;
    g_overlay.on = on;
    g_overlay.visible = true;
    g_overlay.started = GetTickCount64();
    g_overlay.text = g_settings.keys[key].messages[on];
    if (g_overlay.text.find_first_not_of(L" \t\r\n") == std::wstring::npos) {
        g_overlay.text = kKeys[key].name;
        g_overlay.text += on ? L" is on" : L" is off";
    }
    UpdateOverlay(controller, true);
    SetTimer(controller, kOverlayTimer,
             IsPersistentNotification(key, on) ? 100 : 25, nullptr);
}

HICON CreateKeyIcon(wchar_t glyph, bool on) {
    constexpr int size = 16;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP image = CreateCompatibleBitmap(screen, size, size);
    ReleaseDC(nullptr, screen);
    HGDIOBJ previous = SelectObject(dc, image);
    HBRUSH background = CreateSolidBrush(kDefaultColors[on].border);
    RECT area{0, 0, size, size};
    FillRect(dc, &area, background);
    DeleteObject(background);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, kDefaultColors[on].text);
    HFONT font = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ previousFont = SelectObject(dc, font);
    DrawTextW(dc, &glyph, 1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, previousFont);
    DeleteObject(font);
    SelectObject(dc, previous);
    DeleteDC(dc);

    std::array<BYTE, size * size / 8> maskBits{};
    HBITMAP mask = CreateBitmap(size, size, 1, 1, maskBits.data());
    ICONINFO info{TRUE, 0, 0, mask, image};
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(mask);
    DeleteObject(image);
    return icon;
}

void SetTrayIcon(HWND controller, UINT id, HICON image, PCWSTR tooltip) {
    HICON& previous = g_trayIcons[id - 1];
    if (previous == image) {
        return;
    }
    NOTIFYICONDATAW icon{sizeof(icon)};
    icon.hWnd = controller;
    icon.uID = id;
    if (!image) {
        Shell_NotifyIconW(NIM_DELETE, &icon);
        previous = nullptr;
        return;
    }
    icon.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    icon.uCallbackMessage = kTrayMessage;
    icon.hIcon = image;
    wcscpy_s(icon.szTip, tooltip);
    previous = Shell_NotifyIconW(previous ? NIM_MODIFY : NIM_ADD, &icon) ?
        image : nullptr;
}

void UpdateTray(HWND controller) {
    bool showIndividual = false;
    for (size_t i = 0; i < kKeys.size(); ++i) {
        const auto& setting = g_settings.keys[i];
        bool show = g_settings.keyIcons && setting.icon &&
                    (g_keyStates[i] || !setting.iconOnlyWhenOn);
        SetTrayIcon(controller, i + 1, show ? g_keyIcons[i][g_keyStates[i]] : nullptr,
                    kKeys[i].name);
        showIndividual |= show;
    }
    HICON general = g_settings.generalIcon && !showIndividual ?
        LoadIconW(nullptr, IDI_APPLICATION) : nullptr;
    SetTrayIcon(controller, kGeneralIcon, general, L"CapsLock Indicator");
}

void LoadTrayIcons(HWND controller) {
    for (size_t i = 0; i < kKeys.size(); ++i) {
        SetTrayIcon(controller, i + 1, nullptr, nullptr);
        for (bool on : {false, true}) {
            auto& icon = g_keyIcons[i][on];
            if (icon) {
                DestroyIcon(icon);
                icon = nullptr;
            }
            if (!g_settings.keyIcons || !g_settings.keys[i].icon) {
                continue;
            }
            if (!g_settings.iconFolder.empty()) {
                std::wstring name = kKeys[i].setting;
                name += on ? L"1.ico" : L"0.ico";
                auto path = g_settings.iconFolder / name;
                icon = static_cast<HICON>(LoadImageW(nullptr, path.c_str(),
                    IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                    GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE));
            }
            if (!icon) {
                icon = CreateKeyIcon(kKeys[i].glyph, on);
            }
        }
    }
    UpdateTray(controller);
}

void OpenWindhawk(HWND window) {
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length == ARRAYSIZE(path)) {
        return;
    }
    auto windhawk = std::filesystem::path(path).parent_path() / L"windhawk.exe";
    ShellExecuteW(window, L"open", windhawk.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK ControllerProc(HWND window, UINT message, WPARAM wParam,
                                LPARAM lParam) {
    if (message == g_taskbarCreated) {
        g_trayIcons.fill(nullptr);
        UpdateTray(window);
        return 0;
    }
    switch (message) {
        case kTrayMessage:
            if (lParam == WM_LBUTTONDBLCLK) {
                OpenWindhawk(window);
            } else if (lParam == WM_RBUTTONUP) {
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, 1, L"Open Windhawk");
                AppendMenuW(menu, MF_STRING, 2, L"Reload tray icons");
                POINT point;
                GetCursorPos(&point);
                SetForegroundWindow(window);
                UINT selected = TrackPopupMenu(menu, TPM_RIGHTBUTTON |
                    TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, 0, window, nullptr);
                DestroyMenu(menu);
                PostMessageW(window, WM_NULL, 0, 0);
                if (selected == 1) {
                    OpenWindhawk(window);
                } else if (selected == 2) {
                    LoadTrayIcons(window);
                }
            }
            return 0;
        case kSettingsMessage:
            LoadSettings();
            LoadTrayIcons(window);
            if (g_overlay.visible) {
                if (g_settings.notifications && g_settings.keys[g_overlay.key].notification) {
                    NotifyKeyChange(window, g_overlay.key, g_overlay.on);
                } else {
                    HideNotification(window);
                }
            }
            return 0;
        case WM_TIMER:
            if (wParam == kUpdateTimer) {
                bool changed = false;
                for (size_t i = 0; i < kKeys.size(); ++i) {
                    bool on = GetKeyState(kKeys[i].code) & 1;
                    if (on == g_keyStates[i]) {
                        continue;
                    }
                    g_keyStates[i] = on;
                    changed = true;
                    if (g_settings.notifications && g_settings.keys[i].notification) {
                        NotifyKeyChange(window, i, on);
                    }
                }
                if (changed) {
                    UpdateTray(window);
                }
            } else if (wParam == kOverlayTimer) {
                UpdateOverlay(window, false);
            }
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            UpdateOverlay(window, true);
            return 0;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMRESUMEAUTOMATIC) {
                HideNotification(window);
            }
            return TRUE;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

DWORD WINAPI RunIndicator(void*) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW controllerClass{};
    controllerClass.lpfnWndProc = ControllerProc;
    controllerClass.hInstance = instance;
    controllerClass.lpszClassName = kControllerClass;
    WNDCLASSW overlayClass{};
    overlayClass.lpfnWndProc = OverlayProc;
    overlayClass.hInstance = instance;
    overlayClass.lpszClassName = kOverlayClass;
    if (!RegisterClassW(&controllerClass) || !RegisterClassW(&overlayClass)) {
        return 1;
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kControllerClass,
        L"CapsLock Indicator", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!window) {
        return 1;
    }

    g_controller.store(window);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    for (size_t i = 0; i < kKeys.size(); ++i) {
        g_keyStates[i] = GetKeyState(kKeys[i].code) & 1;
    }
    LoadSettings();
    LoadTrayIcons(window);
    SetTimer(window, kUpdateTimer, 16, nullptr);

    while (MsgWaitForMultipleObjects(1, &g_stop, FALSE, INFINITE,
                                     QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    for (const auto& overlay : g_overlay.windows) {
        DestroyWindow(overlay.handle);
    }
    for (UINT id = 1; id <= kGeneralIcon; ++id) {
        SetTrayIcon(window, id, nullptr, nullptr);
    }
    for (const auto& states : g_keyIcons) {
        for (HICON icon : states) {
            if (icon) {
                DestroyIcon(icon);
            }
        }
    }
    g_controller.store(nullptr);
    DestroyWindow(window);
    UnregisterClassW(kOverlayClass, instance);
    UnregisterClassW(kControllerClass, instance);
    return 0;
}

}  // namespace

BOOL WhTool_ModInit() {
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) {
        return FALSE;
    }
    g_thread = CreateThread(nullptr, 0, RunIndicator, nullptr, 0, nullptr);
    if (!g_thread) {
        CloseHandle(g_stop);
        return FALSE;
    }
    return TRUE;
}

void WhTool_ModSettingsChanged() {
    if (HWND window = g_controller.load()) {
        PostMessageW(window, kSettingsMessage, 0, 0);
    }
}

void WhTool_ModUninit() {
    if (HWND window = g_controller.load()) {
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
