#pragma once

#include <windows.h>
#include <gdiplus.h>
#include <memory>
#include <string>

#include "bluetooth.h"

struct MiniBgImage {
    IStream* stream = nullptr;
    Gdiplus::Bitmap* bitmap = nullptr;
};

// Compact always-on-top battery bar pinned to the bottom-right corner of the primary monitor.
class MiniBar {
public:
    MiniBar() = default;
    ~MiniBar();

    bool Init(HINSTANCE instance, HWND clickNotifyWnd, UINT clickMsg);
    void Destroy();

    // -1 = follow Windows app theme, 0 = light, 1 = dark (for previews)
    void SetThemeOverride(int theme) { themeOverride_ = theme; }

    void SetWaiting();
    void SetBattery(const std::wstring& name, const BatteryLevels& battery);
    void ShowBar();
    void HideBar();
    bool IsShown() const { return shown_; }

private:
    enum class Mode { Waiting, Battery };

    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void ReleaseCanvas();
    void ResolveTheme();
    void Render();
    void Apply();

    HWND hwnd_ = nullptr;
    HINSTANCE instance_ = nullptr;
    HWND clickWnd_ = nullptr;
    UINT clickMsg_ = 0;
    bool shown_ = false;
    int themeOverride_ = -1;
    bool dark_ = false;
    float scale_ = 1.0f;
    int winW_ = 0;
    int winH_ = 0;
    int finalX_ = 0;
    int finalY_ = 0;

    Mode mode_ = Mode::Waiting;
    std::wstring name_;
    BatteryLevels battery_;

    HDC memDC_ = nullptr;
    HBITMAP hBitmap_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    void* bits_ = nullptr;
    int stride_ = 0;

    std::unique_ptr<MiniBgImage> lightBg_;
    std::unique_ptr<MiniBgImage> darkBg_;
};
