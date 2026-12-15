#pragma once
#include "graphics.hpp"
#include "ui_helpers.hpp"
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

// Small modal card shown over the player. It uses the same translucent
// blur-behind composition surface as the main window.
class AboutPopup {
    static constexpr int width = 300, height = 242;
    static constexpr const wchar_t* links[] = {
        L"https://ilyaorange.bandcamp.com", L"https://naukograd.bandcamp.com",
        L"https://ilyaorange.gumroad.com", L"https://ko-fi.com/ilyaorange",
        L"https://boosty.to/ilyaorange"
    };
    HWND window{};
    GraphicsSurface surface;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> heading, body;
    float scale = 1;
    int focused = -1;

    static int linkY(int i) { return 62 + i * 25 + (i >= 3 ? 26 : 0); }
    int hit(int px, int py) const {
        float x = px / scale, y = py / scale;
        if (x >= width - 36 && y < 36) return 5;
        for (int i = 0; i < 5; ++i)
            if (x >= 17 && x <= width - 16 && y >= linkY(i) && y < linkY(i) + 23) return i;
        return -1;
    }
    void activate(int item) {
        if (item == 5) DestroyWindow(window);
        else if (item >= 0) ShellExecuteW(window, L"open", links[item], nullptr, nullptr, SW_SHOWNORMAL);
    }
    void draw() {
        if (!surface.beginDraw()) return;
        auto rt = surface.rt();
        auto brush = surface.brush();
        auto panel = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, width - 0.5f, height - 0.5f), 10.5f, 10.5f);
        brush->SetColor(rgba(.042f, .060f, .105f, .36f));
        rt->FillRoundedRectangle(panel, brush);
        brush->SetColor(rgba(1, 1, 1, .045f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(1, 1, width - 1, 2.2f), .6f, .6f), brush);
        brush->SetColor(rgba(1, 1, 1, .14f));
        rt->DrawRoundedRectangle(panel, brush, 1.0f);

        auto text = [&](const wchar_t* str, int x, int y, IDWriteTextFormat* format, D2D1_COLOR_F color) {
            brush->SetColor(color);
            rt->DrawTextW(str, static_cast<UINT32>(wcslen(str)), format,
                          D2D1::RectF(float(x), float(y), float(width - 8), float(y + 26)), brush);
        };
        auto white = rgba(.95f, .97f, 1);
        auto muted = rgba(.79f, .84f, .90f);
        text(L"PlayZero", 18, 10, heading.Get(), white);
        text(L"by Ilya Orange", 19, 34, body.Get(), muted);
        text(L"Support", 19, 139, body.Get(), muted);
        for (int i = 0; i < 5; ++i)
            text(links[i] + 8, 19, linkY(i), body.Get(), i == focused ? white : rgba(.66f, .84f, 1));
        text(L"\u00d7", width - 25, 8, heading.Get(), focused == 5 ? white : muted);
        surface.endDraw();
    }
    static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
        auto self = reinterpret_cast<AboutPopup*>(GetWindowLongPtrW(w, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<AboutPopup*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(w, msg, wp, lp);
        switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(w, &ps);
            self->draw();
            EndPaint(w, &ps);
            return 0;
        }
        case WM_MOUSEMOVE:
            self->focused = self->hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            SetCursor(LoadCursorW(nullptr, self->focused < 0 ? IDC_ARROW : IDC_HAND));
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_LBUTTONUP:
            self->activate(self->hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(w);
            else if (wp == VK_RETURN) self->activate(self->focused);
            else if (wp == VK_TAB) {
                self->focused = (self->focused + (GetKeyState(VK_SHIFT) < 0 ? 5 : 1) + 6) % 6;
                InvalidateRect(w, nullptr, FALSE);
            }
            return 0;
        }
        return DefWindowProcW(w, msg, wp, lp);
    }
public:
    void show(HWND owner, float requestedDpi = 0.0f) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = proc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"PlayZeroAbout";
        RegisterClassW(&cls);
        RECT parent{};
        GetWindowRect(owner, &parent);
        MONITORINFO mon{sizeof(mon)};
        GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mon);
        int dpi = requestedDpi > 0.0f ? static_cast<int>(std::lround(requestedDpi)) : static_cast<int>(GetDpiForWindow(owner));
        if (dpi <= 0) dpi = 96;
        scale = static_cast<float>(dpi) / 96.f;
        int cx = MulDiv(width, dpi, 96), cy = MulDiv(height, dpi, 96);
        int x = parent.left + ((parent.right - parent.left) - cx) / 2;
        int y = parent.top + ((parent.bottom - parent.top) - cy) / 2;
        x = std::clamp<LONG>(x, mon.rcWork.left, std::max(mon.rcWork.left, mon.rcWork.right - cx));
        y = std::clamp<LONG>(y, mon.rcWork.top, std::max(mon.rcWork.top, mon.rcWork.bottom - cy));
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, cls.lpszClassName, L"About PlayZero",
                                 WS_POPUP, x, y, cx, cy, owner, nullptr, cls.hInstance, this);
        if (!window) return;
        applyGlassFrame(window, true);
        if (!surface.initialize(window, cx, cy, float(dpi))) { DestroyWindow(window); return; }
        auto format = [&](float size, IDWriteTextFormat** out) {
            return createTextFormat(surface.dwrite(), L"Segoe UI", size, DWRITE_FONT_WEIGHT_NORMAL,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, out);
        };
        if (FAILED(format(18, &heading)) || FAILED(format(12, &body))) { DestroyWindow(window); return; }
        EnableWindow(owner, FALSE);
        HWND zorder = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_TOP;
        SetWindowPos(window, zorder, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
        SetFocus(window);
        MSG msg{};
        while (IsWindow(window) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (msg.message == WM_QUIT) PostQuitMessage(static_cast<int>(msg.wParam));
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
};
