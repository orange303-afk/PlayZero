#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>

#include <string>

inline D2D1_COLOR_F rgba(float r, float g, float b, float a = 1.0f) {
    return D2D1::ColorF(r, g, b, a);
}

void applyGlassFrame(HWND hwnd, bool acrylic);
void centerWindowOnOwner(HWND hwnd, HWND owner, int width, int height);
std::wstring formatTime(double seconds);
HRESULT createTextFormat(IDWriteFactory* dwrite,
                         const wchar_t* family,
                         float size,
                         DWRITE_FONT_WEIGHT weight,
                         DWRITE_TEXT_ALIGNMENT alignment,
                         DWRITE_PARAGRAPH_ALIGNMENT paragraph,
                         IDWriteTextFormat** outFormat);
void enableDarkTitleBarIfAny(HWND hwnd);
