/**
 * @file hotkey_manager.cpp
 * @brief 全局快捷键注册与冲突降级管理实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "hotkey/hotkey_manager.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "core/exceptions.h"
#include "core/logger.h"

namespace quickclip::hotkey {

namespace {

/**
 * @brief 将 ASCII 令牌修剪空白并转为大写
 *
 * @param token 原始字符串
 * @return 大写修剪后的字符串
 */
std::string NormalizeTokenUpper(std::string_view token) {
    std::size_t begin = 0;
    while (begin < token.size() && std::isspace(static_cast<unsigned char>(token[begin])) != 0) {
        ++begin;
    }
    std::size_t end = token.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(token[end - 1])) != 0) {
        --end;
    }

    std::string out(token.substr(begin, end - begin));
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return out;
}

}  // namespace

HotkeyManager::~HotkeyManager() {
    Unregister();
}

bool HotkeyManager::ParseHotkey(std::string_view hotkeyText, HotkeySpec& outSpec) {
    outSpec = HotkeySpec{};

    std::stringstream ss{std::string(hotkeyText)};
    std::string part;
    UINT mods = MOD_NOREPEAT;
    UINT vk = 0;

    while (std::getline(ss, part, '+')) {
        const std::string token = NormalizeTokenUpper(part);
        if (token.empty()) {
            continue;
        }
        if (token == "WIN" || token == "SUPER") {
            mods |= MOD_WIN;
        } else if (token == "CTRL" || token == "CONTROL") {
            mods |= MOD_CONTROL;
        } else if (token == "ALT") {
            mods |= MOD_ALT;
        } else if (token == "SHIFT") {
            mods |= MOD_SHIFT;
        } else if (token.size() == 1 && std::isalnum(static_cast<unsigned char>(token[0])) != 0) {
            vk = static_cast<UINT>(token[0]);
        } else {
            return false;
        }
    }

    // 必须至少包含一个修饰键和一个有效主键，禁止吞掉单键或单独 Win 键
    if ((mods & ~MOD_NOREPEAT) == 0 || vk == 0) {
        return false;
    }

    outSpec.modifiers = mods;
    outSpec.virtualKey = vk;
    outSpec.displayName = std::string(hotkeyText);
    return true;
}

HotkeyRegistrationResult HotkeyManager::RegisterWithFallback(HWND hwnd,
                                                             std::string_view primaryHotkey,
                                                             std::string_view fallbackHotkey) {
    Unregister();
    HotkeyRegistrationResult result;

    if (hwnd == nullptr || !IsWindow(hwnd)) {
        result.statusNotice = "窗口未就绪，已保留系统托盘入口";
        return result;
    }

    HotkeySpec primarySpec;
    if (ParseHotkey(primaryHotkey, primarySpec)) {
        if (RegisterHotKey(hwnd, kToggleWindowHotkeyId, primarySpec.modifiers, primarySpec.virtualKey) != FALSE) {
            hwnd_ = hwnd;
            registered_ = true;
            activeHotkey_ = primarySpec.displayName;
            result.registered = true;
            result.activeHotkey = activeHotkey_;
            core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "PRIMARY_HOTKEY_REGISTERED", -1, 1});
            return result;
        }
    }

    // 首选快捷键（通常为 Win+V）被系统或其他程序占用时记录冲突日志并尝试备用热键
    core::Logger::Instance().Log(
        core::LogLevel::Warn,
        {"hotkey", core::ErrorCodeToString(core::ErrorCode::HotkeyRegistrationFailed), -1, 1});

    HotkeySpec fallbackSpec;
    if (ParseHotkey(fallbackHotkey, fallbackSpec) &&
        fallbackSpec.displayName != primarySpec.displayName &&
        RegisterHotKey(hwnd, kToggleWindowHotkeyId, fallbackSpec.modifiers, fallbackSpec.virtualKey) != FALSE) {
        hwnd_ = hwnd;
        registered_ = true;
        activeHotkey_ = fallbackSpec.displayName;
        result.registered = true;
        result.fellBackToSecondary = true;
        result.activeHotkey = activeHotkey_;
        result.statusNotice = std::string(primaryHotkey) + " 已被系统占用，已切换至 " + activeHotkey_ + "（也可从托盘打开）";
        core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "FALLBACK_HOTKEY_REGISTERED", -1, 1});
        return result;
    }

    // 首选和备用均冲突时优雅降级，保留系统托盘菜单随时可唤出
    result.registered = false;
    result.statusNotice = "全局快捷键均冲突，请通过系统托盘打开 QuickClip";
    return result;
}

void HotkeyManager::Unregister() noexcept {
    if (registered_ && hwnd_ != nullptr) {
        UnregisterHotKey(hwnd_, kToggleWindowHotkeyId);
    }
    hwnd_ = nullptr;
    registered_ = false;
    activeHotkey_.clear();
}

const std::string& HotkeyManager::ActiveHotkey() const noexcept {
    return activeHotkey_;
}

}  // namespace quickclip::hotkey
