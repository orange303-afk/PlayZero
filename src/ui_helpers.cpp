#include "ui_helpers.hpp"

#include <dwmapi.h>
#include <cmath>
#include <cstdio>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMSBT_TRANSIENTWINDOW
#define DWMSBT_TRANSIENTWINDOW 3
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

void applyGlassFrame(HWND hwnd, bool acrylic) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    // Ask DWM for an acrylic backdrop and rounded corners (Windows 11).
    DWORD backdrop = acrylic ? DWMSBT_TRANSIENTWINDOW : 1 /* DWMSBT_MAINWINDOW */;
    // Desktop blur stays translucent when the player loses focus; system
    // transient acrylic can turn into an opaque theme colour in that state.
    struct AccentPolicy { int state, flags; DWORD tint; int animation; };
    struct AttributeData { int attribute; void* data; SIZE_T bytes; };
    using SetCompositionAttribute = BOOL(WINAPI*)(HWND, AttributeData*);
    auto apply = reinterpret_cast<SetCompositionAttribute>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    AccentPolicy accent{3 /* ACCENT_ENABLE_BLURBEHIND */, 0, 0, 0};
    AttributeData attr{19 /* WCA_ACCENT_POLICY */, &accent, sizeof(accent)};
    if (!acrylic || !apply || !apply(hwnd, &attr))
        DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    // Make the whole window the non-client frame so the backdrop covers it.
    MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    // Suppress the default light/dark DWM border; we paint our own hairline.
    COLORREF border = 0xfffffffe; // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
}

void centerWindowOnOwner(HWND hwnd, HWND owner, int width, int height) {
    RECT target{};
    if (owner && IsWindow(owner)) {
        RECT o{};
        GetWindowRect(owner, &o);
        target = o;
    } else {
        MONITORINFO mi{sizeof(mi)};
        POINT cursor{};
        GetCursorPos(&cursor);
        HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        if (mon && GetMonitorInfoW(mon, &mi)) target = mi.rcWork;
        else {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &target, 0);
        }
    }
    int x = target.left + ((target.right - target.left) - width) / 2;
    int y = target.top + ((target.bottom - target.top) - height) / 2;
    SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

std::wstring formatTime(double seconds) {
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return L"0:00";
    long long total = static_cast<long long>(std::llround(seconds));
    int h = static_cast<int>(total / 3600);
    int m = static_cast<int>((total % 3600) / 60);
    int s = static_cast<int>(total % 60);
    wchar_t buf[32];
    if (h > 0) swprintf_s(buf, L"%d:%02d:%02d", h, m, s);
    else swprintf_s(buf, L"%d:%02d", m, s);
    return buf;
}

HRESULT createTextFormat(IDWriteFactory* dwrite,
                         const wchar_t* family,
                         float size,
                         DWRITE_FONT_WEIGHT weight,
                         DWRITE_TEXT_ALIGNMENT alignment,
                         DWRITE_PARAGRAPH_ALIGNMENT paragraph,
                         IDWriteTextFormat** outFormat) {
    if (!dwrite || !outFormat) return E_INVALIDARG;
    HRESULT hr = dwrite->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, size, L"", outFormat);
    if (FAILED(hr)) return hr;
    (*outFormat)->SetTextAlignment(alignment);
    (*outFormat)->SetParagraphAlignment(paragraph);
    (*outFormat)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return S_OK;
}

void enableDarkTitleBarIfAny(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
}
