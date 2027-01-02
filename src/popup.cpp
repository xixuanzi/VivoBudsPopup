#include "popup.h"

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

constexpr wchar_t kPopupClass[] = L"VivoBudsPopupCard";
constexpr UINT_PTR kAnimTimer = 1;

constexpr float kWinWDip = 480.0f;
constexpr float kWinHDip = 426.0f;
constexpr float kCardX = 40.0f;
constexpr float kCardY = 40.0f;
constexpr float kCardW = 400.0f;
constexpr float kCardH = 346.0f;

constexpr int kEnterMs = 280;
constexpr int kLeaveMs = 200;
constexpr float kRingCenterYDip = 267.0f;
constexpr float kLabelCenterYDip = 312.0f;
constexpr float kRingRadiusDip = 28.5f;
constexpr float kRingWidthDip = 5.0f;

struct Palette {
    gp::Color primary;
    gp::Color secondary;
    gp::Color muted;
    gp::Color accent;
    gp::Color charging;
    gp::Color low;
    gp::Color track;
    gp::Color badgeRing;
};

Palette PaletteFor(bool dark) {
    if (dark) {
        return {
            gp::Color(255, 244, 246, 251),  // primary
            gp::Color(255, 154, 164, 184),  // secondary
            gp::Color(255, 93, 104, 128),   // muted
            gp::Color(255, 126, 150, 255),  // accent
            gp::Color(255, 52, 211, 153),   // charging
            gp::Color(255, 255, 122, 128),  // low
            gp::Color(38, 255, 255, 255),   // track
            gp::Color(255, 24, 29, 45),     // badge ring (card colour)
        };
    }
    return {
        gp::Color(255, 20, 24, 33),
        gp::Color(255, 107, 116, 136),
        gp::Color(255, 154, 163, 181),
        gp::Color(255, 76, 107, 255),
        gp::Color(255, 34, 197, 94),
        gp::Color(255, 255, 90, 96),
        gp::Color(42, 26, 35, 56),
        gp::Color(255, 246, 249, 255),
    };
}

gp::Color WithAlpha(const gp::Color& c, BYTE alpha) {
    return gp::Color(alpha, c.GetR(), c.GetG(), c.GetB());
}

bool LoadPngResource(HINSTANCE instance, int id, std::unique_ptr<PopupBgImage>& out) {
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

    auto image = std::make_unique<PopupBgImage>();
    image->stream = stream;
    image->bitmap = bitmap;
    out = std::move(image);
    return true;
}

void ReleaseBgImage(std::unique_ptr<PopupBgImage>& image) {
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

void DrawCentered(gp::Graphics& g, const std::wstring& text, gp::Font* font,
                  float cx, float cy, float boxW, float boxH, const gp::Color& color) {
    gp::SolidBrush brush(color);
    gp::StringFormat fmt;
    fmt.SetAlignment(gp::StringAlignmentCenter);
    fmt.SetLineAlignment(gp::StringAlignmentCenter);
    fmt.SetFormatFlags(gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsNoClip);
    gp::RectF box(cx - boxW * 0.5f, cy - boxH * 0.5f, boxW, boxH);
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

PopupWindow::~PopupWindow() {
    Destroy();
}

bool PopupWindow::Init(HINSTANCE instance, HWND notifyWnd, UINT notifyMsg) {
    instance_ = instance;
    notifyWnd_ = notifyWnd;
    notifyMsg_ = notifyMsg;

    WNDCLASSW wc{};
    wc.style = 0;
    wc.lpfnWndProc = WndProcStatic;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = kPopupClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kPopupClass, L"", WS_POPUP,
        0, 0, (int)kWinWDip, (int)kWinHDip,
        nullptr, nullptr, instance, this);
    if (!hwnd_) return false;

    if (!LoadPngResource(instance, IDR_CARD_LIGHT, lightBg_) ||
        !LoadPngResource(instance, IDR_CARD_DARK, darkBg_)) {
        LogLine(L"failed to load embedded popup artwork");
        return false;
    }
    return true;
}

void PopupWindow::Destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, kAnimTimer);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    ReleaseCanvas();
    ReleaseBgImage(lightBg_);
    ReleaseBgImage(darkBg_);
    phase_ = Phase::Hidden;
}

void PopupWindow::ReleaseCanvas() {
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

void PopupWindow::Show(const PopupData& data, int themeOverride, int holdMs) {
    if (!hwnd_) return;

    data_ = data;
    holdMs_ = std::max(1000, holdMs);

    if (themeOverride == 0) {
        dark_ = false;
    } else if (themeOverride == 1) {
        dark_ = true;
    } else {
        DWORD light = 1;
        DWORD size = sizeof(light);
        if (RegGetValueW(HKEY_CURRENT_USER,
                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                         L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS) {
            light = 1;
        }
        dark_ = (light == 0);
    }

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

    winW_ = (int)std::lround(kWinWDip * scale_);
    winH_ = (int)std::lround(kWinHDip * scale_);
    startSlide_ = (int)std::lround(16.0f * scale_);
    leaveSlide_ = (int)std::lround(12.0f * scale_);

    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) work = mi.rcWork;

    // Bottom-right corner of the primary monitor's work area, above the taskbar.
    const int edgeGap = (int)std::lround(28.0f * scale_);
    const int cardRightOffset = (int)std::lround((kCardX + kCardW) * scale_);
    const int cardBottomOffset = (int)std::lround((kCardY + kCardH) * scale_);
    finalX_ = work.right - edgeGap - cardRightOffset;
    finalY_ = work.bottom - edgeGap - cardBottomOffset;

    KillTimer(hwnd_, kAnimTimer);
    ReleaseCanvas();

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

    Render();

    phase_ = Phase::Entering;
    phaseStart_ = GetTickCount64();

    // Set the layered surface before showing the window, so no stale frame can flash.
    ApplyFrame(startSlide_, 1);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetTimer(hwnd_, kAnimTimer, 15, nullptr);
    LogLine(std::wstring(L"popup shown (theme=") + (dark_ ? L"dark" : L"light") + L")");
}

void PopupWindow::Dismiss(bool immediate) {
    if (!hwnd_ || phase_ == Phase::Hidden) return;
    if (immediate) {
        KillTimer(hwnd_, kAnimTimer);
        phase_ = Phase::Hidden;
        ShowWindow(hwnd_, SW_HIDE);
        NotifyHidden();
        return;
    }
    if (phase_ == Phase::Leaving) return;
    phase_ = Phase::Leaving;
    phaseStart_ = GetTickCount64();
    SetTimer(hwnd_, kAnimTimer, 15, nullptr);
}

void PopupWindow::NotifyHidden() {
    if (notifyWnd_ && notifyMsg_) PostMessageW(notifyWnd_, notifyMsg_, 0, 0);
}

void PopupWindow::ApplyFrame(int offsetPx, int alpha) {
    if (!hwnd_ || !memDC_) return;
    POINT dst{finalX_, finalY_ + offsetPx};
    SIZE size{winW_, winH_};
    POINT src{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = (BYTE)std::clamp(alpha, 0, 255);
    blend.AlphaFormat = AC_SRC_ALPHA;

    HDC screen = GetDC(nullptr);
    UpdateLayeredWindow(hwnd_, screen, &dst, &size, memDC_, &src, 0, &blend, ULW_ALPHA);
    if (screen) ReleaseDC(nullptr, screen);
}

void PopupWindow::Tick() {
    if (phase_ == Phase::Hidden) return;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG elapsed = now - phaseStart_;
    int offset = 0;
    int alpha = 255;

    switch (phase_) {
        case Phase::Entering: {
            if (elapsed >= (ULONGLONG)kEnterMs) {
                phase_ = Phase::Visible;
                phaseStart_ = now;
                offset = 0;
                alpha = 255;
            } else {
                const float u = (float)elapsed / (float)kEnterMs;
                const float eased = 1.0f - std::pow(1.0f - u, 3.0f);
                offset = (int)std::lround(startSlide_ * (1.0f - eased));
                alpha = std::max(1, (int)std::lround(255.0f * eased));
            }
            break;
        }
        case Phase::Visible: {
            if (elapsed >= (ULONGLONG)holdMs_) {
                phase_ = Phase::Leaving;
                phaseStart_ = now;
                offset = 0;
                alpha = 255;
            }
            break;
        }
        case Phase::Leaving: {
            if (elapsed >= (ULONGLONG)kLeaveMs) {
                KillTimer(hwnd_, kAnimTimer);
                phase_ = Phase::Hidden;
                ShowWindow(hwnd_, SW_HIDE);
                NotifyHidden();
                return;
            }
            const float u = (float)elapsed / (float)kLeaveMs;
            const float eased = u * u;
            offset = (int)std::lround(leaveSlide_ * eased);
            alpha = std::clamp((int)std::lround(255.0f * (1.0f - eased)), 0, 255);
            break;
        }
        default:
            return;
    }
    ApplyFrame(offset, alpha);
}

void PopupWindow::Render() {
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

    PopupBgImage* bg = (dark_ ? darkBg_ : lightBg_).get();
    if (bg && bg->bitmap) {
        gp::ImageAttributes attrs;
        attrs.SetWrapMode(gp::WrapModeTileFlipXY);
        g.DrawImage(bg->bitmap, gp::RectF(0.0f, 0.0f, (float)winW_, (float)winH_),
                    0.0f, 0.0f, (float)bg->bitmap->GetWidth(), (float)bg->bitmap->GetHeight(),
                    gp::UnitPixel, &attrs);
    }

    const float s = scale_;
    auto px = [s](float cardDipX) { return (kCardX + cardDipX) * s; };
    auto py = [s](float cardDipY) { return (kCardY + cardDipY) * s; };

    const Palette pal = PaletteFor(dark_);
    const BatteryLevels& battery = data_.battery;

    // ---- Device name ----
    std::wstring name = data_.deviceName.empty() ? L"vivo TWS" : data_.deviceName;
    std::unique_ptr<gp::Font> nameFont;
    if (IsAscii(name)) {
        if (FamilyAvailable(L"Segoe UI Semibold")) {
            nameFont = std::make_unique<gp::Font>(L"Segoe UI Semibold", 20.5f * s, gp::FontStyleRegular, gp::UnitPixel);
        } else {
            nameFont = std::make_unique<gp::Font>(L"Segoe UI", 20.5f * s, gp::FontStyleBold, gp::UnitPixel);
        }
    } else {
        nameFont = std::make_unique<gp::Font>(L"Microsoft YaHei UI", 20.0f * s, gp::FontStyleBold, gp::UnitPixel);
    }
    name = FitTextWidth(g, nameFont.get(), name, 342.0f * s);
    DrawCentered(g, name, nameFont.get(), px(200.0f), py(207.0f), 368.0f * s, 36.0f * s, pal.primary);

    // ---- Battery rings ----
    struct Item {
        int level;
        bool charging;
        const wchar_t* label;
    };
    auto valid = [](int v) { return v >= 0 && v <= 100; };
    std::vector<Item> items;
    if (valid(battery.left)) items.push_back({battery.left, (battery.charging & 1u) != 0, L"左耳"});
    if (valid(battery.right)) items.push_back({battery.right, (battery.charging & 2u) != 0, L"右耳"});
    if (valid(battery.caseLevel)) items.push_back({battery.caseLevel, (battery.charging & 4u) != 0, L"充电仓"});
    if (items.empty()) {
        items.push_back({-1, false, L"左耳"});
        items.push_back({-1, false, L"右耳"});
        items.push_back({-1, false, L"充电仓"});
    }

    const int count = (int)items.size();
    float centers[3] = {200.0f, 200.0f, 200.0f};
    if (count == 3) {
        centers[0] = 94.0f;
        centers[1] = 200.0f;
        centers[2] = 306.0f;
    } else if (count == 2) {
        centers[0] = 134.0f;
        centers[1] = 266.0f;
    }

    gp::Font numFont(L"Segoe UI", 20.5f * s, gp::FontStyleBold, gp::UnitPixel);
    gp::Font pctFont(L"Segoe UI", 9.5f * s, gp::FontStyleBold, gp::UnitPixel);
    gp::Font unknownFont(L"Segoe UI", 17.0f * s, gp::FontStyleRegular, gp::UnitPixel);
    gp::Font labelFont(L"Microsoft YaHei UI", 12.5f * s, gp::FontStyleRegular, gp::UnitPixel);

    const float R = kRingRadiusDip * s;
    const float ringW = kRingWidthDip * s;
    const float numPad = 20.5f * s / 6.0f;
    const float pctPad = 9.5f * s / 6.0f;

    for (int i = 0; i < count; ++i) {
        const Item& item = items[i];
        const float cx = px(centers[i]);
        const float cy = py(kRingCenterYDip);
        const bool known = item.level >= 0;

        gp::Color progress = pal.accent;
        if (item.charging) progress = pal.charging;
        else if (known && item.level <= 20) progress = pal.low;

        // Track + soft inner tint
        if (known) {
            gp::SolidBrush inner(WithAlpha(progress, dark_ ? 26 : 15));
            const float fillR = R - ringW * 0.5f + 0.6f * s;
            g.FillEllipse(&inner, cx - fillR, cy - fillR, fillR * 2.0f, fillR * 2.0f);
        }
        gp::Pen trackPen(pal.track, ringW);
        trackPen.SetAlignment(gp::PenAlignmentCenter);
        g.DrawEllipse(&trackPen, cx - R, cy - R, R * 2.0f, R * 2.0f);

        if (known && item.level > 0) {
            gp::Pen arcPen(progress, ringW);
            arcPen.SetStartCap(gp::LineCapRound);
            arcPen.SetEndCap(gp::LineCapRound);
            const float sweep = item.level >= 100 ? 359.9f : 360.0f * (float)item.level / 100.0f;
            g.DrawArc(&arcPen, cx - R, cy - R, R * 2.0f, R * 2.0f, -90.0f, sweep);
        }

        if (!known) {
            DrawCentered(g, L"—", &unknownFont, cx, cy - 1.0f * s, 80.0f * s, 40.0f * s, pal.muted);
        } else {
            wchar_t num[8];
            swprintf(num, 8, L"%d", item.level);
            const std::wstring numText = num;

            gp::StringFormat mf;
            mf.SetFormatFlags(gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsMeasureTrailingSpaces);
            gp::RectF nb, pb;
            g.MeasureString(numText.c_str(), (INT)numText.size(), &numFont, gp::PointF(0, 0), &mf, &nb);
            g.MeasureString(L"%", 1, &pctFont, gp::PointF(0, 0), &mf, &pb);

            const float numW = std::max(1.0f, nb.Width - 2.0f * numPad);
            const float pctW = std::max(1.0f, pb.Width - 2.0f * pctPad);
            const float gap = 1.0f * s;
            const float totalW = numW + gap + pctW;
            const float numCx = cx - totalW * 0.5f + numW * 0.5f;
            const float pctCx = cx + totalW * 0.5f - pctW * 0.5f;

            DrawCentered(g, numText, &numFont, numCx, cy - 0.8f * s, 120.0f * s, 60.0f * s, pal.primary);
            DrawCentered(g, L"%", &pctFont, pctCx, cy + 4.6f * s, 40.0f * s, 40.0f * s, WithAlpha(pal.primary, 185));
        }

        // Label
        DrawCentered(g, item.label, &labelFont, cx, py(kLabelCenterYDip), 110.0f * s, 26.0f * s,
                     known ? pal.secondary : pal.muted);

        // Charging bolt badge
        if (item.charging && known) {
            const float bx = cx + R * 0.76f;
            const float by = cy - R * 0.76f;
            const float outer = 9.4f * s;
            const float inner = 7.7f * s;
            gp::SolidBrush outerBrush(pal.badgeRing);
            g.FillEllipse(&outerBrush, bx - outer, by - outer, outer * 2.0f, outer * 2.0f);
            gp::SolidBrush innerBrush(pal.charging);
            g.FillEllipse(&innerBrush, bx - inner, by - inner, inner * 2.0f, inner * 2.0f);

            static const float kx[6] = {1.2f, -2.8f, -0.2f, -1.4f, 2.9f, 0.3f};
            static const float ky[6] = {-5.0f, 0.8f, 0.8f, 5.0f, -1.3f, -1.3f};
            gp::PointF pts[6];
            for (int j = 0; j < 6; ++j) {
                pts[j] = gp::PointF(bx + kx[j] * 0.9f * s, by + ky[j] * 0.9f * s);
            }
            gp::SolidBrush bolt(gp::Color(255, 255, 255, 255));
            g.FillPolygon(&bolt, pts, 6);
        }
    }
}

LRESULT CALLBACK PopupWindow::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<PopupWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) return self->WndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT PopupWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST: {
            if (phase_ == Phase::Hidden) return HTTRANSPARENT;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float left = kCardX * scale_;
            const float top = kCardY * scale_;
            const float right = (kCardX + kCardW) * scale_;
            const float bottom = (kCardY + kCardH) * scale_;
            if ((float)pt.x >= left && (float)pt.x < right && (float)pt.y >= top && (float)pt.y < bottom) {
                return HTCLIENT;
            }
            return HTTRANSPARENT;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_LBUTTONDOWN:
            if (IsVisible()) Dismiss(false);
            return 0;
        case WM_TIMER:
            if (wp == kAnimTimer) Tick();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            Dismiss(true);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}
