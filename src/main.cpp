#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <gdiplus.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <string>

#include "bluetooth.h"
#include "log.h"
#include "minibar.h"
#include "popup.h"
#include "resource.h"

namespace {

constexpr wchar_t kHostClass[] = L"VivoBudsPopupHost";

constexpr UINT WM_APP_TRAY = WM_APP + 10;
constexpr UINT WM_APP_BATTERY = WM_APP + 11;
constexpr UINT WM_APP_DISCONNECTED = WM_APP + 12;
constexpr UINT WM_APP_CONN = WM_APP + 13;
constexpr UINT WM_APP_BATTERY_UPDATE = WM_APP + 14;
constexpr UINT WM_APP_POPUP_HIDDEN = WM_APP + 15;
constexpr UINT WM_APP_BAR_CLICK = WM_APP + 16;

constexpr UINT kTrayId = 1;
constexpr UINT_PTR kPreviewQuitTimer = 77;
constexpr UINT kMenuShow = 1001;
constexpr UINT kMenuExit = 1002;
constexpr UINT kMenuStartup = 1003;
constexpr UINT kMenuPersistent = 1004;

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"VivoBudsPopup";
constexpr wchar_t kSettingsKey[] = L"Software\\VivoBudsPopup";
constexpr wchar_t kPersistentValueName[] = L"PersistentMode";
constexpr ULONGLONG kWidgetRefreshMs = 8000;

std::atomic<bool> g_stop{false};
std::atomic<bool> g_forceRefresh{false};
std::atomic<bool> g_connected{false};
std::atomic<bool> g_persistentMode{false};
std::atomic<bool> g_widgetRefresh{false};

HWND g_host = nullptr;
HINSTANCE g_instance = nullptr;
HANDLE g_worker = nullptr;
PopupWindow g_popup;
MiniBar g_miniBar;
NOTIFYICONDATAW g_nid{};
HICON g_trayIcon = nullptr;
bool g_trayAdded = false;
UINT g_taskbarCreatedMsg = 0;

// UI-thread-only snapshot of the latest battery report.
bool g_haveBattery = false;
std::wstring g_lastName;
BatteryLevels g_lastBattery;

struct BatteryMsg {
    std::wstring name;
    BatteryLevels battery;
};

std::wstring HexAddress(uint64_t address) {
    wchar_t buf[24];
    swprintf(buf, 24, L"%012llX", (unsigned long long)address);
    return buf;
}

DWORD WINAPI WorkerProc(LPVOID) {
    uint64_t activeAddress = 0;
    std::wstring activeName;
    bool announced = false;
    bool needQuery = false;
    bool manual = false;
    int attempts = 0;
    ULONGLONG nextTry = 0;
    ULONGLONG nextWidgetRefresh = 0;

    while (!g_stop.load()) {
        EarbudsLink device;
        if (!FindConnectedVivoEarbuds(device)) {
            if (announced || activeAddress != 0) {
                LogLine(L"earbuds disconnected");
                activeAddress = 0;
                activeName.clear();
                announced = false;
                needQuery = false;
                manual = false;
                attempts = 0;
                nextWidgetRefresh = 0;
                g_forceRefresh.store(false);
                g_widgetRefresh.store(false);
                g_connected.store(false);
                if (g_host) PostMessageW(g_host, WM_APP_DISCONNECTED, 0, 0);
            }
            Sleep(350);
            continue;
        }

        if (activeAddress != device.address || !announced) {
            activeAddress = device.address;
            activeName = device.name;
            needQuery = true;
            manual = false;
            attempts = 0;
            nextTry = 0;
            nextWidgetRefresh = 0;
        } else if (activeName != device.name) {
            activeName = device.name;
        }

        if (!announced) {
            announced = true;
            g_connected.store(true);
            LogLine(L"connected: " + device.name + L" (" + HexAddress(device.address) + L")");
            if (g_host) PostMessageW(g_host, WM_APP_CONN, 1, 0);
        }

        if (g_forceRefresh.exchange(false)) {
            needQuery = true;
            manual = true;
            attempts = 0;
            nextTry = 0;
            LogLine(L"manual battery refresh requested");
        }

        if (g_widgetRefresh.exchange(false)) {
            nextWidgetRefresh = 1;  // schedule an immediate silent refresh
        }

        if (needQuery && GetTickCount64() >= nextTry) {
            LogLine(L"querying battery from " + device.name);
            BatteryLevels levels;
            if (QueryVivoBattery(device.address, levels)) {
                wchar_t info[160];
                swprintf(info, 160, L"battery: left=%d right=%d case=%d charging=0x%X",
                         levels.left, levels.right, levels.caseLevel, levels.charging);
                LogLine(info);

                needQuery = false;
                const bool isManual = manual;
                manual = false;
                nextWidgetRefresh = GetTickCount64() + kWidgetRefreshMs;

                auto* message = new BatteryMsg{device.name, levels};
                if (!g_host || !PostMessageW(g_host, WM_APP_BATTERY, isManual ? 1 : 0,
                                             reinterpret_cast<LPARAM>(message))) {
                    delete message;
                }
            } else {
                ++attempts;
                wchar_t msg[96];
                swprintf(msg, 96, L"battery query failed (attempt %d)", attempts);
                LogLine(msg);
                nextTry = GetTickCount64() + (attempts <= 10 ? 800 : 5000);
            }
        }

        // While "常驻模式" is on, silently keep the mini bar battery readings fresh.
        if (!needQuery && g_persistentMode.load() && nextWidgetRefresh != 0 &&
            GetTickCount64() >= nextWidgetRefresh) {
            BatteryLevels levels;
            if (QueryVivoBattery(device.address, levels)) {
                auto* message = new BatteryMsg{device.name, levels};
                if (!g_host || !PostMessageW(g_host, WM_APP_BATTERY_UPDATE, 0,
                                             reinterpret_cast<LPARAM>(message))) {
                    delete message;
                }
            }
            nextWidgetRefresh = GetTickCount64() + kWidgetRefreshMs;
        }

        Sleep(needQuery ? 80 : 320);
    }
    return 0;
}

void AddTrayIcon() {
    if (!g_host) return;
    if (!g_trayIcon) {
        const int cx = GetSystemMetrics(SM_CXSMICON);
        const int cy = GetSystemMetrics(SM_CYSMICON);
        g_trayIcon = (HICON)LoadImageW(g_instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                       cx, cy, LR_DEFAULTCOLOR);
    }

    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_host;
    g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = g_trayIcon;
    lstrcpynW(g_nid.szTip, L"vivo 耳机电量弹窗", (int)(sizeof(g_nid.szTip) / sizeof(g_nid.szTip[0])));
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
    if (!g_trayAdded) LogLine(L"failed to add tray icon");
}

void RemoveTrayIcon() {
    if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_trayAdded = false;
    }
    if (g_trayIcon) {
        DestroyIcon(g_trayIcon);
        g_trayIcon = nullptr;
    }
}

void RequestShow() {
    if (g_connected.load()) g_forceRefresh.store(true);
}

std::wstring AutoStartCommand() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, &path[0], (DWORD)path.size());
    if (length == 0) return {};
    path.resize(length);
    return L"\"" + std::wstring(path) + L"\"";
}

bool IsAutoStartEnabled() {
    const std::wstring command = AutoStartCommand();
    if (command.empty()) return false;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }

    DWORD type = 0;
    DWORD bytes = 0;
    LONG rc = RegQueryValueExW(key, kRunValueName, nullptr, &type, nullptr, &bytes);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes == 0 || bytes > 32768 * sizeof(wchar_t)) {
        RegCloseKey(key);
        return false;
    }

    std::wstring stored(bytes / sizeof(wchar_t), L'\0');
    rc = RegQueryValueExW(key, kRunValueName, nullptr, &type,
                          reinterpret_cast<BYTE*>(&stored[0]), &bytes);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) return false;
    if (!stored.empty() && stored.back() == L'\0') stored.pop_back();
    return lstrcmpiW(stored.c_str(), command.c_str()) == 0;
}

bool SetAutoStartEnabled(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS) {
        LogLine(L"failed to open Run registry key for auto-start");
        return false;
    }

    LONG rc = ERROR_SUCCESS;
    if (enable) {
        const std::wstring command = AutoStartCommand();
        if (command.empty()) {
            RegCloseKey(key);
            return false;
        }
        rc = RegSetValueExW(key, kRunValueName, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(command.c_str()),
                            (DWORD)((command.size() + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(key, kRunValueName);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);

    if (rc != ERROR_SUCCESS) {
        wchar_t message[96];
        swprintf(message, 96, L"auto-start %s failed (error %ld)",
                 enable ? L"enable" : L"disable", rc);
        LogLine(message);
        return false;
    }
    LogLine(enable ? L"auto-start enabled" : L"auto-start disabled");
    return true;
}

bool IsPersistentModeEnabled() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, kPersistentValueName,
                     RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) {
        return false;
    }
    return value != 0;
}

bool SetPersistentModeEnabled(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS) {
        LogLine(L"failed to open settings registry key for persistent mode");
        return false;
    }

    LONG rc = ERROR_SUCCESS;
    if (enable) {
        const DWORD value = 1;
        rc = RegSetValueExW(key, kPersistentValueName, 0, REG_DWORD,
                            reinterpret_cast<const BYTE*>(&value), sizeof(value));
    } else {
        rc = RegDeleteValueW(key, kPersistentValueName);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);

    if (rc != ERROR_SUCCESS) {
        wchar_t message[96];
        swprintf(message, 96, L"persistent mode %s failed (error %ld)",
                 enable ? L"enable" : L"disable", rc);
        LogLine(message);
        return false;
    }
    LogLine(enable ? L"persistent mode enabled" : L"persistent mode disabled");
    return true;
}

void UpdateWidgetVisibility() {
    const bool show = g_persistentMode.load() && !g_popup.IsVisible();
    if (show) {
        if (!g_miniBar.IsShown()) g_miniBar.ShowBar();
    } else if (g_miniBar.IsShown()) {
        g_miniBar.HideBar();
    }
}

void SyncWidgetFromState() {
    if (g_haveBattery && g_connected.load()) {
        g_miniBar.SetBattery(g_lastName, g_lastBattery);
    } else {
        g_miniBar.SetWaiting();
    }
    UpdateWidgetVisibility();
}

void TogglePersistentMode() {
    const bool enable = !g_persistentMode.load();
    if (!SetPersistentModeEnabled(enable)) return;
    g_persistentMode.store(enable);
    g_widgetRefresh.store(enable);
    SyncWidgetFromState();
}

void ShowTrayMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    const bool connected = g_connected.load();
    const bool autoStart = IsAutoStartEnabled();
    const bool persistent = g_persistentMode.load();
    AppendMenuW(menu, MF_STRING | (connected ? MF_ENABLED : MF_GRAYED), kMenuShow, L"显示电量");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (persistent ? MF_CHECKED : MF_UNCHECKED), kMenuPersistent, L"常驻模式");
    AppendMenuW(menu, MF_STRING | (autoStart ? MF_CHECKED : MF_UNCHECKED), kMenuStartup, L"开机自启动");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit, L"退出");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    const int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                   pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == kMenuShow) {
        RequestShow();
    } else if (cmd == kMenuPersistent) {
        TogglePersistentMode();
    } else if (cmd == kMenuStartup) {
        SetAutoStartEnabled(!autoStart);
    } else if (cmd == kMenuExit) {
        LogLine(L"exit requested from tray menu");
        g_stop.store(true);
        DestroyWindow(hwnd);
    }
}

LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_APP_TRAY: {
            const UINT ev = LOWORD(lp);
            if (ev == WM_LBUTTONUP) {
                RequestShow();
            } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                ShowTrayMenu(hwnd);
            }
            return 0;
        }
        case WM_APP_BATTERY: {
            std::unique_ptr<BatteryMsg> message(reinterpret_cast<BatteryMsg*>(lp));
            if (message) {
                g_haveBattery = true;
                g_lastName = message->name;
                g_lastBattery = message->battery;

                PopupData data;
                data.deviceName = message->name;
                data.battery = message->battery;
                g_miniBar.SetBattery(g_lastName, g_lastBattery);
                g_popup.Show(data);
                UpdateWidgetVisibility();
                LogLine(wp ? L"popup requested by manual refresh" : L"popup requested by new connection");
            }
            return 0;
        }
        case WM_APP_BATTERY_UPDATE: {
            std::unique_ptr<BatteryMsg> message(reinterpret_cast<BatteryMsg*>(lp));
            if (message) {
                g_haveBattery = true;
                g_lastName = message->name;
                g_lastBattery = message->battery;
                g_miniBar.SetBattery(g_lastName, g_lastBattery);
                UpdateWidgetVisibility();
                LogLine(L"persistent bar refreshed");
            }
            return 0;
        }
        case WM_APP_DISCONNECTED:
            g_haveBattery = false;
            g_lastBattery = BatteryLevels{};
            g_popup.Dismiss(false);
            g_miniBar.SetWaiting();
            UpdateWidgetVisibility();
            return 0;
        case WM_APP_POPUP_HIDDEN:
            UpdateWidgetVisibility();
            return 0;
        case WM_APP_BAR_CLICK:
            RequestShow();
            return 0;
        case WM_APP_CONN:
            return 0;
        case WM_TIMER:
            if (wp == kPreviewQuitTimer) {
                PostQuitMessage(0);
                return 0;
            }
            break;
        case WM_DESTROY:
            LogLine(L"host window destroyed");
            PostQuitMessage(0);
            return 0;
        default:
            if (g_taskbarCreatedMsg != 0 && msg == g_taskbarCreatedMsg) {
                g_trayAdded = false;
                AddTrayIcon();
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    g_instance = instance;

    bool previewMode = false;
    bool previewMiniMode = false;
    bool previewMiniWaiting = false;
    int previewTheme = -1;
    std::wstring logPath;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--log" && i + 1 < argc) {
                logPath = argv[++i];
            } else if (arg == L"--preview") {
                previewMode = true;
                if (i + 1 < argc) {
                    const std::wstring theme = argv[i + 1];
                    if (theme == L"light") {
                        previewTheme = 0;
                        ++i;
                    } else if (theme == L"dark") {
                        previewTheme = 1;
                        ++i;
                    }
                }
            } else if (arg == L"--preview-mini") {
                previewMiniMode = true;
                if (i + 1 < argc) {
                    const std::wstring option = argv[i + 1];
                    if (option == L"light") {
                        previewTheme = 0;
                        ++i;
                    } else if (option == L"dark") {
                        previewTheme = 1;
                        ++i;
                    } else if (option == L"waiting") {
                        previewMiniWaiting = true;
                        ++i;
                    }
                }
            }
        }
        LocalFree(argv);
    }

    if (!logPath.empty()) SetLogFile(logPath);

    HANDLE instanceMutex = CreateMutexW(nullptr, TRUE,
        (previewMode || previewMiniMode) ? L"Local\\VivoBudsPopup_PreviewInstance"
                                         : L"Local\\VivoBudsPopup_SingleInstance");
    if (instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(instanceMutex);
        return 0;
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return 1;
    }

    ULONG_PTR gdiToken = 0;
    Gdiplus::GdiplusStartupInput gdiInput;
    if (Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr) != Gdiplus::Ok) {
        WSACleanup();
        return 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = HostWndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kHostClass;
    RegisterClassW(&wc);

    g_host = CreateWindowExW(0, kHostClass, L"", WS_OVERLAPPED, 0, 0, 0, 0,
                             nullptr, nullptr, instance, nullptr);
    if (!g_host || !g_popup.Init(instance, g_host, WM_APP_POPUP_HIDDEN) ||
        !g_miniBar.Init(instance, g_host, WM_APP_BAR_CLICK)) {
        LogLine(L"startup failed");
        g_popup.Destroy();
        g_miniBar.Destroy();
        if (g_host) DestroyWindow(g_host);
        Gdiplus::GdiplusShutdown(gdiToken);
        WSACleanup();
        if (instanceMutex) {
            ReleaseMutex(instanceMutex);
            CloseHandle(instanceMutex);
        }
        return 1;
    }

    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    if (previewMode) {
        PopupData demo;
        demo.deviceName = L"vivo TWS Air3 Pro";
        demo.battery.left = 100;
        demo.battery.right = 86;
        demo.battery.caseLevel = 79;
        demo.battery.charging = 2;  // right earbud charging, for previewing the badge
        g_popup.Show(demo, previewTheme, 12000);
        SetTimer(g_host, kPreviewQuitTimer, 14500, nullptr);
    } else if (previewMiniMode) {
        g_miniBar.SetThemeOverride(previewTheme);
        if (previewMiniWaiting) {
            g_miniBar.SetWaiting();
        } else {
            BatteryLevels demo;
            demo.left = 100;
            demo.right = 86;
            demo.caseLevel = 79;
            demo.charging = 2;
            g_miniBar.SetBattery(L"vivo TWS Air3 Pro", demo);
        }
        g_miniBar.ShowBar();
        SetTimer(g_host, kPreviewQuitTimer, 12000, nullptr);
    } else {
        g_persistentMode.store(IsPersistentModeEnabled());
        AddTrayIcon();
        g_worker = CreateThread(nullptr, 0, WorkerProc, nullptr, 0, nullptr);
        if (g_persistentMode.load()) {
            g_miniBar.SetWaiting();
            UpdateWidgetVisibility();
        }
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_stop.store(true);
    g_forceRefresh.store(false);
    g_widgetRefresh.store(false);
    if (g_worker) {
        WaitForSingleObject(g_worker, 7000);
        CloseHandle(g_worker);
        g_worker = nullptr;
    }

    RemoveTrayIcon();
    g_popup.Destroy();
    g_miniBar.Destroy();
    if (g_host) {
        DestroyWindow(g_host);
        g_host = nullptr;
    }

    Gdiplus::GdiplusShutdown(gdiToken);
    WSACleanup();
    if (instanceMutex) {
        ReleaseMutex(instanceMutex);
        CloseHandle(instanceMutex);
    }
    return 0;
}
