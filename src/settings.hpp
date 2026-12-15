#pragma once

#include <string>
#include <climits>
#include <vector>

struct AppSettings {
    bool alwaysOnTop = false;
    bool trayOnly = false;
    bool focusOnLoad = true;
    int scalePercent = 100;
    int windowX = INT_MIN, windowY = INT_MIN;
    bool loop = false;
    float volume = 0.80f;
};

AppSettings loadSettings();
void saveSettings(const AppSettings& settings);

// Registry-backed file associations (per-user, no administrator rights).
std::vector<std::wstring> loadSelectedAssociations();
void applyAssociations(const std::wstring& exePath, const std::vector<std::wstring>& extensions);
void clearAssociations();

constexpr wchar_t kProgId[] = L"PlayZero.Media";
constexpr wchar_t kRegisteredAppName[] = L"PlayZero";
