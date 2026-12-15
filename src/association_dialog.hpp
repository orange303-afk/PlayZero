#pragma once

#include "graphics.hpp"

#include <array>
#include <string>
#include <vector>
#include <wrl/client.h>

class AssociationDialog {
public:
    AssociationDialog(HWND owner, const std::vector<std::wstring>& initiallySelected);
    ~AssociationDialog();

    AssociationDialog(const AssociationDialog&) = delete;
    AssociationDialog& operator=(const AssociationDialog&) = delete;

    // Returns true when the user pressed OK.
    bool showModal();
    std::vector<std::wstring> selectedExtensions() const;

private:
    static constexpr int kFormatCount = 57;
    static constexpr float kWidth = 480.0f;
    static constexpr float kHeight = 544.0f;
    static constexpr int kColumns = 3;
    static constexpr int kRowHeight = 20;
    static constexpr float kGridTop = 86.0f;
    static constexpr float kColX[kColumns] = {24.0f, 174.0f, 324.0f};

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool initSurface();
    void draw();
    void createFormats();
    int hitTest(float x, float y) const;
    void handleClick(float x, float y);
    void setHot(int hot);
    void updateTrackLeave();
    float pxToDip(int px) const { return px / scale_; }

    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    bool accepted_ = false;
    bool surfaceReady_ = false;
    bool trackingLeave_ = false;
    float scale_ = 1.0f;
    float dpi_ = 96.0f;
    int hot_ = -1;
    std::array<bool, kFormatCount> selected_{};

    GraphicsSurface surface_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> titleFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> subtitleFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> itemFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> linkFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> buttonFormat_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> roundStroke_;
};
