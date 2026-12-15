#include "association_dialog.hpp"
#include "about.hpp"
#include "audio_engine.hpp"
#include "formats.hpp"
#include "graphics.hpp"
#include "settings.hpp"
#include "ui_helpers.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using Microsoft::WRL::ComPtr;

#ifndef IDI_APP_ICON
#define IDI_APP_ICON 101
#endif

namespace {

constexpr wchar_t kMainClass[] = L"PlayZeroMainWindow";
constexpr wchar_t kMutexName[] = L"Local\\PlayZero.SingleInstance";
constexpr UINT_PTR kFrameTimer = 1;
constexpr UINT kCopyDataFile = 1;

constexpr int IDM_ALWAYS_ON_TOP = 201;
constexpr int IDM_MAKE_DEFAULT = 202;
constexpr int IDM_FILE_ASSOCIATION = 203;
constexpr int IDM_ABOUT = 204;
constexpr int IDM_TRAY = 205;
constexpr int IDM_FOCUS_ON_LOAD = 206;
constexpr int IDM_SCALE_50 = 210;
constexpr int IDM_SCALE_75 = 211;
constexpr int IDM_SCALE_100 = 212;
constexpr int IDM_SCALE_125 = 213;
constexpr int IDM_SCALE_150 = 214;
constexpr int IDM_SCALE_200 = 215;
constexpr UINT kTrayCallback = WM_APP + 1;

constexpr float kWinW = 519.0f;
constexpr float kWinH = 141.0f;
constexpr float kCompactH = 44.0f;
constexpr float kTitleMaxWidth = 300.0f;
constexpr float kVolumeYTop = 38.0f;
constexpr float kVolumeYBottom = 98.0f;
constexpr float kVolumeHitL = 476.0f;

enum class Hot : int {
    None = 0,
    Close,
    Play,
    Pause,
    Loop,
    Title,
    Seek,
    Volume,
    Count
};

constexpr int kHotCount = static_cast<int>(Hot::Count);

bool inRect(float x, float y, float l, float t, float r, float b) {
    return x >= l && x <= r && y >= t && y <= b;
}

uint64_t steadyMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

double steadySeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::wstring absolutePathIfPossible(const std::wstring& path) {
    if (path.empty()) return path;
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return path;
    std::wstring out(needed, L'\0');
    DWORD got = GetFullPathNameW(path.c_str(), needed, out.data(), nullptr);
    if (got == 0 || got >= needed) return path;
    out.resize(got);
    return out;
}

struct App {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    AudioEngine engine;
    AppSettings settings;
    GraphicsSurface surface;
    TrackSnapshot snap;

    float systemDpi = 96.0f;
    float uiScale = 1.0f;
    float dpi = 96.0f;
    float scale = 1.0f;
    bool surfaceReady = false;
    bool trackingLeave = false;
    Hot hot = Hot::None;
    std::array<float, kHotCount> hover{};
    std::array<float, AudioEngine::kSpectrumBands> spectrumSmooth{};
    std::array<float, AudioEngine::kSpectrumBands> spectrumCurve{};
    float visualVolume = 0.8f;

    double lastFrame = 0.0;
    std::wstring toastText;
    bool toastSuccess = false;
    uint64_t toastUntil = 0;
    uint64_t volumeToastUntil = 0;
    uint64_t seenTrackId = 0;
    uint64_t seenErrorSerial = 0;
    uint64_t noDeviceSince = 0;
    bool noDeviceToastShown = false;
    bool displayFilenameOnly = false;
    bool draggingSeek = false;
    double dragPos = 0.0;
    bool draggingVolume = false;
    bool collapsed = false;
    bool movingWindow = false;
    bool dragPressValid = false;
    RECT moveStartRect{};
    POINT moveStartCursor{};
    bool titleToggledOnDown = false;
    float titleHitRight = 13.0f;
    int wheelVolumeAccum = 0;
    int wheelSeekAccum = 0;
    uint64_t wheelVolumeLast = 0;
    uint64_t wheelSeekLast = 0;

    ComPtr<IDWriteTextFormat> titleFormat;
    ComPtr<IDWriteTextFormat> timeLeftFormat;
    ComPtr<IDWriteTextFormat> timeRightFormat;
    ComPtr<IDWriteTextFormat> pillFormat;
    ComPtr<ID2D1StrokeStyle> roundStroke;
    ComPtr<ID2D1LinearGradientBrush> ribbonFade;

    // ---------- helpers ----------
    void recalcScale() {
        // User-selected UI scale multiplies the monitor DPI. All drawing and
        // hit testing stays in DIPs; only the target DPI and window size change.
        dpi = std::max(48.0f, systemDpi * uiScale);
        scale = dpi / 96.0f;
    }

    bool snapWindowRect(RECT& rc) const {
        const int width = rc.right - rc.left;
        const int height = rc.bottom - rc.top;
        if (width <= 0 || height <= 0) return false;
        HMONITOR monitor = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (!monitor || !GetMonitorInfoW(monitor, &mi)) return false;
        const RECT work = mi.rcWork;
        // 10 physical screen pixels, independent of DPI and UI scale.
        const LONG threshold = std::max<LONG>(1, static_cast<LONG>(std::lround(10.0f / std::max(0.1f, scale))));
        bool changed = false;
        if (std::abs(rc.left - work.left) <= threshold) {
            rc.left = work.left;
            rc.right = work.left + width;
            changed = true;
        } else if (std::abs(rc.right - work.right) <= threshold) {
            rc.right = work.right;
            rc.left = work.right - width;
            changed = true;
        }
        if (std::abs(rc.top - work.top) <= threshold) {
            rc.top = work.top;
            rc.bottom = work.top + height;
            changed = true;
        } else if (std::abs(rc.bottom - work.bottom) <= threshold) {
            rc.bottom = work.bottom;
            rc.top = work.bottom - height;
            changed = true;
        }
        return changed;
    }

    bool tagsAvailable() const { return !snap.artist.empty() || !snap.title.empty(); }

    std::wstring tagsText() const {
        if (!snap.artist.empty() && !snap.title.empty()) return snap.artist + L" - " + snap.title;
        if (!snap.title.empty()) return snap.title;
        if (!snap.artist.empty()) return snap.artist;
        return {};
    }

    float hoverOf(Hot h) const { return hover[static_cast<int>(h)]; }

    void createFormats() {
        IDWriteFactory* dw = surface.dwrite();
        if (!dw) return;
        createTextFormat(dw, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                         DWRITE_PARAGRAPH_ALIGNMENT_NEAR, &titleFormat);
        createTextFormat(dw, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                         DWRITE_PARAGRAPH_ALIGNMENT_CENTER, &timeLeftFormat);
        createTextFormat(dw, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING,
                         DWRITE_PARAGRAPH_ALIGNMENT_CENTER, &timeRightFormat);
        createTextFormat(dw, L"Segoe UI", 10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                         DWRITE_PARAGRAPH_ALIGNMENT_CENTER, &pillFormat);
        if (titleFormat) {
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(titleFormat.Get(), &ellipsis))) {
                DWRITE_TRIMMING trimming{};
                trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
                titleFormat->SetTrimming(&trimming, ellipsis.Get());
            }
        }
        if (surface.factory()) {
            D2D1_GRADIENT_STOP stops[] = {
                {0,rgba(1,1,1,0)}, {.16f,rgba(1,1,1,1)},
                {.84f,rgba(1,1,1,1)}, {1,rgba(1,1,1,0)}
            };
            ComPtr<ID2D1GradientStopCollection> gradient;
            if (SUCCEEDED(surface.rt()->CreateGradientStopCollection(stops,4,&gradient))) {
                surface.rt()->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(39,0),D2D1::Point2F(467,0)),gradient.Get(),&ribbonFade);
            }
            D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            surface.factory()->CreateStrokeStyle(&props, nullptr, 0, &roundStroke);
        }
    }

    // ---------- hit testing ----------
    static bool inHeader(float x, float y) {
        return x >= 0.0f && x < 485.0f && y >= 0.0f && y < 30.0f;
    }

    Hot hitTest(float x, float y) const {
        if (collapsed) {
            if (inRect(x, y, 6.0f, 2.0f, 46.0f, kCompactH - 2.0f)) return Hot::Play;
            if (inRect(x, y, 94.0f, 2.0f, 476.0f, kCompactH - 2.0f)) return Hot::Seek;
            return Hot::None;
        }
        if (inRect(x, y, 485.0f, 0.0f, kWinW, 36.0f)) return Hot::Close;
        if (inRect(x, y, 2.0f, 29.0f, 37.0f, 55.0f)) return Hot::Play;
        if (inRect(x, y, 2.0f, 55.0f, 37.0f, 81.0f)) return Hot::Pause;
        if (inRect(x, y, 2.0f, 81.0f, 37.0f, 107.0f)) return Hot::Loop;
        if (inRect(x, y, 48.0f, 104.0f, 463.0f, 137.0f)) return Hot::Seek;
        if (inRect(x, y, kVolumeHitL, 28.0f, kWinW, 106.0f)) return Hot::Volume;
        if (tagsAvailable() && inRect(x, y, 13.0f, 5.0f, titleHitRight, 29.0f)) return Hot::Title;
        return Hot::None;
    }

    float volumeFromY(float y) const {
        return std::clamp((kVolumeYBottom - y) / (kVolumeYBottom - kVolumeYTop), 0.0f, 1.0f);
    }

    float seekX1() const { return collapsed ? 102.0f : 57.0f; }
    float seekX2() const { return collapsed ? 466.0f : 451.0f; }

    float seekFromX(float x) const {
        float f = std::clamp((x - seekX1()) / (seekX2() - seekX1()), 0.0f, 1.0f);
        return snap.duration > 0.0 ? static_cast<float>(f * snap.duration) : 0.0f;
    }

    void updateHotFromPoint(float x, float y) {
        hot = draggingSeek ? Hot::Seek : (draggingVolume ? Hot::Volume : hitTest(x, y));
        if (!trackingLeave) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            trackingLeave = true;
        }
        SetCursor(LoadCursorW(nullptr, hot != Hot::None ? IDC_HAND : IDC_ARROW));
    }

    // ---------- actions ----------
    void setVolume(float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        settings.volume = v;
        engine.setVolume(v);
        volumeToastUntil = steadyMs() + 1300;
    }

    void setLoop(bool l) {
        settings.loop = l;
        engine.setLoop(l);
        saveSettings(settings);
    }

    void focusPlayer() {
        if (!hwnd) return;
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        else ShowWindow(hwnd, SW_SHOW);
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
    }

    void setCollapsed(bool compact) {
        if (collapsed == compact || !hwnd) return;
        collapsed = compact;
        draggingSeek = false;
        draggingVolume = false;
        titleToggledOnDown = false;
        hot = Hot::None;
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        int width = static_cast<int>(std::lround(kWinW * scale));
        int height = static_cast<int>(std::lround((compact ? kCompactH : kWinH) * scale));
        int x = wr.left;
        int y = wr.top;
        POINT anchor{x, y};
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi)) {
            x = std::clamp<LONG>(x, mi.rcWork.left, std::max(mi.rcWork.left, mi.rcWork.right - width));
            y = std::clamp<LONG>(y, mi.rcWork.top, std::max(mi.rcWork.top, mi.rcWork.bottom - height));
        }
        SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void setScalePercent(int percent) {
        if (settings.scalePercent == percent || !hwnd) return;
        settings.scalePercent = percent;
        uiScale = static_cast<float>(percent) / 100.0f;
        recalcScale();
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        int width = static_cast<int>(std::lround(kWinW * scale));
        int height = static_cast<int>(std::lround((collapsed ? kCompactH : kWinH) * scale));
        int x = wr.left;
        int y = wr.top;
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromRect(&wr, MONITOR_DEFAULTTONEAREST), &mi)) {
            x = std::clamp<LONG>(x, mi.rcWork.left, std::max(mi.rcWork.left, mi.rcWork.right - width));
            y = std::clamp<LONG>(y, mi.rcWork.top, std::max(mi.rcWork.top, mi.rcWork.bottom - height));
        }
        SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        saveSettings(settings);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void openFile(const std::wstring& rawPath) {
        if (rawPath.empty()) return;
        std::wstring path = absolutePathIfPossible(rawPath);
        draggingSeek = false;
        draggingVolume = false;
        displayFilenameOnly = false;
        toastText.clear();
        toastSuccess = false;
        engine.openFile(path, true);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void makeDefaultPlayer() {
        const wchar_t* uri = L"ms-settings:defaultapps?registeredAppUser=PlayZero";
        HINSTANCE r = ShellExecuteW(hwnd, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(r) <= 32) {
            ShellExecuteW(hwnd, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    void openAssociationDialog() {
        AssociationDialog dlg(hwnd, loadSelectedAssociations());
        if (!dlg.showModal()) return;
        std::vector<std::wstring> selected = dlg.selectedExtensions();
        wchar_t exe[MAX_PATH * 4]{};
        DWORD n = GetModuleFileNameW(nullptr, exe, _countof(exe));
        if (n == 0 || n >= _countof(exe)) return;
        applyAssociations(exe, selected);
        toastText = L"File associations updated";
        toastSuccess = true;
        toastUntil = steadyMs() + 2400;
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    bool notifyTray(DWORD action) {
        NOTIFYICONDATAW icon{sizeof(icon)};
        icon.hWnd = hwnd;
        icon.uID = 1;
        icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        icon.uCallbackMessage = kTrayCallback;
        icon.hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
        wcscpy_s(icon.szTip, L"PlayZero");
        return Shell_NotifyIconW(action, &icon) != FALSE;
    }

    void setTrayOnly(bool enabled, bool activate = true) {
        if (enabled && !notifyTray(NIM_ADD)) return;
        if (!enabled) notifyTray(NIM_DELETE);
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        ShowWindow(hwnd, SW_HIDE);
        style &= ~(WS_EX_TOOLWINDOW | WS_EX_APPWINDOW);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | (enabled ? WS_EX_TOOLWINDOW : WS_EX_APPWINDOW));
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
        ShowWindow(hwnd, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
        settings.trayOnly = enabled;
        saveSettings(settings);
    }

    void showContextMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING | (settings.alwaysOnTop ? MF_CHECKED : 0), IDM_ALWAYS_ON_TOP, L"Always on top");
        AppendMenuW(menu, MF_STRING | (settings.trayOnly ? MF_CHECKED : 0), IDM_TRAY, L"Show only in system tray");
        AppendMenuW(menu, MF_STRING | (settings.focusOnLoad ? MF_CHECKED : 0), IDM_FOCUS_ON_LOAD, L"Focus on loading");
        HMENU scaleMenu = CreatePopupMenu();
        if (scaleMenu) {
            struct ScaleItem { int percent; int id; };
            constexpr ScaleItem kScaleItems[] = {
                {50, IDM_SCALE_50}, {75, IDM_SCALE_75}, {100, IDM_SCALE_100},
                {125, IDM_SCALE_125}, {150, IDM_SCALE_150}, {200, IDM_SCALE_200},
            };
            for (const ScaleItem& item : kScaleItems) {
                std::wstring label = std::to_wstring(item.percent) + L"%";
                AppendMenuW(scaleMenu, MF_STRING | (settings.scalePercent == item.percent ? MF_CHECKED : 0),
                            item.id, label.c_str());
            }
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(scaleMenu), L"Scale");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_MAKE_DEFAULT, L"Make default player");
        AppendMenuW(menu, MF_STRING, IDM_FILE_ASSOCIATION, L"File association");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_ABOUT, L"About");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NOANIMATION, pt.x, pt.y, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
        switch (cmd) {
        case IDM_TRAY:
            setTrayOnly(!settings.trayOnly);
            break;
        case IDM_FOCUS_ON_LOAD:
            settings.focusOnLoad = !settings.focusOnLoad;
            saveSettings(settings);
            break;
        case IDM_SCALE_50: setScalePercent(50); break;
        case IDM_SCALE_75: setScalePercent(75); break;
        case IDM_SCALE_100: setScalePercent(100); break;
        case IDM_SCALE_125: setScalePercent(125); break;
        case IDM_SCALE_150: setScalePercent(150); break;
        case IDM_SCALE_200: setScalePercent(200); break;
        case IDM_ALWAYS_ON_TOP:
            settings.alwaysOnTop = !settings.alwaysOnTop;
            SetWindowPos(hwnd, settings.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            saveSettings(settings);
            break;
        case IDM_MAKE_DEFAULT:
            makeDefaultPlayer();
            break;
        case IDM_FILE_ASSOCIATION:
            openAssociationDialog();
            break;
        case IDM_ABOUT:
            AboutPopup{}.show(hwnd, dpi);
            break;
        default:
            break;
        }
    }

    // ---------- rendering ----------
    void drawRibbons(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        ID2D1Factory1* factory = surface.factory();
        if (!factory || !roundStroke) return;

        constexpr int N = 96;
        constexpr int kBands = AudioEngine::kSpectrumBands;
        struct RibbonDef {
            float anchor;      // resting offset from the center line
            float direction;   // -1 = rises, +1 = dips with spectral energy
            float amount;      // maximum excursion in DIP
            float specShift;   // slight horizontal frequency offset per ribbon
            float thick;
            float r, g, b;
            float fillAlpha, edgeAlpha;
        };
        const RibbonDef defs[] = {
            {-2.4f, -1.0f, 21.0f,  0.000f, 1.30f, 0.26f, 0.76f, 0.96f, 0.170f, 0.85f},
            { 2.4f,  1.0f, 21.0f,  0.012f, 1.15f, 0.45f, 0.57f, 1.00f, 0.160f, 0.74f},
            {-0.9f, -1.0f, 13.0f,  0.035f, 0.95f, 0.65f, 0.47f, 1.00f, 0.130f, 0.62f},
            { 0.9f,  1.0f, 13.0f, -0.020f, 1.45f, 0.18f, 0.64f, 0.88f, 0.100f, 0.48f},
        };

        // The ribbons are driven by the live FFT bands (bass at the left,
        // treble at the right) and scale with the player's volume.
        float peak = 0.0f;
        float sumSq = 0.0f;
        for (float v : spectrumSmooth) {
            float c = std::clamp(v, 0.0f, 1.0f);
            peak = std::max(peak, c);
            sumSq += c * c;
        }
        const float rms = std::sqrt(sumSq / static_cast<float>(kBands));
        const float vol = std::pow(std::clamp(visualVolume, 0.0f, 1.0f), 1.15f);
        const float activity = std::clamp(peak * 0.65f + rms * 1.5f, 0.0f, 1.0f) * vol;
        const float alphaScale = 0.16f + 0.84f * activity;

        auto sampleBand = [&](float pos) {
            pos = std::clamp(pos, 0.0f, 1.0f);
            float fi = pos * static_cast<float>(kBands - 1);
            int i0 = static_cast<int>(fi);
            float t = fi - static_cast<float>(i0);
            auto at = [&](int idx) {
                idx = std::clamp(idx, 0, kBands - 1);
                return std::max(0.0f, spectrumCurve[static_cast<size_t>(idx)]);
            };
            // Catmull-Rom interpolation across the blurred bands keeps the
            // ribbon contours rounded rather than angular at narrow peaks.
            const float p0 = at(i0 - 1), p1 = at(i0), p2 = at(i0 + 1), p3 = at(i0 + 2);
            float v = 0.5f * ((2.0f * p1) + (-p0 + p2) * t
                              + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t
                              + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t * t * t);
            return std::max(0.0f, v);
        };

        const float x0 = 39.0f, x1 = 467.0f;
        const float centerY = 67.0f;

        struct Curve {
            D2D1_POINT_2F top[N];
            D2D1_POINT_2F bottom[N];
        };
        std::array<Curve, _countof(defs)> curves{};

        for (size_t k = 0; k < _countof(defs); ++k) {
            const RibbonDef& d = defs[k];
            Curve& c = curves[k];
            for (int i = 0; i < N; ++i) {
                const float s = static_cast<float>(i) / static_cast<float>(N - 1);
                const float taper = std::sin(3.14159265f * s);
                const float level = sampleBand(s + d.specShift);
                const float local = std::clamp(level * vol, 0.0f, 1.0f);
                const float offset = d.anchor + d.direction * (1.0f + d.amount * local);
                const float cy = centerY + taper * offset;
                const float thickness = taper * (0.30f + (0.45f + 5.2f * local) * d.thick);
                const float x = x0 + (x1 - x0) * s;
                c.top[i] = D2D1::Point2F(x, cy - thickness);
                c.bottom[i] = D2D1::Point2F(x, cy + thickness);
            }
        }

        // Catmull-Rom control points converted to cubic Beziers. Sampling the
        // ribbons as smooth curves avoids any polygonal corners along x.
        auto bezierControls = [&](const D2D1_POINT_2F* pts, int i,
                                  D2D1_POINT_2F& c1, D2D1_POINT_2F& c2) {
            const D2D1_POINT_2F& a = pts[i];
            const D2D1_POINT_2F& b = pts[i + 1];
            const D2D1_POINT_2F& prev = pts[std::max(i - 1, 0)];
            const D2D1_POINT_2F& next = pts[std::min(i + 2, N - 1)];
            c1 = D2D1::Point2F(a.x + (b.x - prev.x) / 6.0f, a.y + (b.y - prev.y) / 6.0f);
            c2 = D2D1::Point2F(b.x - (next.x - a.x) / 6.0f, b.y - (next.y - a.y) / 6.0f);
        };
        auto addForward = [&](ID2D1GeometrySink* sink, const D2D1_POINT_2F* pts) {
            for (int i = 0; i < N - 1; ++i) {
                D2D1_POINT_2F c1{}, c2{};
                bezierControls(pts, i, c1, c2);
                D2D1_BEZIER_SEGMENT seg{};
                seg.point1 = c1;
                seg.point2 = c2;
                seg.point3 = pts[i + 1];
                sink->AddBezier(seg);
            }
        };
        auto addReverse = [&](ID2D1GeometrySink* sink, const D2D1_POINT_2F* pts) {
            for (int i = N - 2; i >= 0; --i) {
                D2D1_POINT_2F c1{}, c2{};
                bezierControls(pts, i, c1, c2);
                D2D1_BEZIER_SEGMENT seg{};
                seg.point1 = c2;
                seg.point2 = c1;
                seg.point3 = pts[i];
                sink->AddBezier(seg);
            }
        };
        auto makeBand = [&](const Curve& c) -> ComPtr<ID2D1PathGeometry> {
            ComPtr<ID2D1PathGeometry> geom;
            if (FAILED(factory->CreatePathGeometry(&geom))) return geom;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(geom->Open(&sink))) return {};
            sink->BeginFigure(c.top[0], D2D1_FIGURE_BEGIN_FILLED);
            addForward(sink.Get(), c.top);
            sink->AddLine(c.bottom[N - 1]);
            addReverse(sink.Get(), c.bottom);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            return geom;
        };
        auto makeCurve = [&](const D2D1_POINT_2F* pts) -> ComPtr<ID2D1PathGeometry> {
            ComPtr<ID2D1PathGeometry> geom;
            if (FAILED(factory->CreatePathGeometry(&geom))) return geom;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(geom->Open(&sink))) return {};
            sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
            addForward(sink.Get(), pts);
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            return geom;
        };

        // Translucent glass ribbons.
        for (size_t k = 0; k < _countof(defs); ++k) {
            const RibbonDef& d = defs[k];
            ComPtr<ID2D1PathGeometry> band = makeBand(curves[k]);
            if (!band) continue;
            float alpha = d.fillAlpha * alphaScale;
            br->SetColor(rgba(d.r, d.g, d.b, alpha));
            rt->FillGeometry(band.Get(), br);
        }
        // Soft edge glows and crisp edges.
        for (size_t k = 0; k < _countof(defs); ++k) {
            const RibbonDef& d = defs[k];
            ComPtr<ID2D1PathGeometry> edgeTop = makeCurve(curves[k].top);
            ComPtr<ID2D1PathGeometry> edgeBottom = makeCurve(curves[k].bottom);
            float alpha = d.edgeAlpha * alphaScale;
            if (edgeTop) {
                br->SetColor(rgba(d.r, d.g, d.b, alpha * 0.20f));
                rt->DrawGeometry(edgeTop.Get(), br, 4.6f, roundStroke.Get());
                br->SetColor(rgba(std::min(1.0f, d.r + 0.10f), std::min(1.0f, d.g + 0.10f), std::min(1.0f, d.b + 0.05f), alpha));
                rt->DrawGeometry(edgeTop.Get(), br, 1.25f, roundStroke.Get());
            }
            if (edgeBottom) {
                br->SetColor(rgba(d.r, d.g, d.b, alpha * 0.16f));
                rt->DrawGeometry(edgeBottom.Get(), br, 3.6f, roundStroke.Get());
                br->SetColor(rgba(d.r, d.g, d.b, alpha * 0.62f));
                rt->DrawGeometry(edgeBottom.Get(), br, 1.0f, roundStroke.Get());
            }
        }
    }

    void drawVolume(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        float hv = hoverOf(Hot::Volume);
        if (hv > 0.01f) {
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.055f * hv));
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(482.0f, 28.0f, 516.0f, 104.0f), 8.0f, 8.0f), br);
        }
        const float volume = std::clamp(settings.volume, 0.0f, 1.0f);
        int lit = volume <= 0.0001f ? 0 : static_cast<int>(std::ceil(volume * 8.0f - 0.01f));
        lit = std::clamp(lit, 0, 8);
        for (int j = 0; j < 8; ++j) {
            int bottomIndex = 7 - j; // j = 0 is the top bar
            bool on = bottomIndex < lit;
            float y = 40.4f + static_cast<float>(j) * 7.5f;
            D2D1_RECT_F r = D2D1::RectF(496.0f, y, 504.0f, y + 1.2f);
            if (on) {
                float rr = 0.90f + (0.56f - 0.90f) * hv;
                float gg = 0.95f + (0.82f - 0.95f) * hv;
                float bb = 1.00f;
                br->SetColor(rgba(rr, gg, bb, 0.90f + 0.08f * hv));
            } else {
                br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.21f + 0.13f * hv));
            }
            rt->FillRoundedRectangle(D2D1::RoundedRect(r, 0.6f, 0.6f), br);
        }
        // Small percentage bubble while the volume is being changed.
        if (steadyMs() < volumeToastUntil && pillFormat) {
            D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(D2D1::RectF(434.0f, 43.0f, 476.0f, 64.0f), 10.5f, 10.5f);
            br->SetColor(rgba(0.02f, 0.035f, 0.07f, 0.62f));
            rt->FillRoundedRectangle(pill, br);
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.14f));
            rt->DrawRoundedRectangle(pill, br, 1.0f);
            int pct = static_cast<int>(std::lround(volume * 100.0f));
            std::wstring txt = std::to_wstring(pct) + L"%";
            br->SetColor(rgba(0.96f, 0.98f, 1.0f, 0.95f));
            D2D1_RECT_F tr = D2D1::RectF(434.0f, 43.0f, 476.0f, 64.0f);
            rt->DrawTextW(txt.c_str(), static_cast<UINT32>(txt.size()), pillFormat.Get(), tr, br);
        }
    }

    void drawSeek(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        const float x1 = 57.0f, x2 = 451.0f, y = 120.0f;
        float hv = std::max(hoverOf(Hot::Seek), draggingSeek ? 1.0f : 0.0f);
        bool hasFile = snap.hasFile;
        double dur = snap.duration;
        double pos = draggingSeek ? dragPos : snap.position;
        double frac = (dur > 0.0) ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
        float tx = x1 + static_cast<float>(frac) * (x2 - x1);

        br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.22f + 0.16f * hv));
        rt->DrawLine(D2D1::Point2F(x1, y), D2D1::Point2F(x2, y), br, 1.4f, roundStroke.Get());

        if (hasFile && dur > 0.0) {
            br->SetColor(rgba(0.50f, 0.79f, 1.0f, 0.95f));
            rt->DrawLine(D2D1::Point2F(x1, y), D2D1::Point2F(tx, y), br, 1.9f, roundStroke.Get());
        }

        float radius = 5.8f + 0.6f * hv;
        if (hv > 0.01f) {
            br->SetColor(rgba(0.50f, 0.79f, 1.0f, 0.22f * hv));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, y), radius + 5.0f, radius + 5.0f), br);
        }
        br->SetColor(rgba(0.96f, 0.98f, 1.0f, hasFile ? 1.0f : 0.48f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, y), radius, radius), br);
        br->SetColor(rgba(0.50f, 0.79f, 1.0f, hasFile ? 0.92f : 0.35f));
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(tx, y), radius, radius), br, 1.0f);
    }

    void drawLoopGeometry(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float cx, float cy) {
        ID2D1Factory1* factory = surface.factory();
        if (!factory) return;
        const float sc = 0.59f;
        auto P = [&](float x, float y) {
            return D2D1::Point2F(cx + (x - 12.0f) * sc, cy + (y - 12.0f) * sc);
        };
        const float rad = 4.0f * sc;
        ComPtr<ID2D1PathGeometry> geom;
        if (FAILED(factory->CreatePathGeometry(&geom))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geom->Open(&sink))) return;

        // Lucide-style "repeat" glyph: two arrows chasing around a rounded loop.
        sink->BeginFigure(P(17.0f, 2.0f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLine(P(21.0f, 6.0f));
        sink->AddLine(P(17.0f, 10.0f));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);

        sink->BeginFigure(P(3.0f, 11.0f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLine(P(3.0f, 10.0f));
        D2D1_ARC_SEGMENT arc1{};
        arc1.point = P(7.0f, 6.0f);
        arc1.size = D2D1::SizeF(rad, rad);
        arc1.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
        arc1.arcSize = D2D1_ARC_SIZE_SMALL;
        sink->AddArc(arc1);
        sink->AddLine(P(21.0f, 6.0f));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);

        sink->BeginFigure(P(7.0f, 22.0f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLine(P(3.0f, 18.0f));
        sink->AddLine(P(7.0f, 14.0f));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);

        sink->BeginFigure(P(21.0f, 13.0f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLine(P(21.0f, 14.0f));
        D2D1_ARC_SEGMENT arc2{};
        arc2.point = P(17.0f, 18.0f);
        arc2.size = D2D1::SizeF(rad, rad);
        arc2.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
        arc2.arcSize = D2D1_ARC_SIZE_SMALL;
        sink->AddArc(arc2);
        sink->AddLine(P(3.0f, 18.0f));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);

        sink->Close();
        rt->DrawGeometry(geom.Get(), br, 1.42f, roundStroke.Get());
    }

    void drawIcons(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        const float cx = 19.0f;
        const float accentR = 0.54f, accentG = 0.81f, accentB = 1.0f;
        const bool hasFile = snap.hasFile;
        const bool playing = snap.playing;
        const bool playActive = hasFile && (playing || snap.ended);
        const bool pauseActive = hasFile && !playing && !snap.ended;
        const bool loopActive = snap.loop;

        auto buttonBackground = [&](Hot h, float cy) {
            float lv = hoverOf(h);
            if (lv > 0.01f) {
                br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.085f * lv));
                rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(4.0f, cy - 12.0f, 34.0f, cy + 12.0f), 6.0f, 6.0f), br);
            }
        };
        auto iconColor = [&](Hot h, bool active, bool enabled) {
            float lv = hoverOf(h);
            float base = enabled ? (active ? 0.92f : 0.64f) : 0.28f;
            float a = base + (1.0f - base) * lv * 0.85f;
            if (active) return rgba(accentR, accentG, accentB, a);
            return rgba(0.95f, 0.97f, 1.0f, a);
        };

        // Play
        {
            const float cy = 42.0f;
            buttonBackground(Hot::Play, cy);
            br->SetColor(iconColor(Hot::Play, playActive, hasFile));
            D2D1_POINT_2F a = D2D1::Point2F(cx - 4.0f, cy - 5.4f);
            D2D1_POINT_2F b = D2D1::Point2F(cx + 5.3f, cy);
            D2D1_POINT_2F c = D2D1::Point2F(cx - 4.0f, cy + 5.4f);
            rt->DrawLine(a, b, br, 1.55f, roundStroke.Get());
            rt->DrawLine(b, c, br, 1.55f, roundStroke.Get());
            rt->DrawLine(c, a, br, 1.55f, roundStroke.Get());
        }
        // Pause
        {
            const float cy = 68.0f;
            buttonBackground(Hot::Pause, cy);
            br->SetColor(iconColor(Hot::Pause, pauseActive, hasFile));
            rt->DrawLine(D2D1::Point2F(cx - 3.3f, cy - 5.2f), D2D1::Point2F(cx - 3.3f, cy + 5.2f), br, 2.15f, roundStroke.Get());
            rt->DrawLine(D2D1::Point2F(cx + 3.3f, cy - 5.2f), D2D1::Point2F(cx + 3.3f, cy + 5.2f), br, 2.15f, roundStroke.Get());
        }
        // Loop
        {
            const float cy = 93.0f;
            buttonBackground(Hot::Loop, cy);
            br->SetColor(iconColor(Hot::Loop, loopActive, true));
            drawLoopGeometry(rt, br, cx, cy);
        }
    }

    void drawClose(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        float lv = hoverOf(Hot::Close);
        if (lv > 0.01f) {
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.10f * lv));
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(488.0f, 3.0f, 519.0f, 31.0f), 7.0f, 7.0f), br);
        }
        br->SetColor(rgba(0.96f, 0.97f, 1.0f, 0.60f + 0.40f * lv));
        rt->DrawLine(D2D1::Point2F(498.8f, 12.8f), D2D1::Point2F(507.2f, 21.2f), br, 1.5f, roundStroke.Get());
        rt->DrawLine(D2D1::Point2F(507.2f, 12.8f), D2D1::Point2F(498.8f, 21.2f), br, 1.5f, roundStroke.Get());
    }

    void drawTexts(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        if (titleFormat) {
            std::wstring text;
            D2D1_COLOR_F color = rgba(0.96f, 0.97f, 1.0f, 0.92f);
            uint64_t now = steadyMs();
            bool toastActive = !toastText.empty() && now < toastUntil;
            if (toastActive) {
                text = toastText;
                color = toastSuccess ? rgba(0.70f, 0.90f, 1.0f, 0.98f) : rgba(1.0f, 0.80f, 0.78f, 0.96f);
            } else if (snap.filename.empty()) {
                text = L"PlayZero  \u00B7  Drop an audio file to play";
                color = rgba(0.86f, 0.90f, 0.98f, 0.55f);
            } else if (!displayFilenameOnly && tagsAvailable()) {
                text = tagsText();
                float lv = hoverOf(Hot::Title);
                color = rgba(0.96f, 0.97f, 1.0f, 0.90f + 0.10f * lv);
            } else {
                text = snap.filename;
                float lv = tagsAvailable() ? hoverOf(Hot::Title) : 0.0f;
                float alpha = snap.hasFile ? (0.88f + 0.12f * lv) : 0.62f;
                color = rgba(0.96f, 0.97f, 1.0f, alpha);
            }
            br->SetColor(color);
            bool clickable = !toastActive && !snap.filename.empty() && tagsAvailable();
            titleHitRight = 13.0f;
            ComPtr<IDWriteTextLayout> layout;
            if (surface.dwrite() && SUCCEEDED(surface.dwrite()->CreateTextLayout(
                    text.c_str(), static_cast<UINT32>(text.size()), titleFormat.Get(),
                    kTitleMaxWidth, 22.0f, &layout))) {
                DWRITE_TEXT_METRICS metrics{};
                layout->GetMetrics(&metrics);
                titleHitRight = clickable
                    ? std::clamp(14.0f + metrics.widthIncludingTrailingWhitespace + 6.0f, 24.0f, 14.0f + kTitleMaxWidth + 6.0f)
                    : 13.0f;
                rt->DrawTextLayout(D2D1::Point2F(14.0f, 8.0f), layout.Get(), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }

        std::wstring current = formatTime(draggingSeek ? dragPos : snap.position);
        std::wstring total;
        if (snap.hasFile && snap.duration > 0.0) total = formatTime(snap.duration);
        else if (snap.filename.empty()) total = L"0:00";
        else total = L"--:--";

        if (timeLeftFormat) {
            br->SetColor(rgba(0.92f, 0.95f, 1.0f, 0.82f));
            D2D1_RECT_F r = D2D1::RectF(15.0f, 103.2f, 52.0f, 135.2f);
            rt->DrawTextW(current.c_str(), static_cast<UINT32>(current.size()), timeLeftFormat.Get(), r, br);
        }
        if (timeRightFormat) {
            br->SetColor(rgba(0.92f, 0.95f, 1.0f, 0.72f));
            D2D1_RECT_F r = D2D1::RectF(438.0f, 103.2f, 499.0f, 135.2f);
            rt->DrawTextW(total.c_str(), static_cast<UINT32>(total.size()), timeRightFormat.Get(), r, br);
        }
    }

    void drawCompact(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
        const float cx = 26.0f, cy = 22.0f;
        const float accentR = 0.54f, accentG = 0.81f, accentB = 1.0f;
        const bool hasFile = snap.hasFile;
        const bool playing = hasFile && snap.playing;
        const float lv = hoverOf(Hot::Play);

        // Single play / pause toggle.
        if (lv > 0.01f) {
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.085f * lv));
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(8.0f, 6.0f, 44.0f, 38.0f), 8.0f, 8.0f), br);
        }
        if (playing) {
            float a = 0.92f + 0.08f * lv;
            br->SetColor(rgba(accentR, accentG, accentB, a));
            rt->DrawLine(D2D1::Point2F(cx - 3.4f, cy - 5.2f), D2D1::Point2F(cx - 3.4f, cy + 5.2f), br, 2.15f, roundStroke.Get());
            rt->DrawLine(D2D1::Point2F(cx + 3.4f, cy - 5.2f), D2D1::Point2F(cx + 3.4f, cy + 5.2f), br, 2.15f, roundStroke.Get());
        } else {
            float base = hasFile ? 0.82f : 0.28f;
            float a = base + (1.0f - base) * lv * 0.85f;
            br->SetColor(rgba(0.95f, 0.97f, 1.0f, a));
            D2D1_POINT_2F a0 = D2D1::Point2F(cx - 4.0f, cy - 5.4f);
            D2D1_POINT_2F b0 = D2D1::Point2F(cx + 5.3f, cy);
            D2D1_POINT_2F c0 = D2D1::Point2F(cx - 4.0f, cy + 5.4f);
            rt->DrawLine(a0, b0, br, 1.65f, roundStroke.Get());
            rt->DrawLine(b0, c0, br, 1.65f, roundStroke.Get());
            rt->DrawLine(c0, a0, br, 1.65f, roundStroke.Get());
        }

        const std::wstring current = formatTime(draggingSeek ? dragPos : snap.position);
        std::wstring total;
        if (snap.hasFile && snap.duration > 0.0) total = formatTime(snap.duration);
        else if (snap.filename.empty()) total = L"0:00";
        else total = L"--:--";
        if (timeLeftFormat) {
            br->SetColor(rgba(0.92f, 0.95f, 1.0f, 0.84f));
            D2D1_RECT_F r = D2D1::RectF(50.0f, 5.2f, 94.0f, 37.2f);
            rt->DrawTextW(current.c_str(), static_cast<UINT32>(current.size()), timeLeftFormat.Get(), r, br);
        }
        if (timeRightFormat) {
            br->SetColor(rgba(0.92f, 0.95f, 1.0f, 0.72f));
            D2D1_RECT_F r = D2D1::RectF(474.0f, 5.2f, 510.0f, 37.2f);
            rt->DrawTextW(total.c_str(), static_cast<UINT32>(total.size()), timeRightFormat.Get(), r, br);
        }

        const float x1 = seekX1(), x2 = seekX2(), y = cy;
        const float hv = std::max(hoverOf(Hot::Seek), draggingSeek ? 1.0f : 0.0f);
        const double dur = snap.duration;
        const double pos = draggingSeek ? dragPos : snap.position;
        const double frac = dur > 0.0 ? std::clamp(pos / dur, 0.0, 1.0) : 0.0;
        const float tx = x1 + static_cast<float>(frac) * (x2 - x1);
        br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.22f + 0.16f * hv));
        rt->DrawLine(D2D1::Point2F(x1, y), D2D1::Point2F(x2, y), br, 1.6f, roundStroke.Get());
        if (hasFile && dur > 0.0) {
            br->SetColor(rgba(0.50f, 0.79f, 1.0f, 0.95f));
            rt->DrawLine(D2D1::Point2F(x1, y), D2D1::Point2F(tx, y), br, 2.0f, roundStroke.Get());
        }
        const float radius = 4.9f + 0.5f * hv;
        if (hv > 0.01f) {
            br->SetColor(rgba(0.50f, 0.79f, 1.0f, 0.22f * hv));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, y), radius + 4.5f, radius + 4.5f), br);
        }
        br->SetColor(rgba(0.96f, 0.98f, 1.0f, hasFile ? 1.0f : 0.48f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, y), radius, radius), br);
        br->SetColor(rgba(0.50f, 0.79f, 1.0f, hasFile ? 0.92f : 0.35f));
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(tx, y), radius, radius), br, 1.0f);
    }

    void draw() {
        if (!surfaceReady) return;
        ID2D1RenderTarget* rt = surface.rt();
        ID2D1SolidColorBrush* br = surface.brush();
        if (!rt || !br) return;
        if (!surface.beginDraw()) return;

        const float winH = collapsed ? kCompactH : kWinH;
        const float radius = collapsed ? 10.5f : 8.5f;
        // Dark frosted-glass tint over the desktop blur backdrop.
        br->SetColor(rgba(0.042f, 0.060f, 0.105f, 0.32f));
        D2D1_ROUNDED_RECT panel = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, kWinW - 0.5f, winH - 0.5f), radius, radius);
        rt->FillRoundedRectangle(panel, br);

        // A very soft top-edge sheen.
        br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.045f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(1.0f, 1.0f, kWinW - 1.0f, 2.2f), 0.6f, 0.6f), br);

        if (collapsed) {
            drawCompact(rt, br);
            br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.14f));
            rt->DrawRoundedRectangle(panel, br, 1.0f);
            surface.endDraw();
            return;
        }

        if (ribbonFade) {
            auto layer = D2D1::LayerParameters();
            layer.contentBounds = D2D1::RectF(36,24,470,110);
            layer.opacityBrush = ribbonFade.Get();
            rt->PushLayer(layer,nullptr);
        }
        drawRibbons(rt, br);
        if (ribbonFade) rt->PopLayer();

        // Hairline border.
        br->SetColor(rgba(1.0f, 1.0f, 1.0f, 0.14f));
        rt->DrawRoundedRectangle(panel, br, 1.0f);

        drawVolume(rt, br);
        drawSeek(rt, br);
        drawIcons(rt, br);
        drawTexts(rt, br);
        drawClose(rt, br);

        surface.endDraw();
    }

    // ---------- frame tick ----------
    void tick() {
        TrackSnapshot s = engine.snapshot();
        double now = steadySeconds();
        double dt = lastFrame > 0.0 ? std::clamp(now - lastFrame, 0.0, 0.1) : 0.016;
        lastFrame = now;

        if (s.trackId != seenTrackId) {
            seenTrackId = s.trackId;
            displayFilenameOnly = false;
            draggingSeek = false;
        }
        if (s.errorSerial != seenErrorSerial) {
            seenErrorSerial = s.errorSerial;
            if (!s.error.empty()) {
                toastText = s.error;
                toastSuccess = false;
                toastUntil = steadyMs() + 5200;
            }
        }
        if (s.error.empty() && settings.loop != s.loop) {
            settings.loop = s.loop;
        }
        snap = s;

        // Recompute hover from the real cursor position; this also clears the
        // highlight when the pointer moves onto the draggable caption area.
        if (!draggingSeek && !draggingVolume) {
            POINT cp{};
            if (GetForegroundWindow() == hwnd && GetCursorPos(&cp)) {
                POINT clientPt = cp;
                ScreenToClient(hwnd, &clientPt);
                float x = static_cast<float>(clientPt.x) / scale;
                float y = static_cast<float>(clientPt.y) / scale;
                bool inside = inRect(x, y, 0.0f, 0.0f, kWinW, collapsed ? kCompactH : kWinH);
                hot = inside ? hitTest(x, y) : Hot::None;
            } else {
                hot = Hot::None;
            }
        }

        std::array<float, AudioEngine::kSpectrumBands> raw{};
        engine.getSpectrum(raw);
        const float kAttack = 1.0f - std::exp(-static_cast<float>(dt) / 0.045f);
        const float kRelease = 1.0f - std::exp(-static_cast<float>(dt) / 0.22f);
        for (int i = 0; i < AudioEngine::kSpectrumBands; ++i) {
            const size_t idx = static_cast<size_t>(i);
            const float target = std::clamp(raw[idx], 0.0f, 1.0f);
            const float k = target > spectrumSmooth[idx] ? kAttack : kRelease;
            spectrumSmooth[idx] += (target - spectrumSmooth[idx]) * k;
        }
        // Spread each band slightly so narrow frequency peaks draw as soft
        // hills instead of single-point spikes.
        std::array<float, AudioEngine::kSpectrumBands> curve = spectrumSmooth;
        std::array<float, AudioEngine::kSpectrumBands> temp{};
        for (int pass = 0; pass < 9; ++pass) {
            for (int i = 0; i < AudioEngine::kSpectrumBands; ++i) {
                const int a = std::max(0, i - 1);
                const int b = std::min(AudioEngine::kSpectrumBands - 1, i + 1);
                temp[static_cast<size_t>(i)] = 0.25f * curve[static_cast<size_t>(a)]
                    + 0.50f * curve[static_cast<size_t>(i)]
                    + 0.25f * curve[static_cast<size_t>(b)];
            }
            curve = temp;
        }
        for (int i = 0; i < AudioEngine::kSpectrumBands; ++i) {
            const size_t idx = static_cast<size_t>(i);
            // Soft saturation keeps lively peaks without creating a flat
            // clipped plateau with hard corners on loud material.
            spectrumCurve[idx] = 0.95f * (1.0f - std::exp(-curve[idx] * 3.30f));
        }
        const float kv = 1.0f - std::exp(-static_cast<float>(dt) / 0.10f);
        visualVolume += (std::clamp(settings.volume, 0.0f, 1.0f) - visualVolume) * kv;

        float kh = 1.0f - std::exp(-static_cast<float>(dt) / 0.045f);
        for (int i = 0; i < kHotCount; ++i) {
            float target = (static_cast<int>(hot) == i) ? 1.0f : 0.0f;
            hover[static_cast<size_t>(i)] += (target - hover[static_cast<size_t>(i)]) * kh;
        }
        // If WASAPI has no default output endpoint, explain why nothing advances.
        uint64_t nowMs = steadyMs();
        if (snap.playing && snap.hasFile && !snap.deviceOk) {
            if (noDeviceSince == 0) noDeviceSince = nowMs;
            if (nowMs - noDeviceSince > 1200 && !noDeviceToastShown) {
                noDeviceToastShown = true;
                toastText = L"No audio output device";
                toastSuccess = false;
                toastUntil = nowMs + 4200;
            }
        } else {
            noDeviceSince = 0;
            if (snap.deviceOk) noDeviceToastShown = false;
        }
        if (!toastText.empty() && nowMs >= toastUntil) toastText.clear();

        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // ---------- window procedures ----------
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        App* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<App*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self) self->hwnd = hwnd;
        } else {
            self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) return self->WndProc(hwnd, msg, wParam, lParam);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void onWheel(WPARAM wParam) {
        POINT pt{};
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        float x = static_cast<float>(pt.x) / scale;
        float y = static_cast<float>(pt.y) / scale;
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        if (delta == 0) return;
        uint64_t now = steadyMs();

        const bool overSeek = collapsed
            ? inRect(x, y, 94.0f, 0.0f, 476.0f, kCompactH)
            : inRect(x, y, 48.0f, 104.0f, 463.0f, 137.0f);
        if (!collapsed && inRect(x, y, kVolumeHitL, 28.0f, kWinW, 106.0f)) {
            if (now - wheelVolumeLast > 600) wheelVolumeAccum = 0;
            wheelVolumeLast = now;
            wheelVolumeAccum += delta;
            int steps = wheelVolumeAccum / WHEEL_DELTA;
            wheelVolumeAccum -= steps * WHEEL_DELTA;
            if (steps != 0) setVolume(settings.volume + 0.05f * static_cast<float>(steps));
        } else if (overSeek) {
            if (now - wheelSeekLast > 600) wheelSeekAccum = 0;
            wheelSeekLast = now;
            wheelSeekAccum += delta;
            int steps = wheelSeekAccum / WHEEL_DELTA;
            wheelSeekAccum -= steps * WHEEL_DELTA;
            if (steps != 0 && snap.hasFile && snap.duration > 0.0) {
                engine.seekRelative(5.0 * static_cast<double>(steps));
            }
        }
    }

    void onKeyDown(WPARAM vk) {
        switch (vk) {
        case VK_ESCAPE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        case VK_LEFT:
            if (snap.hasFile && snap.duration > 0.0) engine.seekRelative(-5.0);
            break;
        case VK_RIGHT:
            if (snap.hasFile && snap.duration > 0.0) engine.seekRelative(5.0);
            break;
        case VK_UP:
            setVolume(settings.volume + 0.05f);
            break;
        case VK_DOWN:
            setVolume(settings.volume - 0.05f);
            break;
        case VK_SPACE:
            if (!snap.filename.empty() && snap.hasFile) engine.togglePlay();
            break;
        default:
            break;
        }
    }

    LRESULT WndProc(HWND w, UINT msg, WPARAM wParam, LPARAM lParam) {
        static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        if (msg == taskbarCreated && settings.trayOnly) notifyTray(NIM_ADD);
        switch (msg) {
        case kTrayCallback:
            if (lParam == WM_LBUTTONUP) {
                ShowWindow(w, SW_RESTORE);
                SetForegroundWindow(w);
            } else if (lParam == WM_RBUTTONUP) showContextMenu();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(w, &ps);
            draw();
            EndPaint(w, &ps);
            return 0;
        }
        case WM_SIZE:
            if (surfaceReady && wParam != SIZE_MINIMIZED) {
                RECT rc{};
                GetClientRect(w, &rc);
                surface.resize(static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                               static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)),
                               dpi);
            }
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_DPICHANGED: {
            systemDpi = static_cast<float>(HIWORD(wParam));
            recalcScale();
            int width = static_cast<int>(std::lround(kWinW * scale));
            int height = static_cast<int>(std::lround((collapsed ? kCompactH : kWinH) * scale));
            auto* suggested = reinterpret_cast<RECT*>(lParam);
            if (suggested) {
                int x = suggested->left;
                int y = suggested->top;
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST), &mi)) {
                    x = std::clamp<LONG>(x, mi.rcWork.left, std::max(mi.rcWork.left, mi.rcWork.right - width));
                    y = std::clamp<LONG>(y, mi.rcWork.top, std::max(mi.rcWork.top, mi.rcWork.bottom - height));
                }
                SetWindowPos(w, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }
        case WM_NCLBUTTONDOWN:
            if (wParam == HTCAPTION) {
                // Anchor the drag at the actual press position, before the
                // move loop consumes the first few pixels of cursor motion.
                GetWindowRect(w, &moveStartRect);
                GetCursorPos(&moveStartCursor);
                dragPressValid = true;
            }
            break;
        case WM_ENTERSIZEMOVE:
            if (!dragPressValid) {
                GetWindowRect(w, &moveStartRect);
                GetCursorPos(&moveStartCursor);
            }
            dragPressValid = false;
            movingWindow = true;
            return 0;
        case WM_MOVING:
            if (lParam) {
                RECT* moving = reinterpret_cast<RECT*>(lParam);
                if (movingWindow) {
                    // Derive the raw drag position from the cursor movement
                    // since the drag started. Using the already snapped window
                    // rect as the origin would make the magnet stick when the
                    // cursor moves away in small steps.
                    POINT cur{};
                    GetCursorPos(&cur);
                    RECT candidate = moveStartRect;
                    OffsetRect(&candidate, cur.x - moveStartCursor.x, cur.y - moveStartCursor.y);
                    snapWindowRect(candidate);
                    *moving = candidate;
                    return TRUE;
                }
                if (snapWindowRect(*moving)) return TRUE;
            }
            break;
        case WM_EXITSIZEMOVE:
            movingWindow = false;
            dragPressValid = false;
            return 0;
        case WM_TIMER:
            if (wParam == kFrameTimer) {
                tick();
                return 0;
            }
            break;
        case WM_MOUSEMOVE: {
            float x = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            float y = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            if (draggingSeek) {
                dragPos = seekFromX(x);
                hot = Hot::Seek;
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
            } else if (draggingVolume && !collapsed) {
                setVolume(volumeFromY(y));
                hot = Hot::Volume;
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
            } else {
                updateHotFromPoint(x, y);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingLeave = false;
            if (!draggingSeek && !draggingVolume) hot = Hot::None;
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, hot != Hot::None ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            SetFocus(w);
            titleToggledOnDown = false;
            float x = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            float y = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            Hot hit = hitTest(x, y);
            switch (hit) {
            case Hot::Close:
                PostMessageW(w, WM_CLOSE, 0, 0);
                break;
            case Hot::Play:
                if (snap.hasFile) {
                    if (collapsed) engine.togglePlay();
                    else engine.play();
                }
                break;
            case Hot::Pause:
                if (snap.hasFile) engine.pause();
                break;
            case Hot::Loop:
                setLoop(!settings.loop);
                break;
            case Hot::Title:
                if (tagsAvailable()) {
                    displayFilenameOnly = !displayFilenameOnly;
                    titleToggledOnDown = true;
                }
                break;
            case Hot::Seek:
                if (snap.hasFile && snap.duration > 0.0) {
                    draggingSeek = true;
                    dragPos = seekFromX(x);
                    hot = Hot::Seek;
                    SetCapture(w);
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                }
                break;
            case Hot::Volume:
                draggingVolume = true;
                setVolume(volumeFromY(y));
                hot = Hot::Volume;
                SetCapture(w);
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                break;
            default:
                break;
            }
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP:
            if (draggingSeek) {
                ReleaseCapture();
                draggingSeek = false;
                engine.seek(dragPos);
                InvalidateRect(w, nullptr, FALSE);
            }
            if (draggingVolume) {
                ReleaseCapture();
                draggingVolume = false;
            }
            return 0;
        case WM_LBUTTONDBLCLK: {
            const float x = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            const float y = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            if (collapsed) {
                setCollapsed(false);
            } else if (inHeader(x, y)) {
                if (titleToggledOnDown) {
                    displayFilenameOnly = !displayFilenameOnly;
                    titleToggledOnDown = false;
                }
                setCollapsed(true);
            }
            return 0;
        }
        case WM_NCLBUTTONDBLCLK: {
            POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(w, &p);
            const float x = static_cast<float>(p.x) / scale;
            const float y = static_cast<float>(p.y) / scale;
            if (collapsed) {
                setCollapsed(false);
                return 0;
            }
            if (inHeader(x, y)) {
                // The first click of a double-click on the caption may have
                // switched tags -> filename and shrunk the hit area, turning
                // this second click into a non-client double-click.
                if (titleToggledOnDown) {
                    displayFilenameOnly = !displayFilenameOnly;
                    titleToggledOnDown = false;
                }
                setCollapsed(true);
                return 0;
            }
            break;
        }
        case WM_CAPTURECHANGED:
            if (reinterpret_cast<HWND>(lParam) != w) {
                draggingSeek = false;
                draggingVolume = false;
            }
            return 0;
        case WM_MOUSEWHEEL:
            onWheel(wParam);
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_KEYDOWN:
            onKeyDown(wParam);
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_CONTEXTMENU:
            showContextMenu();
            return 0;
        case WM_RBUTTONUP:
            showContextMenu();
            return 0;
        case WM_NCRBUTTONUP:
            if (wParam == HTCAPTION) {
                showContextMenu();
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(w, &p);
            float x = static_cast<float>(p.x) / scale;
            float y = static_cast<float>(p.y) / scale;
            if (hitTest(x, y) != Hot::None) return HTCLIENT;
            return HTCAPTION;
        }
        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wParam);
            UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            if (count > 0) {
                UINT len = DragQueryFileW(drop, 0, nullptr, 0);
                std::wstring path(len + 1, L'\0');
                UINT got = DragQueryFileW(drop, 0, path.data(), len + 1);
                path.resize(got);
                DragFinish(drop);
                openFile(path);
                SetForegroundWindow(w);
            } else {
                DragFinish(drop);
            }
            return 0;
        }
        case WM_COPYDATA: {
            bool hadPath = false;
            auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lParam);
            if (cds && cds->dwData == kCopyDataFile && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
                size_t chars = cds->cbData / sizeof(wchar_t);
                const wchar_t* p = static_cast<const wchar_t*>(cds->lpData);
                std::wstring path(p, chars);
                size_t z = path.find(L'\0');
                if (z != std::wstring::npos) path.resize(z);
                if (!path.empty()) {
                    openFile(path);
                    hadPath = true;
                }
            }
            if (!hadPath || settings.focusOnLoad) {
                focusPlayer();
            } else if (IsIconic(w)) {
                ShowWindow(w, SW_SHOWNOACTIVATE);
            }
            return TRUE;
        }
        case WM_CLOSE: {
            RECT rect{};
            if (!IsIconic(w) && GetWindowRect(w, &rect)) {
                settings.windowX = rect.left;
                settings.windowY = rect.top;
            }
            DestroyWindow(w);
            return 0;
        }
        case WM_DESTROY:
            if (settings.trayOnly) notifyTray(NIM_DELETE);
            KillTimer(w, kFrameTimer);
            saveSettings(settings);
            engine.shutdown();
            surface.shutdown();
            surfaceReady = false;
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(w, GWLP_USERDATA, 0);
            hwnd = nullptr;
            break;
        default:
            break;
        }
        return DefWindowProcW(w, msg, wParam, lParam);
    }

    void initGraphics() {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (!surface.initialize(hwnd, static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                                static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)), dpi)) {
            MessageBoxW(hwnd, L"PlayZero could not initialize Direct2D / DirectComposition.", L"PlayZero", MB_ICONERROR);
            return;
        }
        createFormats();
        surfaceReady = true;
    }

    bool createMainWindow() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
        wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                                  GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        wc.lpszClassName = kMainClass;
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        if (!RegisterClassExW(&wc)) return false;

        systemDpi = static_cast<float>(GetDpiForSystem());
        if (systemDpi <= 0.0f) systemDpi = 96.0f;
        uiScale = static_cast<float>(settings.scalePercent) / 100.0f;
        recalcScale();
        int width = static_cast<int>(std::lround(kWinW * scale));
        int height = static_cast<int>(std::lround(kWinH * scale));

        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        int x = work.left + ((work.right - work.left) - width) / 2;
        int y = work.top + ((work.bottom - work.top) - height) / 2;

        if (settings.windowX != INT_MIN && settings.windowY != INT_MIN) {
            POINT saved{settings.windowX, settings.windowY};
            MONITORINFO monitor{sizeof(monitor)};
            GetMonitorInfoW(MonitorFromPoint(saved, MONITOR_DEFAULTTONEAREST), &monitor);
            work = monitor.rcWork;
            x = std::clamp(saved.x, work.left, std::max(work.left, work.right-width));
            y = std::clamp(saved.y, work.top, std::max(work.top, work.bottom-height));
        }
        hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, kMainClass, L"PlayZero", WS_POPUP,
                               x, y, width, height, nullptr, nullptr, instance, this);
        if (!hwnd) return false;
        const float actualDpi = static_cast<float>(GetDpiForWindow(hwnd));
        if (actualDpi > 0.0f) systemDpi = actualDpi;
        recalcScale();
        width = static_cast<int>(std::lround(kWinW * scale));
        height = static_cast<int>(std::lround(kWinH * scale));
        x = std::clamp<LONG>(x, work.left, std::max(work.left, work.right-width));
        y = std::clamp<LONG>(y, work.top, std::max(work.top, work.bottom-height));
        SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        applyGlassFrame(hwnd, true);
        DragAcceptFiles(hwnd, TRUE);
        initGraphics();
        if (settings.trayOnly) setTrayOnly(true, false);
        if (settings.alwaysOnTop) {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        return true;
    }

    int run(HINSTANCE hInst) {
        instance = hInst;
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        SetCurrentProcessExplicitAppUserModelID(L"PlayZero.Player");
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        settings = loadSettings();

        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::wstring initialPath;
        std::wstring firstArg;
        if (argv) {
            if (argc >= 2 && argv[1] && argv[1][0]) {
                firstArg = argv[1];
                initialPath = firstArg;
            }
            LocalFree(argv);
        }

        // Maintenance commands used by the installer / uninstaller.
        if (firstArg == L"--register-all") {
            wchar_t exe[MAX_PATH * 4]{};
            DWORD n = GetModuleFileNameW(nullptr, exe, _countof(exe));
            if (n > 0 && n < _countof(exe)) {
                std::vector<std::wstring> all;
                all.reserve(kAssociationFormats.size());
                for (const wchar_t* ext : kAssociationFormats) all.emplace_back(ext);
                applyAssociations(exe, all);
            }
            CoUninitialize();
            return 0;
        }
        if (firstArg == L"--unregister") {
            clearAssociations();
            CoUninitialize();
            return 0;
        }

        HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
        if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(kMainClass, nullptr);
            if (existing) {
                const bool requestFocus = settings.focusOnLoad || initialPath.empty();
                if (requestFocus) {
                    DWORD pid = 0;
                    GetWindowThreadProcessId(existing, &pid);
                    if (pid) AllowSetForegroundWindow(pid);
                }
                if (!initialPath.empty()) {
                    DWORD bytes = static_cast<DWORD>((initialPath.size() + 1) * sizeof(wchar_t));
                    COPYDATASTRUCT cds{};
                    cds.dwData = kCopyDataFile;
                    cds.cbData = bytes;
                    cds.lpData = const_cast<wchar_t*>(initialPath.c_str());
                    DWORD_PTR result = 0;
                    SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                        SMTO_ABORTIFHUNG, 1500, &result);
                } else {
                    SendMessageTimeoutW(existing, WM_COPYDATA, 0, 0, SMTO_ABORTIFHUNG, 1500, nullptr);
                }
                if (requestFocus) {
                    if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
                    SetForegroundWindow(existing);
                }
            }
            if (mutex) CloseHandle(mutex);
            CoUninitialize();
            return 0;
        }

        const HWND previousForeground = GetForegroundWindow();
        engine.setVolume(settings.volume);
        engine.setLoop(settings.loop);
        engine.start();

        if (!createMainWindow()) {
            engine.shutdown();
            if (mutex) CloseHandle(mutex);
            CoUninitialize();
            return 1;
        }
        SetTimer(hwnd, kFrameTimer, 16, nullptr);
        const bool focusOnStart = settings.focusOnLoad || initialPath.empty();
        ShowWindow(hwnd, focusOnStart ? SW_SHOW : SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
        if (focusOnStart) {
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);
        } else if (previousForeground && IsWindow(previousForeground) && previousForeground != hwnd) {
            // Showing a new window can occasionally activate it even with
            // SW_SHOWNOACTIVATE; hand focus straight back to the source window.
            if (GetForegroundWindow() == hwnd) SetForegroundWindow(previousForeground);
        }

        if (!initialPath.empty()) openFile(initialPath);
        if (!focusOnStart && previousForeground && IsWindow(previousForeground) && previousForeground != hwnd
            && GetForegroundWindow() == hwnd) {
            SetForegroundWindow(previousForeground);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (mutex) CloseHandle(mutex);
        CoUninitialize();
        return static_cast<int>(msg.wParam);
    }
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    auto* app = new App();
    int result = app->run(hInstance);
    delete app;
    return result;
}
