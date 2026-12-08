/**
 * @file hotkey_manager.cpp
 * @brief 全局快捷键注册、Win+V 精准钩子接管与冲突降级实现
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

std::atomic<HotkeyManager*> HotkeyManager::sActiveHookOwner_{nullptr};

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

/**
 * @brief 判断指定虚拟键当前是否处于按下状态
 *
 * @param vk 虚拟键码
 * @return true 当前被按下
 */
bool IsKeyDownAsync(int vk) noexcept {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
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

bool HotkeyManager::ShouldInterceptWinVPress(UINT vkCode,
                                             bool isKeyDown,
                                             bool winDown,
                                             bool ctrlDown,
                                             bool altDown,
                                             bool shiftDown,
                                             bool isInjected) noexcept {
    if (isInjected || !isKeyDown) {
        return false;
    }
    // 严格仅匹配“仅按住 Win + V”，绝不干扰 Win+Shift+V、Ctrl+Win+V 或其他任何 Win 组合键
    return vkCode == 'V' && winDown && !ctrlDown && !altDown && !shiftDown;
}

void HotkeyManager::SuppressStartMenuOnWinRelease() noexcept {
    // 注入一个未分配功能的虚拟键抬起事件，使 Windows 认为 Win 键参与了有效组合，
    // 从而在随后松开 Win 键时不会误弹出开始菜单（单按 Win 键时不会执行此路径）
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 0xFF;
    input.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &input, sizeof(INPUT));
}

LRESULT CALLBACK HotkeyManager::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && lParam != 0) {
        HotkeyManager* owner = sActiveHookOwner_.load(std::memory_order_acquire);
        if (owner != nullptr && owner->hwnd_ != nullptr) {
            const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
            const bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            const bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
            const bool isInjected = (kb->flags & LLKHF_INJECTED) != 0;

            if (kb->vkCode == 'V') {
                if (isKeyDown) {
                    const bool winDown = IsKeyDownAsync(VK_LWIN) || IsKeyDownAsync(VK_RWIN);
                    const bool ctrlDown = IsKeyDownAsync(VK_CONTROL);
                    const bool altDown = IsKeyDownAsync(VK_MENU);
                    const bool shiftDown = IsKeyDownAsync(VK_SHIFT);

                    if (ShouldInterceptWinVPress(
                            kb->vkCode, true, winDown, ctrlDown, altDown, shiftDown, isInjected)) {
                        // 避免按住 V 重复触发：仅首次按下唤出，按住期间的重复按键静默吞掉
                        if (!owner->suppressNextVKeyUp_.exchange(true, std::memory_order_acq_rel)) {
                            SuppressStartMenuOnWinRelease();
                            PostMessageW(owner->hwnd_, kHookTriggeredMessage, 0, 0);
                        }
                        return 1;
                    }
                } else if (isKeyUp && owner->suppressNextVKeyUp_.exchange(false, std::memory_order_acq_rel)) {
                    // 配套吞掉本次被拦截 Win+V 对应的 V 键抬起，避免目标窗口收到残留松键消息
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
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
    const bool primaryValid = ParseHotkey(primaryHotkey, primarySpec);

    // 1. 先尝试标准 RegisterHotKey（若系统未占用则零钩子开销）
    if (primaryValid &&
        RegisterHotKey(hwnd, kToggleWindowHotkeyId, primarySpec.modifiers, primarySpec.virtualKey) != FALSE) {
        hwnd_ = hwnd;
        registeredHotKey_ = true;
        mode_ = HotkeyMode::RegisterHotKey;
        activeHotkey_ = primarySpec.displayName;
        result.registered = true;
        result.mode = mode_;
        result.activeHotkey = activeHotkey_;
        result.statusNotice = "已通过系统热键绑定 " + activeHotkey_;
        core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "PRIMARY_HOTKEY_REGISTERED", -1, 1});
        return result;
    }

    // 2. 若首选为 Win+V 且被 Windows 自带剪贴板历史占用，启用精准低级键盘钩子接管 Win+V
    const bool isWinV = primaryValid &&
                        (primarySpec.modifiers == (MOD_WIN | MOD_NOREPEAT)) &&
                        (primarySpec.virtualKey == 'V');
    if (isWinV) {
        hwnd_ = hwnd;
        suppressNextVKeyUp_.store(false, std::memory_order_release);
        sActiveHookOwner_.store(this, std::memory_order_release);
        keyboardHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &HotkeyManager::LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
        if (keyboardHook_ != nullptr) {
            mode_ = HotkeyMode::LowLevelWinVHook;
            activeHotkey_ = "Win+V";
            result.registered = true;
            result.mode = mode_;
            result.activeHotkey = activeHotkey_;
            result.statusNotice = "已接管 Win+V（覆盖系统自带剪贴板；不干扰其他 Win 快捷键）";
            core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "WIN_V_HOOK_INSTALLED", -1, 1});
            return result;
        }

        // 钩子安装失败，清理状态并走备用热键回退
        sActiveHookOwner_.store(nullptr, std::memory_order_release);
        hwnd_ = nullptr;
    }

    core::Logger::Instance().Log(
        core::LogLevel::Warn,
        {"hotkey", core::ErrorCodeToString(core::ErrorCode::HotkeyRegistrationFailed), -1, 1});

    // 3. 回退注册备用组合键（如 Ctrl+Alt+V）
    HotkeySpec fallbackSpec;
    if (ParseHotkey(fallbackHotkey, fallbackSpec) &&
        fallbackSpec.displayName != primarySpec.displayName &&
        RegisterHotKey(hwnd, kToggleWindowHotkeyId, fallbackSpec.modifiers, fallbackSpec.virtualKey) != FALSE) {
        hwnd_ = hwnd;
        registeredHotKey_ = true;
        mode_ = HotkeyMode::RegisterHotKey;
        activeHotkey_ = fallbackSpec.displayName;
        result.registered = true;
        result.fellBackToSecondary = true;
        result.mode = mode_;
        result.activeHotkey = activeHotkey_;
        result.statusNotice = std::string(primaryHotkey) + " 接管失败，已自动回退至 " + activeHotkey_ + "（也可从托盘打开）";
        core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "FALLBACK_HOTKEY_REGISTERED", -1, 1});
        return result;
    }

    // 4. 所有热键均冲突时优雅降级，保留托盘菜单入口
    result.registered = false;
    result.mode = HotkeyMode::None;
    result.statusNotice = "全局快捷键均冲突或被拦截，请通过系统托盘打开 QuickClip";
    return result;
}

void HotkeyManager::Unregister() noexcept {
    if (keyboardHook_ != nullptr) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
    }
    HotkeyManager* expected = this;
    sActiveHookOwner_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    suppressNextVKeyUp_.store(false, std::memory_order_release);

    if (registeredHotKey_ && hwnd_ != nullptr) {
        UnregisterHotKey(hwnd_, kToggleWindowHotkeyId);
        registeredHotKey_ = false;
    }
    hwnd_ = nullptr;
    mode_ = HotkeyMode::None;
    activeHotkey_.clear();
}

const std::string& HotkeyManager::ActiveHotkey() const noexcept {
    return activeHotkey_;
}

HotkeyMode HotkeyManager::Mode() const noexcept {
    return mode_;
}

}  // namespace quickclip::hotkey
