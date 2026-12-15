#include "settings.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace {

constexpr wchar_t kSettingsKey[] = L"Software\\PlayZero";
constexpr wchar_t kCapsKey[] = L"Software\\PlayZero\\Capabilities";
constexpr wchar_t kFileAssocKey[] = L"Software\\PlayZero\\Capabilities\\FileAssociations";
constexpr wchar_t kSelectedKey[] = L"Software\\PlayZero\\SelectedAssociations";
constexpr wchar_t kClassesProgId[] = L"Software\\Classes\\PlayZero.Media";
constexpr wchar_t kAppPath[] = L"Software\\Classes\\Applications\\PlayZero.exe";

DWORD readDword(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD fallback) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return fallback;
    DWORD value = fallback;
    DWORD type = 0;
    DWORD size = sizeof(value);
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS || type != REG_DWORD) {
        value = fallback;
    }
    RegCloseKey(key);
    return value;
}

void writeDword(HKEY root, const wchar_t* subkey, const wchar_t* name, DWORD value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
}

void writeString(HKEY root, const wchar_t* subkey, const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                   static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}

void deleteTree(HKEY root, const wchar_t* subkey) {
    RegDeleteTreeW(root, subkey);
}

void deleteValue(HKEY root, const wchar_t* subkey, const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, name);
        RegCloseKey(key);
    }
}

void removeProgIdHints(const std::vector<std::wstring>& extensions, const std::vector<std::wstring>& keep) {
    for (const std::wstring& ext : extensions) {
        bool stillSelected = false;
        for (const std::wstring& k : keep) {
            if (_wcsicmp(k.c_str(), ext.c_str()) == 0) {
                stillSelected = true;
                break;
            }
        }
        if (stillSelected) continue;
        std::wstring extKey = L"Software\\Classes\\" + ext + L"\\OpenWithProgids";
        deleteValue(HKEY_CURRENT_USER, extKey.c_str(), kProgId);
        deleteValue(HKEY_CURRENT_USER, (std::wstring(kAppPath) + L"\\SupportedTypes").c_str(), ext.c_str());
    }
}

} // namespace

AppSettings loadSettings() {
    AppSettings s;
    s.trayOnly = readDword(HKEY_CURRENT_USER, kSettingsKey, L"TrayOnly", 0) != 0;
    s.focusOnLoad = readDword(HKEY_CURRENT_USER, kSettingsKey, L"FocusOnLoad", 1) != 0;
    DWORD uiScale = readDword(HKEY_CURRENT_USER, kSettingsKey, L"ScalePercent", 100);
    if (uiScale == 50 || uiScale == 75 || uiScale == 100 || uiScale == 125 || uiScale == 150 || uiScale == 200) {
        s.scalePercent = static_cast<int>(uiScale);
    }
    s.windowX = static_cast<int>(readDword(HKEY_CURRENT_USER, kSettingsKey, L"WindowX", INT_MIN));
    s.windowY = static_cast<int>(readDword(HKEY_CURRENT_USER, kSettingsKey, L"WindowY", INT_MIN));
    s.alwaysOnTop = readDword(HKEY_CURRENT_USER, kSettingsKey, L"AlwaysOnTop", 0) != 0;
    s.loop = readDword(HKEY_CURRENT_USER, kSettingsKey, L"Loop", 0) != 0;
    DWORD vol = readDword(HKEY_CURRENT_USER, kSettingsKey, L"Volume", 80);
    s.volume = std::clamp(static_cast<float>(vol), 0.0f, 100.0f) / 100.0f;
    return s;
}

void saveSettings(const AppSettings& s) {
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"TrayOnly", s.trayOnly ? 1 : 0);
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"FocusOnLoad", s.focusOnLoad ? 1 : 0);
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"ScalePercent", s.scalePercent);
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"WindowX", s.windowX);
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"WindowY", s.windowY);
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"AlwaysOnTop", s.alwaysOnTop ? 1 : 0);
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"Loop", s.loop ? 1 : 0);
    DWORD vol = static_cast<DWORD>(std::lround(std::clamp(s.volume, 0.0f, 1.0f) * 100.0f));
    writeDword(HKEY_CURRENT_USER, kSettingsKey, L"Volume", vol);
}

std::vector<std::wstring> loadSelectedAssociations() {
    std::vector<std::wstring> out;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSelectedKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return out;
    DWORD index = 0;
    wchar_t name[64];
    for (;;) {
        DWORD len = _countof(name);
        LONG r = RegEnumValueW(key, index++, name, &len, nullptr, nullptr, nullptr, nullptr);
        if (r != ERROR_SUCCESS) break;
        if (name[0] == L'.' && name[1] != L'\0') {
            std::wstring ext(name);
            std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            out.push_back(ext);
        }
    }
    RegCloseKey(key);
    return out;
}

void applyAssociations(const std::wstring& exePath, const std::vector<std::wstring>& extensions) {
    // Remove our Open-with hints from formats the user has just deselected.
    std::vector<std::wstring> previous = loadSelectedAssociations();
    removeProgIdHints(previous, extensions);

    // Clean our own capability and selected-association state before rewriting it.
    deleteTree(HKEY_CURRENT_USER, kFileAssocKey);
    deleteTree(HKEY_CURRENT_USER, kSelectedKey);

    std::wstring command = L"\"" + exePath + L"\" \"%1\"";
    std::wstring icon = L"\"" + exePath + L"\",0";
    // Associated files use the document-with-triple-play artwork (resource 102).
    std::wstring fileIcon = L"\"" + exePath + L"\",-102";

    // ProgID and application registration.
    writeString(HKEY_CURRENT_USER, kClassesProgId, nullptr, L"PlayZero Audio File");
    writeString(HKEY_CURRENT_USER, kClassesProgId, L"FriendlyTypeName", L"PlayZero Audio File");
    // DefaultIcon must be a subkey with a default value; older builds wrote a
    // value of that name directly under the ProgID, so remove it as well.
    deleteValue(HKEY_CURRENT_USER, kClassesProgId, L"DefaultIcon");
    writeString(HKEY_CURRENT_USER, (std::wstring(kClassesProgId) + L"\\DefaultIcon").c_str(), nullptr, fileIcon);
    writeString(HKEY_CURRENT_USER, (std::wstring(kClassesProgId) + L"\\shell\\open\\command").c_str(), nullptr, command);

    writeString(HKEY_CURRENT_USER, (std::wstring(kAppPath) + L"\\shell\\open\\command").c_str(), nullptr, command);
    writeString(HKEY_CURRENT_USER, (std::wstring(kAppPath) + L"\\DefaultIcon").c_str(), nullptr, fileIcon);
    writeString(HKEY_CURRENT_USER, kAppPath, L"FriendlyAppName", L"PlayZero");

    // Capabilities advertised to Windows Default Apps.
    writeString(HKEY_CURRENT_USER, kCapsKey, L"ApplicationName", L"PlayZero");
    writeString(HKEY_CURRENT_USER, kCapsKey, L"ApplicationDescription", L"Minimal frosted-glass audio player");
    writeString(HKEY_CURRENT_USER, kCapsKey, L"ApplicationIcon", icon);
    writeString(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"PlayZero", L"Software\\PlayZero\\Capabilities");

    // Remove our ProgID hints from extensions that are no longer selected.
    // We keep it simple: rebuild FileAssociations and OpenWithProgids for the selected list.
    for (const std::wstring& ext : extensions) {
        writeString(HKEY_CURRENT_USER, kFileAssocKey, ext.c_str(), kProgId);
        writeDword(HKEY_CURRENT_USER, kSelectedKey, ext.c_str(), 1);

        std::wstring extKey = L"Software\\Classes\\" + ext;
        writeString(HKEY_CURRENT_USER, (extKey + L"\\OpenWithProgids").c_str(), kProgId, L"");
        writeString(HKEY_CURRENT_USER, (std::wstring(kAppPath) + L"\\SupportedTypes").c_str(), ext.c_str(), L"");
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

void clearAssociations() {
    std::vector<std::wstring> previous = loadSelectedAssociations();
    removeProgIdHints(previous, {});
    deleteTree(HKEY_CURRENT_USER, kFileAssocKey);
    deleteTree(HKEY_CURRENT_USER, kSelectedKey);
    deleteTree(HKEY_CURRENT_USER, L"Software\\Classes\\PlayZero.Media");
    deleteTree(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\PlayZero.exe");
    deleteTree(HKEY_CURRENT_USER, kCapsKey);
    deleteTree(HKEY_CURRENT_USER, L"Software\\PlayZero");
    HKEY regApps = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", 0, KEY_SET_VALUE, &regApps) == ERROR_SUCCESS) {
        RegDeleteValueW(regApps, kRegisteredAppName);
        RegCloseKey(regApps);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}
