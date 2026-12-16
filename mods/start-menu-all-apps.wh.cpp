// ==WindhawkMod==
// @id              start-menu-all-apps
// @name            Show all apps by default in start menu
// @description     When the Windows 11 start menu is opened, show all apps right away
// @version         1.0.5
// @author          m417z
// @github          https://github.com/m417z
// @twitter         https://twitter.com/m417z
// @homepage        https://m417z.com/
// @include         StartMenuExperienceHost.exe
// @architecture    x86-64
// @compilerOptions -lole32 -loleaut32 -lruntimeobject
// ==/WindhawkMod==

// Source code is published under The GNU General Public License v3.0.
//
// For bug reports and feature requests, please open an issue here:
// https://github.com/ramensoftware/windhawk-mods/issues
//
// For pull requests, development takes place here:
// https://github.com/m417z/my-windhawk-mods

// ==WindhawkModReadme==
/*
# Show all apps by default in start menu

On the redesigned Windows 11 Start menu, scroll to the All apps section when the menu opens. On the classic layout, open the All apps page automatically.

Before:

![Before screenshot](https://i.imgur.com/2ipCKJn.png)

After (when the start menu is opened):

![After screenshot](https://i.imgur.com/6UVVORa.png)
*/
// ==/WindhawkModReadme==

#include <windhawk_utils.h>

#include <roapi.h>
#include <winrt/base.h>
#include <winstring.h>

#undef GetCurrentTime

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.UI.Xaml.Automation.Provider.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include <atomic>

using namespace winrt::Windows::UI::Xaml;

std::atomic<bool> g_unloading;
Window::VisibilityChanged_revoker g_visibilityChanged;
FrameworkElement::LayoutUpdated_revoker g_layoutUpdated;

HWND GetStartWindow() {
    HWND window = nullptr;
    while ((window = FindWindowEx(nullptr, window, L"Windows.UI.Core.CoreWindow",
                                  nullptr))) {
        DWORD processId;
        if (GetWindowThreadProcessId(window, &processId) &&
            processId == GetCurrentProcessId()) {
            return window;
        }
    }

    return nullptr;
}

FrameworkElement FindAllAppsTarget(DependencyObject const& root) {
    if (auto element = root.try_as<FrameworkElement>()) {
        if (element.Visibility() != Visibility::Visible) {
            return nullptr;
        }

        auto name = element.Name();
        if (name == L"AllListHeading" || name == L"AllListHeadingText" ||
            name == L"ShowAllAppsButton") {
            return element;
        }
    }

    int count = Media::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < count; i++) {
        auto child = Media::VisualTreeHelper::GetChild(root, i);
        if (auto target = FindAllAppsTarget(child)) {
            return target;
        }
    }

    return nullptr;
}

void ShowAllAppsOnLayout() {
    auto content = Window::Current().Content().try_as<FrameworkElement>();
    if (!content) {
        return;
    }

    g_layoutUpdated = content.LayoutUpdated(
        winrt::auto_revoke, [opened = GetTickCount64()](auto const&, auto const&) {
            try {
                auto target = FindAllAppsTarget(Window::Current().Content());
                if (!target || !target.ActualHeight()) {
                    if (GetTickCount64() - opened > 1500) {
                        g_layoutUpdated.revoke();
                        Wh_Log(L"All apps unavailable");
                    }
                    return;
                }

                g_layoutUpdated.revoke();

                if (target.Name() == L"ShowAllAppsButton") {
                    using namespace Automation::Peers;
                    auto peer =
                        FrameworkElementAutomationPeer::CreatePeerForElement(target);
                    if (peer) {
                        peer.GetPattern(PatternInterface::Invoke)
                            .as<Automation::Provider::IInvokeProvider>()
                            .Invoke();
                        Wh_Log(L"Invoked the All apps button");
                    }
                    return;
                }

                for (auto parent = Media::VisualTreeHelper::GetParent(target);
                     parent; parent = Media::VisualTreeHelper::GetParent(parent)) {
                    auto scroll = parent.try_as<Controls::ScrollViewer>();
                    if (!scroll) {
                        continue;
                    }

                    auto origin = scroll.Content().as<UIElement>();
                    double offset = target.TransformToVisual(origin)
                                        .TransformPoint({}).Y;
                    offset = std::clamp(offset, 0.0, scroll.ScrollableHeight());
                    bool changed = scroll.ChangeView(nullptr, offset, nullptr,
                                                     true);
                    Wh_Log(L"All apps offset %.1f, current %.1f, accepted %d",
                           offset, scroll.VerticalOffset(), changed);
                    return;
                }
            } catch (...) {
                g_layoutUpdated.revoke();
                Wh_Log(L"Showing all apps failed: %08X", winrt::to_hresult());
            }
        });

    content.InvalidateArrange();
}

void TrackStartWindow() {
    if (g_unloading) {
        g_visibilityChanged.revoke();
        g_layoutUpdated.revoke();
        return;
    }

    if (g_visibilityChanged) {
        return;
    }

    try {
        auto window = Window::Current();
        if (!window) {
            return;
        }

        g_visibilityChanged = window.VisibilityChanged(
            winrt::auto_revoke,
            [](auto const&, winrt::Windows::UI::Core::VisibilityChangedEventArgs
                                const& args) {
                g_layoutUpdated.revoke();
                Wh_Log(L"Start visibility changed: %d", args.Visible());
                if (args.Visible()) {
                    try {
                        ShowAllAppsOnLayout();
                    } catch (...) {
                        Wh_Log(L"Opening Start failed: %08X", winrt::to_hresult());
                    }
                }
            });
        if (window.Visible()) {
            ShowAllAppsOnLayout();
        }
    } catch (...) {
        Wh_Log(L"Tracking Start failed: %08X", winrt::to_hresult());
    }
}

decltype(&RoGetActivationFactory) RoGetActivationFactory_Original;
HRESULT WINAPI RoGetActivationFactory_Hook(HSTRING activatableClassId,
                                           REFIID iid,
                                           void** factory) {
    static thread_local bool inHook;
    if (!inHook && !g_unloading &&
        wcscmp(WindowsGetStringRawBuffer(activatableClassId, nullptr),
               L"Windows.UI.Xaml.Hosting.XamlIsland") == 0) {
        inHook = true;
        if (HWND window = GetStartWindow();
            window && GetWindowThreadProcessId(window, nullptr) ==
                          GetCurrentThreadId()) {
            TrackStartWindow();
        }
        inHook = false;
    }

    return RoGetActivationFactory_Original(activatableClassId, iid, factory);
}

void UpdateStartWindowTracking() {
    HWND window = GetStartWindow();
    if (!window) {
        return;
    }

    DWORD threadId = GetWindowThreadProcessId(window, nullptr);
    if (!threadId) {
        return;
    }

    static const UINT message =
        RegisterWindowMessage(L"Windhawk_TrackStartWindow_" WH_MOD_ID);
    HHOOK hook = SetWindowsHookEx(
        WH_CALLWNDPROC,
        [](int code, WPARAM wParam, LPARAM lParam) -> LRESULT {
            if (code == HC_ACTION &&
                reinterpret_cast<CWPSTRUCT*>(lParam)->message == message) {
                TrackStartWindow();
            }
            return CallNextHookEx(nullptr, code, wParam, lParam);
        },
        nullptr, threadId);
    if (hook) {
        SendMessage(window, message, 0, 0);
        UnhookWindowsHookEx(hook);
    }
}

BOOL Wh_ModInit() {
    HMODULE winrtModule = GetModuleHandle(L"api-ms-win-core-winrt-l1-1-0.dll");
    auto pRoGetActivationFactory = (decltype(&RoGetActivationFactory))
        GetProcAddress(winrtModule, "RoGetActivationFactory");
    return WindhawkUtils::SetFunctionHook(pRoGetActivationFactory,
                                          RoGetActivationFactory_Hook,
                                          &RoGetActivationFactory_Original);
}

void Wh_ModAfterInit() {
    UpdateStartWindowTracking();
}

void Wh_ModBeforeUninit() {
    g_unloading = true;
    UpdateStartWindowTracking();
}
