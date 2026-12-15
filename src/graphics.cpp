#include "graphics.hpp"

#include <algorithm>

using Microsoft::WRL::ComPtr;

GraphicsSurface::~GraphicsSurface() { shutdown(); }

void GraphicsSurface::releaseBitmaps() {
    if (d2dContext_) d2dContext_->SetTarget(nullptr);
    targetBitmap_.Reset();
    brush_.Reset();
}

void GraphicsSurface::shutdown() {
    releaseBitmaps();
    hwndTarget_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    dcompDevice_.Reset();
    swapChain_.Reset();
    d2dContext_.Reset();
    d2dDevice_.Reset();
    d2dFactory_.Reset();
    d3dContext_.Reset();
    d3dDevice_.Reset();
    dwrite_.Reset();
    composition_ = false;
    hwnd_ = nullptr;
}

bool GraphicsSurface::createTargetBitmap() {
    ComPtr<IDXGISurface> surface;
    HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface));
    if (FAILED(hr)) return false;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);
    hr = d2dContext_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &targetBitmap_);
    if (FAILED(hr)) return false;
    d2dContext_->SetTarget(targetBitmap_.Get());
    d2dContext_->SetDpi(dpi_, dpi_);
    d2dContext_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    d2dContext_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return true;
}

bool GraphicsSurface::initComposition(HWND hwnd, UINT width, UINT height, float dpi) {
    hwnd_ = hwnd;
    width_ = width;
    height_ = height;
    dpi_ = dpi;

    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   creationFlags, levels, _countof(levels), D3D11_SDK_VERSION,
                                   &d3dDevice_, &obtained, &d3dContext_);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                               creationFlags, levels, _countof(levels), D3D11_SDK_VERSION,
                               &d3dDevice_, &obtained, &d3dContext_);
    }
    if (FAILED(hr)) return false;

    ComPtr<IDXGIDevice> dxgiDevice;
    hr = d3dDevice_.As(&dxgiDevice);
    if (FAILED(hr)) return false;
    ComPtr<IDXGIAdapter> adapter;
    hr = dxgiDevice->GetAdapter(&adapter);
    if (FAILED(hr)) return false;
    ComPtr<IDXGIFactory2> factory;
    hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return false;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = std::max<UINT>(1, width);
    desc.Height = std::max<UINT>(1, height);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    hr = factory->CreateSwapChainForComposition(d3dDevice_.Get(), &desc, nullptr, &swapChain_);
    if (FAILED(hr)) return false;

    D2D1_FACTORY_OPTIONS opts{};
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                           &opts, reinterpret_cast<void**>(d2dFactory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    hr = d2dFactory_->CreateDevice(dxgiDevice.Get(), &d2dDevice_);
    if (FAILED(hr)) return false;
    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dContext_);
    if (FAILED(hr)) return false;
    d2dContext_->SetUnitMode(D2D1_UNIT_MODE_DIPS);
    if (!createTargetBitmap()) return false;
    hr = d2dContext_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
    if (FAILED(hr)) return false;

    hr = DCompositionCreateDevice(dxgiDevice.Get(), __uuidof(IDCompositionDevice),
                                  reinterpret_cast<void**>(dcompDevice_.GetAddressOf()));
    if (FAILED(hr)) return false;
    hr = dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget_);
    if (FAILED(hr)) return false;
    hr = dcompDevice_->CreateVisual(&dcompVisual_);
    if (FAILED(hr)) return false;
    hr = dcompVisual_->SetContent(swapChain_.Get());
    if (FAILED(hr)) return false;
    hr = dcompTarget_->SetRoot(dcompVisual_.Get());
    if (FAILED(hr)) return false;
    hr = dcompDevice_->Commit();
    if (FAILED(hr)) return false;

    composition_ = true;
    return true;
}

bool GraphicsSurface::initHwndTarget(HWND hwnd, UINT width, UINT height, float dpi) {
    shutdown();
    hwnd_ = hwnd;
    width_ = width;
    height_ = height;
    dpi_ = dpi;

    D2D1_FACTORY_OPTIONS opts{};
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                   &opts, reinterpret_cast<void**>(d2dFactory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);
    D2D1_SIZE_U pixelSize = D2D1::SizeU(std::max<UINT>(1, width), std::max<UINT>(1, height));
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(hwnd, pixelSize);
    hr = d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &hwndTarget_);
    if (FAILED(hr)) return false;
    hr = hwndTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
    if (FAILED(hr)) return false;
    composition_ = false;
    return true;
}

bool GraphicsSurface::initialize(HWND hwnd, UINT width, UINT height, float dpi) {
    shutdown();
    if (initComposition(hwnd, width, height, dpi)) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
        return true;
    }
    shutdown();
    // The HWND fallback needs a redirection bitmap to present its pixels.
    auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (style & WS_EX_NOREDIRECTIONBITMAP)
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_NOREDIRECTIONBITMAP);
    if (!initHwndTarget(hwnd, width, height, dpi)) return false;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
    return true;
}

bool GraphicsSurface::resize(UINT width, UINT height, float dpi) {
    width = std::max<UINT>(1, width);
    height = std::max<UINT>(1, height);
    if (composition_) {
        releaseBitmaps();
        HRESULT hr = swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) return false;
        width_ = width;
        height_ = height;
        dpi_ = dpi;
        if (!createTargetBitmap()) return false;
        return SUCCEEDED(d2dContext_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_));
    }
    if (hwndTarget_) {
        width_ = width;
        height_ = height;
        dpi_ = dpi;
        hwndTarget_->SetDpi(dpi, dpi);
        HRESULT hr = hwndTarget_->Resize(D2D1::SizeU(width, height));
        if (FAILED(hr)) return false;
        brush_.Reset();
        return SUCCEEDED(hwndTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_));
    }
    return false;
}

bool GraphicsSurface::beginDraw() {
    ID2D1RenderTarget* target = rt();
    if (!target) return false;
    target->BeginDraw();
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    if (composition_) target->Clear(D2D1::ColorF(0, 0, 0, 0));
    else target->Clear(D2D1::ColorF(0x111622));
    return true;
}

void GraphicsSurface::endDraw() {
    ID2D1RenderTarget* target = rt();
    if (!target) return;
    HRESULT hr = target->EndDraw();
    if (FAILED(hr)) return;
    if (composition_ && swapChain_) swapChain_->Present(1, 0);
}

ID2D1RenderTarget* GraphicsSurface::rt() const {
    if (composition_) return d2dContext_.Get();
    return hwndTarget_.Get();
}

ID2D1SolidColorBrush* GraphicsSurface::brush() const { return brush_.Get(); }
