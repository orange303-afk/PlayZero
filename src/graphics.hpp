#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

// Small Direct2D surface for a top-level window. Prefers a premultiplied
// DirectComposition swap chain (so the DWM acrylic backdrop shows through),
// and falls back to a classic HWND render target when that is unavailable.
class GraphicsSurface {
public:
    GraphicsSurface() = default;
    ~GraphicsSurface();

    GraphicsSurface(const GraphicsSurface&) = delete;
    GraphicsSurface& operator=(const GraphicsSurface&) = delete;

    bool initialize(HWND hwnd, UINT width, UINT height, float dpi);
    void shutdown();
    bool resize(UINT width, UINT height, float dpi);

    bool beginDraw();
    void endDraw();

    ID2D1RenderTarget* rt() const;
    ID2D1SolidColorBrush* brush() const;
    ID2D1Factory1* factory() const { return d2dFactory_.Get(); }
    IDWriteFactory* dwrite() const { return dwrite_.Get(); }
    bool isComposition() const { return composition_; }
    UINT pixelWidth() const { return width_; }
    UINT pixelHeight() const { return height_; }

private:
    bool initComposition(HWND hwnd, UINT width, UINT height, float dpi);
    bool initHwndTarget(HWND hwnd, UINT width, UINT height, float dpi);
    bool createTargetBitmap();
    void releaseBitmaps();

    HWND hwnd_ = nullptr;
    UINT width_ = 0;
    UINT height_ = 0;
    float dpi_ = 96.0f;
    bool composition_ = false;

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dContext_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> dcompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> dcompVisual_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> hwndTarget_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
};
