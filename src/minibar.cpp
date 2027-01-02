#include "minibar.h"

#include <windowsx.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "log.h"
#include "resource.h"

namespace gp = Gdiplus;

namespace {

constexpr wchar_t kMiniClass[] = L"VivoBudsMiniBar";

constexpr float kWinWDip = 304.0f;
constexpr float kWinHDip = 104.0f;
constexpr float kBarX = 28.0f;
constexpr float kBarY = 18.0f;
constexpr float kBarW = 248.0f;
constexpr float kBarH = 58.0f;

constexpr float kTextLeftDip = 82.0f;
constexpr float kTitleCenterYDip = 37.0f;
constexpr float kSubCenterYDip = 58.0f;
constexpr float kMaxTextWDip = 180.0f;

struct Palette {
    gp::Color primary;
    gp::Color secondary;
    gp::Color accent;
    gp::Color charging;
    gp::Color low;
};

Palette PaletteFor(bool dark) {
    if (dark) {
        return {
            gp::Color(255, 244, 246, 251),
            gp::Color(255, 154, 164, 184),
            gp::Color(255, 126, 150, 255),
            gp::Color(255, 52, 211, 153),
            gp::Color(255, 255, 122, 128),
        };
    }
    return {
        gp::Color(255, 20, 24, 33),
        gp::Color(255, 107, 116, 136),
        gp::Color(255, 76, 107, 255),
        gp::Color(255, 34, 197, 94),
        gp::Color(255, 255, 90, 96),
    };
}

bool LoadPngResource(HINSTANCE instance, int id, std::unique_ptr<MiniBgImage>& out) {
    HRSRC res = FindResourceW(instance, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return false;
    const DWORD size = SizeofResource(instance, res);
    HGLOBAL loaded = LoadResource(instance, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || size == 0) return false;

    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) return false;
    void* dst = GlobalLock(mem);
    if (!dst) {
        GlobalFree(mem);
        return false;
    }
    std::memcpy(dst, data, size);
    GlobalUnlock(mem);

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &stream))) {
        GlobalFree(mem);
        return false;
    }

    gp::Bitmap* bitmap = gp::Bitmap::FromStream(stream);
    if (!bitmap || bitmap->GetLastStatus() != gp::Ok) {
        delete bitmap;
        stream->Release();
        return false;
    }

    auto image = std::make_unique<MiniBgImage>();
    image->stream = stream;
    image->bitmap = bitmap;
    out = std::move(image);
    return true;
}

void ReleaseBgImage(std::unique_ptr<MiniBgImage>& image) {
    if (!image) return;
    delete image->bitmap;
    if (image->stream) image->stream->Release();
    image.reset();
}

bool IsAscii(const std::wstring& s) {
    for (wchar_t c : s) {
        if (c > 127) return false;
    }
    return true;
}

bool FamilyAvailable(const wchar_t* name) {
    gp::FontFamily family(name);
    return family.GetLastStatus() == gp::Ok && family.IsAvailable();
}

float VisualWidth(gp::Graphics& g, const std::wstring& text, gp::Font* font, float fontPx) {
    gp::StringFormat fmt;
    fmt.SetFormatFlags(gp::StringFormatFlagsNoWrap);
    gp::RectF bounds;
    g.MeasureString(text.c_str(), (INT)text.size(), font, gp::PointF(0.0f, 0.0f), &fmt, &bounds);
    return std::max(0.0f, bounds.Width - fontPx / 3.0f);  // strip GDI+'s 1/6 em padding on both sides
}

void DrawLeft(gp::Graphics& g, const std::wstring& text, gp::Font* font, float fontPx,
              float x, float cy, const gp::Color& color) {
    gp::SolidBrush brush(color);
    gp::StringFormat fmt;
    fmt.SetAlignment(gp::StringAlignmentNear);
    fmt.SetLineAlignment(gp::StringAlignmentCenter);
    fmt.SetFormatFlags(gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsNoClip);
    const float pad = fontPx / 6.0f;
    gp::RectF box(x - pad, cy - fontPx * 1.8f, 460.0f, fontPx * 3.6f);
    g.DrawString(text.c_str(), (INT)text.size(), font, box, &fmt, &brush);
}

std::wstring FitTextWidth(gp::Graphics& g, gp::Font* font, std::wstring text, float maxWidth) {
    gp::StringFormat fmt;
    fmt.SetFormatFlags(gp::StringFormatFlagsNoWrap);
    gp::RectF bounds;
    g.MeasureString(text.c_str(), (INT)text.size(), font, gp::PointF(0.0f, 0.0f), &fmt, &bounds);
    if (bounds.Width <= maxWidth) return text;

    std::wstring stem = text;
    while (stem.size() > 1) {
        stem.pop_back();
        std::wstring candidate = stem + L"…";
        gp::RectF b;
        g.MeasureString(candidate.c_str(), (INT)candidate.size(), font, gp::PointF(0.0f, 0.0f), &fmt, &b);
        if (b.Width <= maxWidth) return candidate;
    }
    return L"…";
}

}  // namespace

MiniBar::~MiniBar() {
    Destroy();
}

bool MiniBar::Init(HINSTANCE instance, HWND clickNotifyWnd, UINT clickMsg) {
    instance_ = instance;
    clickWnd_ = clickNotifyWnd;
    clickMsg_ = clickMsg;

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProcStatic;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMiniClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kMiniClass, L"", WS_POPUP,
        0, 0, (int)kWinWDip, (int)kWinHDip,
        nullptr, nullptr, instance, this);
    if (!hwnd_) return false;

    if (!LoadPngResource(instance, IDR_MINI_LIGHT, lightBg_) ||
        !LoadPngResource(instance, IDR_MINI_DARK, darkBg_)) {
        LogLine(L"failed to load embedded mini bar artwork");
        return false;
    }
    return true;
}

void MiniBar::Destroy() {
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    shown_ = false;
    ReleaseCanvas();
    ReleaseBgImage(lightBg_);
    ReleaseBgImage(darkBg_);
}

void MiniBar::ReleaseCanvas() {
    if (memDC_) {
        if (oldBitmap_) SelectObject(memDC_, oldBitmap_);
        if (hBitmap_) DeleteObject(hBitmap_);
        DeleteDC(memDC_);
    } else if (hBitmap_) {
        DeleteObject(hBitmap_);
    }
    memDC_ = nullptr;
    hBitmap_ = nullptr;
    oldBitmap_ = nullptr;
    bits_ = nullptr;
    stride_ = 0;
}

void MiniBar::ResolveTheme() {
    if (themeOverride_ == 0) {
        dark_ = false;
        return;
    }
    if (themeOverride_ == 1) {
        dark_ = true;
        return;
    }
    DWORD light = 1;
    DWORD size = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS) {
        light = 1;
    }
    dark_ = (light == 0);
}

void MiniBar::SetWaiting() {
    mode_ = Mode::Waiting;
    name_.clear();
    battery_ = BatteryLevels{};
    if (shown_) {
        ResolveTheme();
        Render();
        Apply();
    }
}

void MiniBar::SetBattery(const std::wstring& name, const BatteryLevels& battery) {
    mode_ = Mode::Battery;
    name_ = name;
    battery_ = battery;
    if (shown_) {
        ResolveTheme();
        Render();
        Apply();
    }
}

void MiniBar::ShowBar() {
    if (!hwnd_) return;

    scale_ = 1.0f;
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using GetDpiForSystemFn = UINT(WINAPI*)();
        auto getDpi = reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"));
        if (getDpi) {
            const UINT dpi = getDpi();
            if (dpi >= 96) scale_ = (float)dpi / 96.0f;
        }
    }
    scale_ = std::clamp(scale_, 1.0f, 3.0f);

    const int newW = (int)std::lround(kWinWDip * scale_);
    const int newH = (int)std::lround(kWinHDip * scale_);

    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) work = mi.rcWork;

    const int edgeGap = (int)std::lround(28.0f * scale_);
    const int barRightOffset = (int)std::lround((kBarX + kBarW) * scale_);
    const int barBottomOffset = (int)std::lround((kBarY + kBarH) * scale_);
    finalX_ = work.right - edgeGap - barRightOffset;
    finalY_ = work.bottom - edgeGap - barBottomOffset;

    if (!memDC_ || newW != winW_ || newH != winH_) {
        ReleaseCanvas();
        winW_ = newW;
        winH_ = newH;
        memDC_ = CreateCompatibleDC(nullptr);
        if (!memDC_) return;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = winW_;
        bmi.bmiHeader.biHeight = -winH_;  // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        hBitmap_ = CreateDIBSection(memDC_, &bmi, DIB_RGB_COLORS, &bits_, nullptr, 0);
        if (!hBitmap_ || !bits_) {
            ReleaseCanvas();
            return;
        }
        oldBitmap_ = SelectObject(memDC_, hBitmap_);
        stride_ = winW_ * 4;
    }

    ResolveTheme();
    Render();
    Apply();

    if (!shown_) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        shown_ = true;
    }
}

void MiniBar::HideBar() {
    if (!hwnd_ || !shown_) return;
    ShowWindow(hwnd_, SW_HIDE);
    shown_ = false;
}

void MiniBar::Apply() {
    if (!hwnd_ || !memDC_) return;
    POINT dst{finalX_, finalY_};
    SIZE size{winW_, winH_};
    POINT src{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    HDC screen = GetDC(nullptr);
    UpdateLayeredWindow(hwnd_, screen, &dst, &size, memDC_, &src, 0, &blend, ULW_ALPHA);
    if (screen) ReleaseDC(nullptr, screen);
}

void MiniBar::Render() {
    gp::Bitmap canvas(winW_, winH_, stride_, PixelFormat32bppPARGB, static_cast<BYTE*>(bits_));
    gp::Graphics g(&canvas);
    if (g.GetLastStatus() != gp::Ok) return;

    g.SetCompositingMode(gp::CompositingModeSourceOver);
    g.SetCompositingQuality(gp::CompositingQualityHighQuality);
    g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
    g.SetInterpolationMode(gp::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(gp::PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(gp::TextRenderingHintAntiAlias);
    g.Clear(gp::Color(0, 0, 0, 0));

    MiniBgImage* bg = (dark_ ? darkBg_ : lightBg_).get();
    if (bg && bg->bitmap) {
        gp::ImageAttributes attrs;
        attrs.SetWrapMode(gp::WrapModeTileFlipXY);
        g.DrawImage(bg->bitmap, gp::RectF(0.0f, 0.0f, (float)winW_, (float)winH_),
                    0.0f, 0.0f, (float)bg->bitmap->GetWidth(), (float)bg->bitmap->GetHeight(),
                    gp::UnitPixel, &attrs);
    }

    const float s = scale_;
    const Palette pal = PaletteFor(dark_);
    const float leftX = kTextLeftDip * s;
    const float titleY = kTitleCenterYDip * s;
    const float subY = kSubCenterYDip * s;
    const float maxTextW = kMaxTextWDip * s;

    if (mode_ == Mode::Waiting) {
        gp::Font titleFont(L"Microsoft YaHei UI", 13.5f * s, gp::FontStyleBold, gp::UnitPixel);
        gp::Font subFont(L"Microsoft YaHei UI", 10.8f * s, gp::FontStyleRegular, gp::UnitPixel);
        const std::wstring title = FitTextWidth(g, &titleFont, L"等待连接", maxTextW);
        const std::wstring sub = FitTextWidth(g, &subFont, L"连接 vivo 耳机后显示电量", maxTextW);
        DrawLeft(g, title, &titleFont, 13.5f * s, leftX, titleY, pal.primary);
        DrawLeft(g, sub, &subFont, 10.8f * s, leftX, subY, pal.secondary);
        return;
    }

    // Title (device name)
    std::wstring title = name_.empty() ? L"vivo 耳机" : name_;
    std::unique_ptr<gp::Font> titleFont;
    if (IsAscii(title)) {
        if (FamilyAvailable(L"Segoe UI Semibold")) {
            titleFont = std::make_unique<gp::Font>(L"Segoe UI Semibold", 13.5f * s, gp::FontStyleRegular, gp::UnitPixel);
        } else {
            titleFont = std::make_unique<gp::Font>(L"Segoe UI", 13.5f * s, gp::FontStyleBold, gp::UnitPixel);
        }
    } else {
        titleFont = std::make_unique<gp::Font>(L"Microsoft YaHei UI", 13.0f * s, gp::FontStyleBold, gp::UnitPixel);
    }
    const float titlePx = IsAscii(title) ? 13.5f * s : 13.0f * s;
    title = FitTextWidth(g, titleFont.get(), title, maxTextW);
    DrawLeft(g, title, titleFont.get(), titlePx, leftX, titleY, pal.primary);

    // Compact battery line: "左 100%   右 100%   仓 76%"
    struct Item {
        int level;
        bool charging;
        const wchar_t* label;
    };
    auto valid = [](int v) { return v >= 0 && v <= 100; };
    std::vector<Item> items;
    if (valid(battery_.left)) items.push_back({battery_.left, (battery_.charging & 1u) != 0, L"左"});
    if (valid(battery_.right)) items.push_back({battery_.right, (battery_.charging & 2u) != 0, L"右"});
    if (valid(battery_.caseLevel)) items.push_back({battery_.caseLevel, (battery_.charging & 4u) != 0, L"仓"});

    gp::Font labelFont(L"Microsoft YaHei UI", 11.5f * s, gp::FontStyleRegular, gp::UnitPixel);
    gp::Font valueFont(L"Segoe UI", 11.5f * s, gp::FontStyleBold, gp::UnitPixel);
    const float labelPx = 11.5f * s;
    const float valuePx = 11.5f * s;

    if (items.empty()) {
        DrawLeft(g, L"电量未知", &labelFont, labelPx, leftX, subY, pal.secondary);
        return;
    }

    float x = leftX;
    const float labelGap = 2.5f * s;
    const float itemGap = 12.0f * s;
    for (const Item& item : items) {
        gp::Color valueColor = pal.primary;
        if (item.charging) valueColor = pal.charging;
        else if (item.level <= 20) valueColor = pal.low;

        const std::wstring label = item.label;
        DrawLeft(g, label, &labelFont, labelPx, x, subY, pal.secondary);
        x += VisualWidth(g, label, &labelFont, labelPx) + labelGap;

        const std::wstring value = std::to_wstring(item.level) + L"%";
        DrawLeft(g, value, &valueFont, valuePx, x, subY, valueColor);
        x += VisualWidth(g, value, &valueFont, valuePx) + itemGap;
    }
}

LRESULT CALLBACK MiniBar::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<MiniBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) return self->WndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MiniBar::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST: {
            if (!shown_) return HTTRANSPARENT;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float left = kBarX * scale_;
            const float top = kBarY * scale_;
            const float right = (kBarX + kBarW) * scale_;
            const float bottom = (kBarY + kBarH) * scale_;
            if ((float)pt.x >= left && (float)pt.x < right && (float)pt.y >= top && (float)pt.y < bottom) {
                return HTCLIENT;
            }
            return HTTRANSPARENT;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_LBUTTONDOWN:
            if (mode_ == Mode::Battery && clickWnd_ && clickMsg_) {
                PostMessageW(clickWnd_, clickMsg_, 0, 0);
            }
            return 0;
        case WM_SETTINGCHANGE:
            if (lp && lstrcmpiW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") == 0) {
                if (shown_) {
                    ResolveTheme();
                    Render();
                    Apply();
                }
                return 0;
            }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            HideBar();
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
