#pragma once

#include <windows.h>
#include <gdiplus.h>
#include <memory>
#include <string>

#include "bluetooth.h"

struct PopupData {
    std::wstring deviceName;
    BatteryLevels battery;
};

struct PopupBgImage {
    IStream* stream = nullptr;
    Gdiplus::Bitmap* bitmap = nullptr;
};

class PopupWindow {
public:
    PopupWindow() = default;
    ~PopupWindow();

    bool Init(HINSTANCE instance, HWND notifyWnd = nullptr, UINT notifyMsg = 0);
    void Destroy();

    // themeOverride: -1 = follow Windows app theme, 0 = light, 1 = dark
    void Show(const PopupData& data, int themeOverride = -1, int holdMs = 6500);
    void Dismiss(bool immediate = false);
    bool IsVisible() const { return phase_ != Phase::Hidden; }

private:
    enum class Phase { Hidden, Entering, Visible, Leaving };

    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void ReleaseCanvas();
    void Render();
    void ApplyFrame(int offsetPx, int alpha);
    void Tick();
    void NotifyHidden();

    HWND hwnd_ = nullptr;
    HWND notifyWnd_ = nullptr;
    UINT notifyMsg_ = 0;
    HINSTANCE instance_ = nullptr;
    Phase phase_ = Phase::Hidden;
    ULONGLONG phaseStart_ = 0;
    bool dark_ = false;
    float scale_ = 1.0f;
    int winW_ = 0;
    int winH_ = 0;
    int finalX_ = 0;
    int finalY_ = 0;
    int startSlide_ = 16;
    int leaveSlide_ = 12;
    int holdMs_ = 6500;
    PopupData data_;

    HDC memDC_ = nullptr;
    HBITMAP hBitmap_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    void* bits_ = nullptr;
    int stride_ = 0;

    std::unique_ptr<PopupBgImage> lightBg_;
    std::unique_ptr<PopupBgImage> darkBg_;
};
