/**
 * @file startup_manager.cpp
 * @brief Windows 当前用户级开机自启注册表管理工具实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "app/startup_manager.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <vector>

namespace quickclip::app {

namespace {

constexpr std::wstring_view kStartupApprovedSubKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

std::string FormatWin32RegistryError(const char* prefix, LONG status) {
    return std::string(prefix) + "（错误码：" + std::to_string(static_cast<unsigned long>(status)) + "）";
}

}  // namespace

std::wstring StartupManager::BuildStartupCommand(const std::filesystem::path& exePath) {
    if (exePath.empty()) {
        return {};
    }
    std::wstring raw = exePath.wstring();
    // 清除意外混入的双引号，防止拼出非法命令行
    raw.erase(std::remove(raw.begin(), raw.end(), L'"'), raw.end());
    if (raw.empty()) {
        return {};
    }
    std::wstring command;
    command.reserve(raw.size() + kAutostartArg.size() + 4U);
    command.push_back(L'"');
    command.append(raw);
    command.push_back(L'"');
    command.push_back(L' ');
    command.append(kAutostartArg);
    return command;
}

bool StartupManager::HasAutostartFlag(std::wstring_view cmdLine) noexcept {
    if (cmdLine.empty()) {
        return false;
    }
    std::size_t pos = 0;
    while (pos < cmdLine.size()) {
        while (pos < cmdLine.size() && std::iswspace(cmdLine[pos]) != 0) {
            ++pos;
        }
        if (pos >= cmdLine.size()) {
            break;
        }
        const bool quoted = (cmdLine[pos] == L'"');
        if (quoted) {
            ++pos;
        }
        const std::size_t start = pos;
        while (pos < cmdLine.size()) {
            if (quoted) {
                if (cmdLine[pos] == L'"') {
                    break;
                }
            } else if (std::iswspace(cmdLine[pos]) != 0) {
                break;
            }
            ++pos;
        }
        const std::wstring_view token = cmdLine.substr(start, pos - start);
        if (quoted && pos < cmdLine.size() && cmdLine[pos] == L'"') {
            ++pos;
        }
        if (token.size() == kAutostartArg.size()) {
            bool matched = true;
            for (std::size_t i = 0; i < token.size(); ++i) {
                if (std::towlower(token[i]) != std::towlower(kAutostartArg[i])) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                return true;
            }
        }
    }
    return false;
}

std::filesystem::path StartupManager::GetCurrentExecutablePath() {
    std::vector<wchar_t> buffer(MAX_PATH, L'\0');
    for (int attempt = 0; attempt < 8; ++attempt) {
        SetLastError(ERROR_SUCCESS);
        const DWORD written = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (written == 0) {
            return {};
        }
        if (written < buffer.size() - 1U && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            return std::filesystem::path(std::wstring(buffer.data(), written));
        }
        buffer.resize(buffer.size() * 2U, L'\0');
    }
    return {};
}

bool StartupManager::IsEnabled(std::wstring_view valueName, std::wstring_view subKey) noexcept {
    if (valueName.empty() || subKey.empty()) {
        return false;
    }

    const std::wstring keyStr(subKey);
    const std::wstring valStr(valueName);
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, keyStr.c_str(), 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    DWORD type = 0;
    DWORD byteSize = 0;
    const LONG querySizeStatus = RegQueryValueExW(hKey, valStr.c_str(), nullptr, &type, nullptr, &byteSize);
    if (querySizeStatus != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || byteSize <= sizeof(wchar_t)) {
        RegCloseKey(hKey);
        return false;
    }

    std::vector<wchar_t> data((byteSize / sizeof(wchar_t)) + 2U, L'\0');
    DWORD readBytes = byteSize;
    const LONG readStatus = RegQueryValueExW(
        hKey, valStr.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(data.data()), &readBytes);
    RegCloseKey(hKey);
    if (readStatus != ERROR_SUCCESS) {
        return false;
    }

    const std::wstring value(data.data());
    const bool hasContent = std::any_of(value.begin(), value.end(), [](wchar_t ch) {
        return std::iswspace(ch) == 0;
    });
    return hasContent;
}

bool StartupManager::SetEnabled(bool enabled,
                                std::string& outError,
                                const std::filesystem::path& exePath,
                                std::wstring_view valueName,
                                std::wstring_view subKey) {
    outError.clear();
    if (valueName.empty() || subKey.empty()) {
        outError = "自启配置参数无效。";
        return false;
    }

    const std::wstring keyStr(subKey);
    const std::wstring valStr(valueName);

    if (enabled) {
        const std::filesystem::path resolvedExe = exePath.empty() ? GetCurrentExecutablePath() : exePath;
        const std::wstring command = BuildStartupCommand(resolvedExe);
        if (command.empty()) {
            outError = "无法获取 QuickClip 可执行文件路径，未能开启开机自启。";
            return false;
        }

        HKEY hKey = nullptr;
        const LONG openStatus = RegCreateKeyExW(
            HKEY_CURRENT_USER,
            keyStr.c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            nullptr,
            &hKey,
            nullptr);
        if (openStatus != ERROR_SUCCESS) {
            outError = FormatWin32RegistryError("无法打开用户开机自启注册表项", openStatus);
            return false;
        }

        const DWORD byteCount = static_cast<DWORD>((command.size() + 1U) * sizeof(wchar_t));
        const LONG setStatus = RegSetValueExW(
            hKey,
            valStr.c_str(),
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(command.c_str()),
            byteCount);
        RegCloseKey(hKey);
        if (setStatus != ERROR_SUCCESS) {
            outError = FormatWin32RegistryError("写入开机自启注册表项失败", setStatus);
            return false;
        }

        // 若此前在任务管理器被手动禁用过，清除 StartupApproved 禁用标记以确保重新启用生效
        if (subKey == kDefaultRunSubKey) {
            HKEY approvedKey = nullptr;
            const std::wstring approvedKeyStr(kStartupApprovedSubKey);
            if (RegOpenKeyExW(HKEY_CURRENT_USER, approvedKeyStr.c_str(), 0, KEY_SET_VALUE, &approvedKey) ==
                ERROR_SUCCESS) {
                RegDeleteValueW(approvedKey, valStr.c_str());
                RegCloseKey(approvedKey);
            }
        }
        return true;
    }

    HKEY hKey = nullptr;
    const LONG openStatus = RegOpenKeyExW(HKEY_CURRENT_USER, keyStr.c_str(), 0, KEY_SET_VALUE, &hKey);
    if (openStatus == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (openStatus != ERROR_SUCCESS) {
        outError = FormatWin32RegistryError("无法打开用户开机自启注册表项", openStatus);
        return false;
    }

    const LONG delStatus = RegDeleteValueW(hKey, valStr.c_str());
    RegCloseKey(hKey);
    if (delStatus != ERROR_SUCCESS && delStatus != ERROR_FILE_NOT_FOUND) {
        outError = FormatWin32RegistryError("移除开机自启注册表项失败", delStatus);
        return false;
    }
    return true;
}

}  // namespace quickclip::app
