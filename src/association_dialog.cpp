#include "association_dialog.hpp"
#include "formats.hpp"
#include "ui_helpers.hpp"

#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {
constexpr wchar_t kDialogClass[] = L"PlayZeroAssociationDialog";
constexpr int kHotClose = 1000;
constexpr int kHotSelectAll = 1001;
constexpr int kHotDeselectAll = 1002;
constexpr int kHotCancel = 1003;
constexpr int kHotOk = 1004;

bool pointIn(float x, float y, float l, float t, float r, float b) {
    return x >= l && x <= r && y >= t && y <= b;
}

void drawTextLeft(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* fmt,
                  const std::wstring& text, float x, float y, float w, float h, const D2D1_COLOR_F& color) {
    br->SetColor(color);
    D2D1_RECT_F rect = D2D1::RectF(x, y, x + w, y + h);
    rt->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, rect, br,
                  D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
} // namespace

AssociationDialog::AssociationDialog(HWND owner, const std::vector<std::wstring>& initiallySelected)
    : owner_(owner) {
    selected_.fill(false);
    for (int i = 0; i < kFormatCount; ++i) {
        std::wstring ext = kAssociationFormats[static_cast<size_t>(i)];
        std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        for (const auto& s : initiallySelected) {
            if (_wcsicmp(s.c_str(), ext.c_str()) == 0) {
                selected_[static_cast<size_t>(i)] = true;
                break;
            }
        }
    }
}

AssociationDialog::~AssociationDialog() {
    surface_.shutdown();
}

bool AssociationDialog::initSurface() {
    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    if (dpi_ <= 0.0f) dpi_ = 96.0f;
    scale_ = dpi_ / 96.0f;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (!surface_.initialize(hwnd_, static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                             static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)), dpi_)) {
        return false;
    }
    createFormats();
    surfaceReady_ = true;
    return true;
}

void AssociationDialog::createFormats() {
    IDWriteFactory* dw = surface_.dwrite();
    if (!dw) return;
    createTextFormat(dw, L"Segoe UI", 16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT_NEAR, &titleFormat_);
    createTextFormat(dw, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT_NEAR, &subtitleFormat_);
    createTextFormat(dw, L"Segoe UI", 12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, &itemFormat_);
    createTextFormat(dw, L"Segoe UI", 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, &linkFormat_);
    createTextFormat(dw, L"Segoe UI", 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, &buttonFormat_);
    if (surface_.factory()) {
        D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        surface_.factory()->CreateStrokeStyle(&props, nullptr, 0, &roundStroke_);
    }
}

int AssociationDialog::hitTest(float x, float y) const {
    if (pointIn(x, y, 444, 4, 480, 40)) return kHotClose;
    if (pointIn(x, y, 18, 492, 86, 524)) return kHotSelectAll;
    if (pointIn(x, y, 92, 492, 184, 524)) return kHotDeselectAll;
    if (pointIn(x, y, 280, 490, 360, 524)) return kHotCancel;
    if (pointIn(x, y, 370, 490, 452, 524)) return kHotOk;
    for (int i = 0; i < kFormatCount; ++i) {
        int col = i % kColumns;
        int row = i / kColumns;
        float cx = kColX[col];
        float cy = kGridTop + row * kRowHeight;
        if (pointIn(x, y, cx - 6, cy - 1, cx + 140, cy + kRowHeight - 1)) return i;
    }
    return -1;
}

void AssociationDialog::setHot(int hot) {
    if (hot_ == hot) return;
    hot_ = hot;
    if (hot_ >= 0) SetCursor(LoadCursorW(nullptr, hot_ >= kHotClose ? IDC_HAND : IDC_HAND));
    else SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void AssociationDialog::updateTrackLeave() {
    if (!trackingLeave_) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);
        trackingLeave_ = true;
    }
}

void AssociationDialog::handleClick(float x, float y) {
    int hit = hitTest(x, y);
    if (hit >= 0 && hit < kFormatCount) {
        selected_[static_cast<size_t>(hit)] = !selected_[static_cast<size_t>(hit)];
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (hit == kHotSelectAll) {
        selected_.fill(true);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (hit == kHotDeselectAll) {
        selected_.fill(false);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (hit == kHotOk) {
        accepted_ = true;
        DestroyWindow(hwnd_);
    } else if (hit == kHotCancel || hit == kHotClose) {
        DestroyWindow(hwnd_);
    }
}

void AssociationDialog::draw() {
    if (!surfaceReady_) return;
    ID2D1RenderTarget* rt = surface_.rt();
    ID2D1SolidColorBrush* br = surface_.brush();
    if (!rt || !br) return;
    if (!surface_.beginDraw()) return;

    const float W = kWidth, H = kHeight;

    // Glass panel.
    br->SetColor(rgba(0.045f, 0.060f, 0.105f, 0.80f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), 9.0f, 9.0f), br);
    br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.14f));
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), 9.0f, 9.0f), br, 1.0f);

    // Header.
    if (titleFormat_) {
        drawTextLeft(rt, br, titleFormat_.Get(), L"File associations", 24.0f, 14.0f, 380.0f, 24.0f, rgba(0.96f, 0.97f, 1.0f, 0.96f));
    }
    if (subtitleFormat_) {
        drawTextLeft(rt, br, subtitleFormat_.Get(), L"Choose the file types PlayZero offers to open.", 24.0f, 41.0f, 420.0f, 18.0f, rgba(0.82f, 0.86f, 0.95f, 0.64f));
    }
    br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.09f));
    rt->DrawLine(D2D1::Point2F(24.0f, 70.0f), D2D1::Point2F(W - 24.0f, 70.0f), br, 1.0f);

    // Close X.
    {
        bool hover = (hot_ == kHotClose);
        if (hover) {
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.10f));
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(447.0f, 8.0f, 475.0f, 36.0f), 7.0f, 7.0f), br);
        }
        br->SetColor(rgba(0.96f, 0.97f, 1.0f, hover ? 1.0f : 0.62f));
        rt->DrawLine(D2D1::Point2F(456.5f, 17.5f), D2D1::Point2F(465.5f, 26.5f), br, 1.5f, roundStroke_.Get());
        rt->DrawLine(D2D1::Point2F(465.5f, 17.5f), D2D1::Point2F(456.5f, 26.5f), br, 1.5f, roundStroke_.Get());
    }

    // Hovered row background.
    if (hot_ >= 0 && hot_ < kFormatCount) {
        int col = hot_ % kColumns;
        int row = hot_ / kColumns;
        float cx = kColX[col];
        float cy = kGridTop + row * kRowHeight;
        br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.07f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.0f, cy - 1.0f, cx + 138.0f, cy + kRowHeight - 1.0f), 5.0f, 5.0f), br);
    }

    // Checkboxes grid.
    for (int i = 0; i < kFormatCount; ++i) {
        int col = i % kColumns;
        int row = i / kColumns;
        float cx = kColX[col];
        float cy = kGridTop + row * kRowHeight;
        float bx = cx;
        float by = cy + 3.5f;
        bool isHot = (hot_ == i);
        bool on = selected_[static_cast<size_t>(i)];

        D2D1_RECT_F box = D2D1::RectF(bx, by, bx + 13.0f, by + 13.0f);
        D2D1_ROUNDED_RECT rbox = D2D1::RoundedRect(box, 3.6f, 3.6f);
        if (on) {
            br->SetColor(isHot ? rgba(0.62f, 0.84f, 1.0f, 1.0f) : rgba(0.45f, 0.73f, 1.0f, 1.0f));
            rt->FillRoundedRectangle(rbox, br);
            br->SetColor(rgba(0.035f, 0.065f, 0.12f, 0.96f));
            rt->DrawLine(D2D1::Point2F(bx + 3.1f, by + 6.7f), D2D1::Point2F(bx + 5.6f, by + 9.2f), br, 1.7f, roundStroke_.Get());
            rt->DrawLine(D2D1::Point2F(bx + 5.6f, by + 9.2f), D2D1::Point2F(bx + 9.9f, by + 4.2f), br, 1.7f, roundStroke_.Get());
        } else {
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, isHot ? 0.10f : 0.045f));
            rt->FillRoundedRectangle(rbox, br);
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, isHot ? 0.68f : 0.34f));
            rt->DrawRoundedRectangle(rbox, br, 1.15f);
        }

        if (itemFormat_) {
            std::wstring ext = kAssociationFormats[static_cast<size_t>(i)];
            drawTextLeft(rt, br, itemFormat_.Get(), ext, bx + 21.0f, cy, 115.0f, kRowHeight,
                         rgba(0.94f, 0.96f, 1.0f, isHot ? 1.0f : (on ? 0.90f : 0.76f)));
        }
    }

    // Footer divider.
    br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.08f));
    rt->DrawLine(D2D1::Point2F(24.0f, 476.0f), D2D1::Point2F(W - 24.0f, 476.0f), br, 1.0f);

    // Select all / Deselect all links.
    if (linkFormat_) {
        bool hAll = (hot_ == kHotSelectAll);
        bool hNone = (hot_ == kHotDeselectAll);
        drawTextLeft(rt, br, linkFormat_.Get(), L"Select all", 24.0f, 492.0f, 64.0f, 30.0f, rgba(hAll ? 0.82f : 0.64f, hAll ? 0.92f : 0.78f, 1.0f, hAll ? 1.0f : 0.82f));
        if (hAll) {
            br->SetColor(rgba(0.74f, 0.86f, 1.0f, 0.85f));
            rt->DrawLine(D2D1::Point2F(24.0f, 514.0f), D2D1::Point2F(79.0f, 514.0f), br, 1.0f);
        }
        drawTextLeft(rt, br, linkFormat_.Get(), L"Deselect all", 100.0f, 492.0f, 82.0f, 30.0f, rgba(hNone ? 0.82f : 0.64f, hNone ? 0.92f : 0.78f, 1.0f, hNone ? 1.0f : 0.82f));
        if (hNone) {
            br->SetColor(rgba(0.74f, 0.86f, 1.0f, 0.85f));
            rt->DrawLine(D2D1::Point2F(100.0f, 514.0f), D2D1::Point2F(172.0f, 514.0f), br, 1.0f);
        }
    }

    // Cancel button.
    {
        bool hover = (hot_ == kHotCancel);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(280.0f, 490.0f, 360.0f, 520.0f), 6.0f, 6.0f);
        br->SetColor(rgba(1.0f, 1.0f, 1.0f, hover ? 0.12f : 0.065f));
        rt->FillRoundedRectangle(rr, br);
        br->SetColor(rgba(1.0f, 1.0f, 1.0f, hover ? 0.34f : 0.20f));
        rt->DrawRoundedRectangle(rr, br, 1.0f);
        if (buttonFormat_) {
            br->SetColor(rgba(0.95f, 0.97f, 1.0f, 0.90f));
            D2D1_RECT_F tr = D2D1::RectF(280.0f, 490.0f, 360.0f, 520.0f);
            rt->DrawTextW(L"Cancel", 6, buttonFormat_.Get(), tr, br);
        }
    }

    // OK button.
    {
        bool hover = (hot_ == kHotOk);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(370.0f, 490.0f, 450.0f, 520.0f), 6.0f, 6.0f);
        br->SetColor(hover ? rgba(0.68f, 0.87f, 1.0f, 1.0f) : rgba(0.52f, 0.79f, 1.0f, 0.95f));
        rt->FillRoundedRectangle(rr, br);
        if (buttonFormat_) {
            br->SetColor(rgba(0.035f, 0.070f, 0.12f, 0.96f));
            D2D1_RECT_F tr = D2D1::RectF(370.0f, 490.0f, 450.0f, 520.0f);
            rt->DrawTextW(L"OK", 2, buttonFormat_.Get(), tr, br);
        }
    }

    surface_.endDraw();
}

LRESULT CALLBACK AssociationDialog::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AssociationDialog* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<AssociationDialog*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AssociationDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->WndProc(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT AssociationDialog::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        draw();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        if (surfaceReady_) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            surface_.resize(static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                            static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)),
                            static_cast<float>(GetDpiForWindow(hwnd)));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        dpi_ = static_cast<float>(HIWORD(wParam));
        if (dpi_ <= 0.0f) dpi_ = 96.0f;
        scale_ = dpi_ / 96.0f;
        auto* suggested = reinterpret_cast<RECT*>(lParam);
        if (suggested) {
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        float x = pxToDip(GET_X_LPARAM(lParam));
        float y = pxToDip(GET_Y_LPARAM(lParam));
        setHot(hitTest(x, y));
        updateTrackLeave();
        return 0;
    }
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        setHot(-1);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, hot_ >= 0 ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        float x = pxToDip(GET_X_LPARAM(lParam));
        float y = pxToDip(GET_Y_LPARAM(lParam));
        handleClick(x, y);
        return 0;
    }
    case WM_NCHITTEST: {
        POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &p);
        float x = pxToDip(p.x);
        float y = pxToDip(p.y);
        if (hitTest(x, y) >= 0) return HTCLIENT;
        return HTCAPTION;
    }
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (wParam == VK_RETURN) {
            accepted_ = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (hwnd_ == hwnd) hwnd_ = nullptr;
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool AssociationDialog::showModal() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = StaticWndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kDialogClass;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    if (!GetClassInfoExW(inst, kDialogClass, &wc)) {
        RegisterClassExW(&wc);
    }

    float dpi = owner_ ? static_cast<float>(GetDpiForWindow(owner_)) : static_cast<float>(GetDpiForSystem());
    if (dpi <= 0.0f) dpi = 96.0f;
    float scale = dpi / 96.0f;
    int widthPx = static_cast<int>(std::lround(kWidth * scale));
    int heightPx = static_cast<int>(std::lround(kHeight * scale));

    RECT ownerRect{};
    if (owner_) GetWindowRect(owner_, &ownerRect);
    int x = ownerRect.left + ((ownerRect.right - ownerRect.left) - widthPx) / 2;
    int y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - heightPx) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kDialogClass, L"File associations", WS_POPUP,
                                x, y, widthPx, heightPx, owner_, nullptr, inst, this);
    if (!hwnd) return false;
    hwnd_ = hwnd;
    applyGlassFrame(hwnd, true);
    if (!initSurface()) {
        DestroyWindow(hwnd);
        return false;
    }
    if (owner_) EnableWindow(owner_, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    HWND localHwnd = hwnd;
    MSG msg{};
    while (IsWindow(localHwnd)) {
        BOOL r = GetMessageW(&msg, nullptr, 0, 0);
        if (r <= 0) {
            if (r == 0) PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner_) {
        EnableWindow(owner_, TRUE);
        SetForegroundWindow(owner_);
    }
    surface_.shutdown();
    surfaceReady_ = false;
    hwnd_ = nullptr;
    return accepted_;
}

std::vector<std::wstring> AssociationDialog::selectedExtensions() const {
    std::vector<std::wstring> out;
    for (int i = 0; i < kFormatCount; ++i) {
        if (selected_[static_cast<size_t>(i)]) out.emplace_back(kAssociationFormats[static_cast<size_t>(i)]);
    }
    return out;
}
